#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Stages, checks and tries the fuzzers of an OSS-Fuzz build (docs/fuzzing.md, "OSS-Fuzz"), from the fuzz-target table
(tests/fuzz/targets.txt), so that a new row needs no edit here.

OSS-Fuzz starts a fuzzer by its file alone: $OUT/<name>, with the flags and the sanitizers' options of <name>.options,
the seeds of <name>_seed_corpus.zip and the words of <name>.dict. A row's participants, lane and features are flags, so
each row becomes a fuzzer of its own, isoline_<row>_fuzzer, a copy of its target.

    oss-fuzz.py stage --build <tree> --out <$OUT> --sanitizer <$SANITIZER> [--host <uname -m>]
    oss-fuzz.py check --out <$OUT> --sanitizer <$SANITIZER> [--host <uname -m>]
    oss-fuzz.py smoke --out <$OUT> --sanitizer <$SANITIZER> --seconds N --findings <directory> [--jobs N]
                      [--host <uname -m>]

`stage` writes a build's fuzzers into $OUT (scripts/oss-fuzz-build.sh runs it); `check` fails unless $OUT holds what
the table says, and nothing else that is named a fuzzer; `smoke` starts each fuzzer without its options, as OSS-Fuzz's
build check does, then runs it on its seed corpus with them."""

import argparse
import concurrent.futures
import configparser
import hashlib
import importlib.util
import os
import pathlib
import platform
import shutil
import subprocess
import sys
import tempfile
import zipfile
from typing import NamedTuple

ROOT = pathlib.Path(__file__).resolve().parent.parent
FUZZ = ROOT / "tests" / "fuzz"


def loadFuzzTables():
    """Loads fuzz-tables.py by path: its name is not an importable module name."""
    spec = importlib.util.spec_from_file_location("fuzz_tables", ROOT / "scripts" / "fuzz-tables.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


fuzzTables = loadFuzzTables()

# OSS-Fuzz's builds ($SANITIZER), each with the build kinds (scripts/build-kinds.txt) whose rows it fuzzes. The rows
# that run without a sanitizer alone, the guard pages' (spec §7), go where the shadow memory of AddressSanitizer is
# not. No build is ThreadSanitizer's, so the rows of tsan alone are in none.
SANITIZERS = {
    "address": ("asan",),
    "undefined": ("asan", "unsanitized"),
    "coverage": ("asan", "unsanitized"),
}

# The rows no OSS-Fuzz build fuzzes: the canary crashes on purpose, and an oracle row compares nothing without
# Wasmtime, which $OUT does not hold.
LEFT_OUT_KINDS = ("canary", "oracle")

# What a process may use on OSS-Fuzz's machines, in megabytes: a row's own limit where that is less.
MEMORY_LIMIT_MB = 2560

# The build kind whose sanitizer options every fuzzer gets, in the .options section of each sanitizer (the options are
# common to them), and the option of it that is a local cap: OSS-Fuzz caps a process itself.
OPTIONS_KIND = "asan"
OPTIONS_SECTIONS = ("asan", "msan", "ubsan")
LOCAL_CAP = "hard_rss_limit_mb"


class SeedWriter(NamedTuple):
    """A tool of the build that writes a target's generated seeds."""

    directory: str  # Where, under the build tree's tests/fuzz/.
    command: tuple  # The tool, under tests/fuzz/ too, and its arguments: {directory}, {maxLength}.


# The generated seeds, by a row's inputs column. The build itself writes component-text's (ComponentFuzzers.cmake).
SEED_WRITERS = {
    "load": SeedWriter("seeds/load", ("isoline-fuzz-seeds", "load", "{directory}", "{maxLength}")),
    "text": SeedWriter("seeds/text", ("isoline-fuzz-seeds", "text", "{directory}", "{maxLength}")),
    "object": SeedWriter("object-seeds", ("isoline-object-seeds", "{directory}")),
}


class StageError(Exception):
    """What a build lacks, or a value the tables do not know, by name."""


