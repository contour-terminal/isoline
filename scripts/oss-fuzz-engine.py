#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Builds libFuzzer as an engine for the OSS-Fuzz build mode (docs/fuzzing.md, "OSS-Fuzz") and tries it at once.

apt.llvm.org's libFuzzer needs libstdc++, and OSS-Fuzz's flags link libc++ alone, so a fuzzer of that mode does not
link it. OSS-Fuzz's own Clang has a libFuzzer that brings libc++ along. This script makes one that uses the libc++ of
the fuzzers, from the sources scripts/tools.lock pins, for a machine without OSS-Fuzz's images.

    CXX=<clang++> CXXFLAGS=<the fuzzers' flags> [AR=<ar>] [NM=<nm>] [OBJCOPY=<objcopy>]
        oss-fuzz-engine.py --output <libFuzzingEngine.a> [--sources <directory>]

The engine takes the standard library of CXXFLAGS (-stdlib=...) and none of its other flags: libFuzzer must be neither
sanitized nor instrumented for coverage. It shares no C++ function with the fuzzers: its objects are linked into one,
in which only libFuzzer's interface stays global, as compiler-rt does for its own archive. That takes ELF and LLD.
Then a trivial fuzzer is compiled with all of CXXFLAGS, linked with the engine
and run, so that a wrong engine fails here rather than at the end of a long build."""

import argparse
import concurrent.futures
import dataclasses
import importlib.util
import os
import pathlib
import shlex
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parent.parent


def loadFetchTools():
    """Loads fetch-tools.py by path: its name is not an importable module name."""
    spec = importlib.util.spec_from_file_location("fetch_tools", ROOT / "scripts" / "fetch-tools.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


fetchTools = loadFetchTools()

# The row of scripts/tools.lock that pins libFuzzer's sources.
SOURCES_TOOL = "libfuzzer-source"

# How compiler-rt builds libclang_rt.fuzzer.
ENGINE_FLAGS = ("-std=c++17", "-O2", "-gline-tables-only", "-fno-omit-frame-pointer", "-fno-exceptions")

# compiler-rt's own archive leaves it out too (libclang_rt.fuzzer_interceptors). Only a fuzzer without
# AddressSanitizer would use it, for the operands of its memcmp calls.
LEFT_OUT_SOURCE = "FuzzerInterceptors.cpp"

# How the engine's objects become one. The library's inline functions and templates are weak, each in a section group
# of its own, and a linker keeps one group of a name for the whole program: a fuzzer's. The engine would then grow its
# std::vector partly by code with AddressSanitizer's annotations and partly by its own without: a false
# container-overflow. libc++'s ABI tags do not prevent it, as not every member has one
# (std::vector::__emplace_back_slow_path). Without groups the engine's copies stay, and can be made local.
PARTIAL_LINK_FLAGS = ("-r", "-fuse-ld=lld", "-Wl,--force-group-allocation")

# What nm calls a symbol of which a program keeps one definition out of several: weak, a weak object, unique.
SHARED_KINDS = frozenset("WVu")
# How the name of every C++ function and variable of a namespace starts (the Itanium C++ ABI). libFuzzer's interface
# (main, LLVMFuzzer*, the __sanitizer_* hooks) has C linkage.
MANGLED_PREFIX = "_Z"
# How many symbols an error names.
SYMBOLS_NAMED = 5

# The trivial fuzzer: it grows a vector and a string, and a vector of strings by the very function the engine lists a
# corpus with, called twice so that it stays out of line.
TRIAL_SOURCE = """#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

[[gnu::noinline]] static void append(std::vector<std::string>& texts, std::string const& text)
{
    texts.push_back(text);
}

extern "C" int LLVMFuzzerTestOneInput(std::uint8_t const* data, std::size_t size)
{
    auto bytes = std::vector<std::uint8_t>{};
    auto text = std::string{};
    for (auto index = std::size_t{0}; index < size; ++index)
    {
        bytes.push_back(data[index]);
        text.push_back(static_cast<char>(bytes.back()));
    }
    auto texts = std::vector<std::string>{};
    append(texts, text);
    texts.push_back(text);
    append(texts, text);
    return bytes.size() == texts.back().size() ? 0 : -1;
}
"""
TRIAL_FLAGS = ("-seed=1", "-max_len=64", "-runs=2000")
# What the trial's output holds when the engine ran it, and saw its coverage.
TRIAL_WORDS = ("cov: ", "Done 2000 runs")
# How many files the trial's corpus has. libFuzzer lists them in a std::vector<std::string>, whose growth at the fifth
# reads what the fourth wrote.
TRIAL_INPUTS = 9

# Seconds one command may take: a source compiles in a few.
COMMAND_SECONDS = 300


class EngineError(Exception):
    """Why there is no engine."""


@dataclasses.dataclass(frozen=True)
class Utilities:
    """The binary utilities the engine is made with: programs' names or paths."""
    archiver: str
    lister: str
    copier: str


def runCommand(command, seconds):
    """Runs @p command for at most @p seconds: its status (never 0 for one that had to be ended) and its output."""
    try:
        finished = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL,
                                  timeout=seconds, check=False)
        return finished.returncode, finished.stdout.decode("utf-8", "replace")
    except subprocess.TimeoutExpired as expired:
        return -1, (expired.stdout or b"").decode("utf-8", "replace") + f"\nended after {seconds} s\n"


