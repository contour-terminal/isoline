#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""The translation units the quick lane's clang-tidy checks (docs/ci.md): those a change can give a finding.

A translation unit is checked when its source changed, or when it includes a changed file, directly or through
other first-party headers. The full lane checks every one. Prints the objects to build, one per line, relative
to the build tree (the `output` of each compile_commands.json entry), for `cmake --build --target`; or `ALL`
when a changed file can change every unit's findings (ALL_TRIGGERS); or nothing when no unit is affected.

The include graph is read from the sources (`#include "x"` and `#include <x>`), an include resolved to every
first-party file whose path ends with it: over-approximate where two files share a tail, never missing one.
A generated header (out of the source tree) is not followed; its generator's inputs are covered by
ALL_TRIGGERS or by the unit that includes it changing.

With --modules instead of --changed it prints the objects of a C++ modules build (ISOLINE_MODULES) that only
such a build compiles: the module interface units (.cppm) and the units that import one, whose commands read a
module map. Every other unit compiles there as it does without modules, so the clang-tidy job has checked it
already; the modules lane's clang-tidy checks these alone.

Usage: python3 -I scripts/tidy-selection.py --compile-commands <build>/compile_commands.json --source-dir .
       (--changed <file listing the changed paths, relative to the source tree> | --modules)
"""

import argparse
import json
import pathlib
import posixpath
import re
import sys

# Changes that can change any unit's findings: the check set, the flags every unit compiles with, another core-cpp,
# whose headers no graph of this tree's files holds.
ALL_TRIGGERS = (
    re.compile(r"^\.clang-tidy$"),
    re.compile(r"^CMakeLists\.txt$"),
    re.compile(r"^CMakePresets\.json$"),
    re.compile(r"^cmake/Isoline(Pedantic|LanguageFeatures|Options|CoreCppPin)\.cmake$"),
)

SOURCE_SUFFIXES = (".c", ".cc", ".cpp", ".cxx", ".h", ".hh", ".hpp", ".hxx", ".inc", ".def", ".ipp", ".cppm")
# The first-party directories, relative to the source tree: what the units checked come from.
FIRST_PARTY_DIRECTORIES = ("src", "tests", "benchmarks", "vendor/core-cpp")

INCLUDE = re.compile(r'^\s*#\s*include\s*[<"]([^>"]+)[>"]', re.M)


def includeGraph(files):
    """{file: [the files it includes]} over @p files ({path: text}), an include resolved by path tail."""
    byTail = {}
    for path in files:
        parts = path.split("/")
        for start in range(len(parts)):
            byTail.setdefault("/".join(parts[start:]), []).append(path)
    return {path: sorted({target for name in INCLUDE.findall(text) for target in byTail.get(name, ())})
            for path, text in files.items()}


def affected(changed, graph):
    """@p changed and every file of @p graph that includes one of them, directly or transitively."""
    includers = {}
    for path, targets in graph.items():
        for target in targets:
            includers.setdefault(target, set()).add(path)
    seen = set(changed)
    pending = list(changed)
    while pending:
        for includer in includers.get(pending.pop(), ()):
            if includer not in seen:
                seen.add(includer)
                pending.append(includer)
    return seen


def slashes(path):
    """@p path with forward slashes, as compile_commands.json spells it on every platform but Windows."""
    return path.replace("\\", "/")


def firstPartyObjects(entries, sourceDir):
    """(source relative to @p sourceDir, object relative to the build tree, entry) of each of @p entries
    (compile_commands.json's) that compiles a first-party source to an object."""
    prefix = slashes(str(sourceDir)).rstrip("/") + "/"
    for entry in entries:
        # Lexically, in forward slashes: the entries are the build's own, absolute and normalized but for
        # `..`, and resolving them against this file system would make them another platform's paths.
        file = slashes(entry["file"])
        if not (file.startswith("/") or re.match(r"^[A-Za-z]:/", file)):
            file = posixpath.join(slashes(entry["directory"]), file)
        source = posixpath.normpath(file)
        if not source.startswith(prefix) or "output" not in entry:
            continue
        # Ninja names its outputs relative to the build tree, the entry's directory; CMake writes some
        # versions' `output` absolute.
        output = slashes(entry["output"])
        directory = slashes(entry["directory"]).rstrip("/") + "/"
        yield source[len(prefix):], output[len(directory):] if output.startswith(directory) else output, entry


def selection(changed, files, entries, sourceDir):
    """`ALL`, or the sorted objects of @p entries (compile_commands.json's) whose source @p changed affects."""
    if any(rule.search(path) for path in changed for rule in ALL_TRIGGERS):
        return "ALL"
    touched = affected({path for path in changed if path in files}, includeGraph(files))
    return sorted({output for source, output, _ in firstPartyObjects(entries, sourceDir) if source in touched})


def moduleUnits(entries, sourceDir):
    """The sorted objects of @p entries (compile_commands.json's) that only a C++ modules build compiles: a
    module interface unit, or a unit whose command reads a module map (it imports a module)."""
    def isModuleUnit(source, entry):
        command = entry.get("command") or " ".join(entry.get("arguments", []))
        return source.endswith(".cppm") or ".modmap" in command

    firstParty = tuple(f"{top}/" for top in FIRST_PARTY_DIRECTORIES)
    return sorted({output for source, output, entry in firstPartyObjects(entries, sourceDir)
                   if source.startswith(firstParty) and isModuleUnit(source, entry)})


def firstPartyFiles(sourceDir):
    """{path relative to @p sourceDir: text} of every C/C++ file under the first-party directories."""
    files = {}
    for top in FIRST_PARTY_DIRECTORIES:
        for path in sorted((sourceDir / top).rglob("*")):
            if path.suffix in SOURCE_SUFFIXES and path.is_file():
                files[path.relative_to(sourceDir).as_posix()] = path.read_text(encoding="utf-8", errors="replace")
    return files


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--compile-commands", required=True)
    parser.add_argument("--source-dir", required=True)
    scope = parser.add_mutually_exclusive_group(required=True)
    scope.add_argument("--changed")
    scope.add_argument("--modules", action="store_true")
    args = parser.parse_args(argv)
    sourceDir = pathlib.Path(args.source_dir).resolve()
    entries = json.loads(pathlib.Path(args.compile_commands).read_text(encoding="utf-8"))
    if args.modules:
        result = moduleUnits(entries, sourceDir)
        print(f"{len(result)} module translation units", file=sys.stderr)
        sys.stdout.write("".join(f"{output}\n" for output in result))
        return 0
    changed = {line.strip() for line in pathlib.Path(args.changed).read_text(encoding="utf-8").splitlines()
               if line.strip()}
    result = selection(changed, firstPartyFiles(sourceDir), entries, sourceDir)
    if result == "ALL":
        print("ALL")
    else:
        print(f"{len(changed)} changed files select {len(result)} translation units", file=sys.stderr)
        sys.stdout.write("".join(f"{output}\n" for output in result))
    return 0


if __name__ == "__main__":
    sys.exit(main())