def selectRows(rows, machine, sanitizer):
    """The rows of @p rows that OSS-Fuzz's @p sanitizer build fuzzes on host @p machine (`uname -m`)."""
    if sanitizer not in SANITIZERS:
        raise StageError(f"sanitizer '{sanitizer}' is none of {', '.join(SANITIZERS)}")
    host = fuzzTables.hostNamed(machine)
    kinds = SANITIZERS[sanitizer]
    return [row for row in rows if row["kind"] not in LEFT_OUT_KINDS and host in row["hosts"].split("|")
            and any(kind in kinds for kind in row["build-kinds"].split("|"))]


def fuzzerName(row):
    """The name of @p row's fuzzer in $OUT."""
    return f"isoline_{row['row'].replace('-', '_')}_fuzzer"


def sanitizerOptions(row, kinds):
    """The sanitizer options of @p row's fuzzer: OPTIONS_KIND's but the local cap, then the row's own."""
    given = kinds[OPTIONS_KIND]["cap-value"].split("=", 1)[1].split(":")
    if row["asan-options"] != "-":
        given += row["asan-options"].split(":")
    options = dict(option.split("=", 1) for option in given)
    options.pop(LOCAL_CAP, None)
    return options


def optionsText(row, kinds):
    """@p row's <name>.options: its libFuzzer flags (a row flag among them: every runner of OSS-Fuzz that reads the
    file passes a name it does not know on), and its sanitizer options for each sanitizer."""
    libFuzzer = dict(flag.removeprefix("-").split("=", 1) for flag in fuzzTables.libFuzzerFlags(row))
    libFuzzer["max_len"] = row["max-len"]
    libFuzzer["rss_limit_mb"] = str(min(int(row["rss-mb"]), MEMORY_LIMIT_MB))
    sections = {"libfuzzer": libFuzzer} | {section: sanitizerOptions(row, kinds) for section in OPTIONS_SECTIONS}
    return "\n".join(f"[{section}]\n" + "".join(f"{key} = {value}\n" for key, value in values.items())
                     for section, values in sections.items())


def readOptions(text):
    """A .options file's sections, read as OSS-Fuzz reads it."""
    parser = configparser.ConfigParser()
    parser.read_string(text)
    return {section: dict(parser.items(section)) for section in parser.sections()}


def seedDirectories(row, build):
    """The directories whose files are @p row's seed corpus: its committed inputs, and its seeds of the source tree and
    of build tree @p build."""
    directories = [FUZZ / "regressions" / name for name in fuzzTables.regressionNames(row)]
    if row["seeds"] != "-":
        directories += [build / "tests" / "fuzz" / seed.removeprefix("build:") if seed.startswith("build:")
                        else ROOT / seed for seed in row["seeds"].split("|")]
    if row["inputs"] in SEED_WRITERS:
        directories.append(build / "tests" / "fuzz" / SEED_WRITERS[row["inputs"]].directory)
    return list(dict.fromkeys(directories))


def writeCorpus(path, directories, maxLength):
    """Packs every file under @p directories into the archive @p path, each content once, named by its digest, so that
    equal seeds make equal archives. A seed over @p maxLength is left out: libFuzzer would cut it. Returns how many
    were packed and how many left out."""
    contents = {}
    overlong = 0
    for directory in directories:
        for file in directory.rglob("*"):
            if not file.is_file():
                continue
            content = file.read_bytes()
            if len(content) > maxLength:
                overlong += 1
                continue
            contents[hashlib.sha256(content).hexdigest()[:32]] = content
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as archive:
        for name in sorted(contents):
            entry = zipfile.ZipInfo(name, date_time=(1980, 1, 1, 0, 0, 0))
            entry.compress_type = zipfile.ZIP_DEFLATED
            entry.create_system = 3  # Unix, on every host.
            entry.external_attr = 0o644 << 16
            archive.writestr(entry, contents[name])
    return len(contents), overlong


def runTool(command):
    """Runs a seed writer, a StageError when it fails."""
    finished = subprocess.run(command, check=False)
    if finished.returncode != 0:
        raise StageError(f"{' '.join(command)} exits with {finished.returncode}")


def placeCopy(source, target, copies):
    """Puts @p source at @p target: a link to the first copy of it (@p copies: source -> copy) where the file system
    has links, as the rows of one target share a file of hundreds of megabytes."""
    target.unlink(missing_ok=True)
    if source in copies:
        try:
            os.link(copies[source], target)
            return
        except OSError:
            pass
    shutil.copy2(source, target)
    copies.setdefault(source, target)