def checked(run, command):
    """The output of @p command, an EngineError when it fails."""
    status, output = run(command, COMMAND_SECONDS)
    if status != 0:
        raise EngineError(f"{shlex.join(command)}\nexits with {status}:\n{output}")
    return output


def definedSymbols(binary, lister, run):
    """The symbols @p binary, an object or an archive, defines for other objects: pairs of name and nm's kind."""
    lines = [line.split() for line in
             checked(run, [lister, "-P", "-g", "--defined-only", str(binary)]).splitlines()]
    # An archive's members have a line of their own.
    return [(words[0], words[1]) for words in lines if len(words) > 1 and len(words[1]) == 1]


def isInterface(name, kind):
    """Whether a symbol is one of libFuzzer's interface: one definition, with C linkage."""
    return kind not in SHARED_KINDS and not name.startswith(MANGLED_PREFIX)


def checkShared(archive, lister, run):
    """An EngineError when @p archive offers the linker anything but libFuzzer's interface."""
    shared = [f"{name} ({kind})" for name, kind in definedSymbols(archive, lister, run) if not isInterface(name, kind)]
    if shared:
        raise EngineError(f"{archive} would share {len(shared)} C++ or weak symbols with the fuzzers, which are "
                          f"compiled with other flags: {', '.join(shared[:SYMBOLS_NAMED])}")


def compileEngine(sources, output, compiler, flags, utilities, scratch, run):
    """Archives libFuzzer's @p sources, compiled and linked into one object in @p scratch, as @p output."""
    files = sorted(file for file in sources.glob("Fuzzer*.cpp") if file.name != LEFT_OUT_SOURCE)
    if not files:
        raise EngineError(f"{sources} holds none of libFuzzer's sources")
    library = [flag for flag in flags if flag.startswith("-stdlib=")]
    objects = [str(scratch / f"{file.stem}.o") for file in files]
    commands = [[compiler, *library, *ENGINE_FLAGS, "-c", str(file), "-o", target]
                for file, target in zip(files, objects)]
    with concurrent.futures.ThreadPoolExecutor(max_workers=os.cpu_count() or 1) as pool:
        list(pool.map(lambda command: checked(run, command), commands))
    linked = scratch / "engine.o"
    checked(run, [compiler, *PARTIAL_LINK_FLAGS, *objects, "-o", str(linked)])
    interface = scratch / "interface.txt"
    interface.write_text("".join(f"{name}\n" for name, kind in definedSymbols(linked, utilities.lister, run)
                                 if isInterface(name, kind)), encoding="utf-8")
    checked(run, [utilities.copier, f"--keep-global-symbols={interface}", str(linked)])
    checked(run, [utilities.archiver, "rcs", str(output), str(linked)])
    checkShared(output, utilities.lister, run)


def tryEngine(engine, compiler, flags, scratch, run):
    """Links the trivial fuzzer with @p engine and runs it on a corpus, an EngineError when either fails."""
    source = scratch / "trial.cpp"
    source.write_text(TRIAL_SOURCE, encoding="utf-8")
    program = str(scratch / "trial.exe")
    checked(run, [compiler, *flags, str(source), str(engine), "-o", program])
    corpus = scratch / "corpus"
    corpus.mkdir()
    for number in range(TRIAL_INPUTS):
        (corpus / f"input-{number}").write_text("x" * number, encoding="utf-8")
    output = checked(run, [program, *TRIAL_FLAGS, str(corpus)])
    missing = [word for word in TRIAL_WORDS if word not in output]
    if missing:
        raise EngineError(f"the trial's output has no '{missing[0]}':\n{output}")


def build(sources, output, compiler, flags, utilities, run=runCommand):
    """Builds the engine @p output from the directory @p sources, and tries it with the fuzzers' @p flags. One that
    fails is removed. @p run runs a command."""
    output.parent.mkdir(parents=True, exist_ok=True)
    output.unlink(missing_ok=True)
    try:
        with tempfile.TemporaryDirectory(prefix="oss-fuzz-engine-") as scratch:
            compileEngine(sources, output, compiler, flags, utilities, pathlib.Path(scratch), run)
            tryEngine(output, compiler, flags, pathlib.Path(scratch), run)
    except EngineError:
        output.unlink(missing_ok=True)
        raise
    print(f"{output}: libFuzzer, built from {sources}; a trivial fuzzer links and runs")


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--output", required=True, type=pathlib.Path, help="the archive to write")
    parser.add_argument("--sources", type=pathlib.Path, help="libFuzzer's sources (default: the pinned ones, fetched)")
    arguments = parser.parse_args(argv)
    try:
        sources = arguments.sources or fetchTools.ensureTool(SOURCES_TOOL).parent
        build(sources.resolve(), arguments.output.resolve(), os.environ.get("CXX", "clang++"),
              shlex.split(os.environ.get("CXXFLAGS", "")),
              Utilities(archiver=os.environ.get("AR", "ar"), lister=os.environ.get("NM", "nm"),
                        copier=os.environ.get("OBJCOPY", "objcopy")))
    except EngineError as error:
        print(f"oss-fuzz-engine.py: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