def stage(build, out, machine, sanitizer, run=runTool):
    """Writes the fuzzers of build tree @p build into @p out. @p run runs a seed writer's command."""
    kinds = fuzzTables.loadBuildKinds()
    rows = selectRows(fuzzTables.loadTargets(kinds=kinds), machine, sanitizer)
    binaries = build / "tests" / "fuzz"
    missing = sorted({row["target"] for row in rows if not (binaries / row["target"]).is_file()})
    if missing:
        raise StageError(f"{binaries} holds no {', '.join(missing)}: build isoline_oss_fuzz first")
    for inputs in sorted({row["inputs"] for row in rows} & set(SEED_WRITERS)):
        writer = SEED_WRITERS[inputs]
        directory = binaries / writer.directory
        shutil.rmtree(directory, ignore_errors=True)
        maxLength = min(int(row["max-len"]) for row in rows if row["inputs"] == inputs)
        tool, *arguments = writer.command
        run([str(binaries / tool), *(argument.format(directory=directory, maxLength=maxLength)
                                     for argument in arguments)])
    out.mkdir(parents=True, exist_ok=True)
    copies = {}
    for row in rows:
        name = fuzzerName(row)
        directories = seedDirectories(row, build)
        for directory in directories:
            if not directory.is_dir():
                raise StageError(f"row {row['row']} starts from the seeds of {directory}, which is not there")
        placeCopy(binaries / row["target"], out / name, copies)
        (out / f"{name}.options").write_text(optionsText(row, kinds), encoding="utf-8", newline="\n")
        packed, overlong = writeCorpus(out / f"{name}_seed_corpus.zip", directories, int(row["max-len"]))
        if row["dictionary"] != "-":
            shutil.copyfile(FUZZ / "dictionaries" / f"{row['dictionary']}.dict", out / f"{name}.dict")
        print(f"{name}: {row['target']}, {packed} seeds" + (f", {overlong} over its max-len" if overlong else ""))


def check(out, machine, sanitizer):
    """What @p out lacks of, or holds beside, the fuzzers the table gives a @p sanitizer build: a line each."""
    kinds = fuzzTables.loadBuildKinds()
    rows = selectRows(fuzzTables.loadTargets(kinds=kinds), machine, sanitizer)
    problems = []
    for row in rows:
        name = fuzzerName(row)
        if not os.access(out / name, os.X_OK) or not (out / name).is_file():
            problems.append(f"{name}: no executable")
        options = out / f"{name}.options"
        if not options.is_file():
            problems.append(f"{options.name}: missing")
        elif readOptions(options.read_text(encoding="utf-8")) != readOptions(optionsText(row, kinds)):
            problems.append(f"{options.name}: not the row's options")
        corpus = out / f"{name}_seed_corpus.zip"
        if not zipfile.is_zipfile(corpus):
            problems.append(f"{corpus.name}: no archive")
        else:
            with zipfile.ZipFile(corpus) as archive:
                if not archive.namelist():
                    problems.append(f"{corpus.name}: empty")
        if row["dictionary"] != "-" and not (out / f"{name}.dict").is_file():
            problems.append(f"{name}.dict: missing")
    expected = {fuzzerName(row) for row in rows}
    problems += [f"{path.name}: no row of this build" for path in sorted(out.glob("*_fuzzer"))
                 if path.name not in expected]
    return problems


def runFuzzer(command, environment, seconds):
    """Runs a fuzzer for at most @p seconds: its status (never 0 for one that had to be ended) and its output."""
    try:
        finished = subprocess.run(command, env=environment, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                  stdin=subprocess.DEVNULL, timeout=seconds, check=False)
        return finished.returncode, finished.stdout.decode("utf-8", "replace")
    except subprocess.TimeoutExpired as expired:
        return -1, (expired.stdout or b"").decode("utf-8", "replace") + f"\nended after {seconds} s\n"


# How much longer than its time a fuzzer may take before it is ended: its start, its seeds and its last input.
SMOKE_GRACE_SECONDS = 240


def smokeRow(out, row, seconds, findings, run):
    """Starts @p row's fuzzer bare, then on its corpus with its options, which writes the input of a failure into
    @p findings: the first failure's text, or none."""
    name = fuzzerName(row)
    program = str(out / name)
    options = readOptions((out / f"{name}.options").read_text(encoding="utf-8"))
    environment = dict(os.environ)
    for section in OPTIONS_SECTIONS:
        variable = f"{section.upper()}_OPTIONS"
        given = [environment[variable]] if environment.get(variable) else []
        environment[variable] = ":".join(given + [f"{key}={value}" for key, value in options[section].items()])
    with tempfile.TemporaryDirectory(prefix=f"{name}-") as scratch:
        corpus = pathlib.Path(scratch) / "corpus"
        corpus.mkdir()
        with zipfile.ZipFile(out / f"{name}_seed_corpus.zip") as archive:
            archive.extractall(corpus)
        flags = [f"-{key}={value}" for key, value in options["libfuzzer"].items()]
        if (out / f"{name}.dict").is_file():
            flags.append(f"-dict={out / name}.dict")
        prefix = f"-artifact_prefix={findings / name}-"
        # The bare `--` is OSS-Fuzz's own (its run_fuzzer and bad_build_check).
        bare = [program, "--", "-seed=1337", "-runs=4", prefix]
        full = [program, "--", *flags, f"-max_total_time={seconds}", "-print_final_stats=1",
                prefix, str(corpus)]
        for command, given in ((bare, dict(os.environ)), (full, environment)):
            status, output = run(command, given, seconds + SMOKE_GRACE_SECONDS)
            if status != 0:
                tail = "\n".join(output.splitlines()[-60:])
                return f"{' '.join(command)}\nexits with {status}:\n{tail}"
    return None


def smoke(out, rows, seconds, jobs, findings, run=runFuzzer):
    """Tries the fuzzers of @p rows, @p jobs at once, @p seconds each: the names of those that fail."""
    findings.mkdir(parents=True, exist_ok=True)
    failures = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as pool:
        for row, failure in zip(rows, pool.map(lambda row: smokeRow(out, row, seconds, findings, run), rows)):
            name = fuzzerName(row)
            print(f"{name}: {'passed' if failure is None else 'FAILED'}", flush=True)
            if failure is not None:
                failures.append(name)
                print(failure, flush=True)
    return failures


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    commands = parser.add_subparsers(dest="command", required=True)
    for name, text in (("stage", "writes a build's fuzzers into $OUT"), ("check", "holds $OUT to the table"),
                       ("smoke", "runs each fuzzer of $OUT")):
        command = commands.add_parser(name, help=text)
        command.add_argument("--out", required=True, type=pathlib.Path, help="$OUT")
        command.add_argument("--sanitizer", required=True, help="$SANITIZER")
        command.add_argument("--host", default=platform.machine().lower(), help="the host, as `uname -m` names it")
        if name == "stage":
            command.add_argument("--build", required=True, type=pathlib.Path, help="the build tree")
        if name == "smoke":
            command.add_argument("--seconds", required=True, type=int, help="how long each fuzzer runs")
            command.add_argument("--findings", required=True, type=pathlib.Path,
                                 help="the directory an input that fails is written into")
            command.add_argument("--jobs", type=int, default=os.cpu_count() or 1, help="how many run at once")
    arguments = parser.parse_args(argv)
    try:
        if arguments.command == "stage":
            stage(arguments.build.resolve(), arguments.out, arguments.host, arguments.sanitizer)
            return 0
        if arguments.command == "check":
            problems = check(arguments.out, arguments.host, arguments.sanitizer)
        else:
            rows = selectRows(fuzzTables.loadTargets(), arguments.host, arguments.sanitizer)
            problems = [f"{name}: failed its run" for name in smoke(arguments.out.resolve(), rows, arguments.seconds,
                                                                    arguments.jobs, arguments.findings.resolve())]
    except (StageError, fuzzTables.TableError) as error:
        problems = [str(error)]
    for problem in problems:
        print(f"oss-fuzz.py: {problem}", file=sys.stderr)
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
