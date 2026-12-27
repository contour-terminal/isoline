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

With --shard K --shards N (and --changed or --all) it prints shard K's share of the objects, in place of `ALL` too: a
whole tree takes a hosted runner longer than a job may run. --built names a file with what the build builds, `ninja -t
inputs all`: an object outside it is left out (a case that must not compile among them), and one of it that no
command of compile_commands.json makes, so that no shard would have it, is an error.

Usage: python3 -I scripts/tidy-selection.py --compile-commands <build>/compile_commands.json --source-dir .
       (--changed <file listing the changed paths, relative to the source tree> | --all | --modules)
       [--built <file> --shard K --shards N]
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
FIRST_PARTY_DIRECTORIES = ("src", "tests", "benchmarks")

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


def affectedUnits(changed, files):
    """How many sources of @p files a change of the paths @p changed makes clang-tidy check, None for every one: what
    scripts/ci-plan.py sizes the job by, before any build tree is configured."""
    if any(rule.search(path) for path in changed for rule in ALL_TRIGGERS):
        return None
    touched = affected({path for path in changed if path in files}, includeGraph(files))
    return sum(1 for path in touched if path.endswith((".c", ".cc", ".cpp", ".cxx")))


# What a unit costs beside its own size, in bytes: its headers, which are most of a compile. From a line fitted to the
# compile times of 1394 units of a debug tree (2026-12-27): 7.6 seconds, and 0.074 more a KiB.
UNIT_BASE_BYTES = 100 * 1024


def isDependency(path):
    """Whether @p path, a source or an object, is a fetched dependency's, which clang-tidy does not check."""
    return "_deps/" in path


def builtUnits(entries, sourceDir, built, wanted=None):
    """{object: source} of the units of @p entries (compile_commands.json's) that the build builds, @p built being
    what `ninja -t inputs all` lists; of the objects @p wanted alone, when given. Raises ValueError for an object the
    build builds and no entry makes: no shard would have it."""
    units = {output: source for source, output, _ in firstPartyObjects(entries, sourceDir)}
    objects = {path for path in map(slashes, built) if path.endswith((".o", ".obj")) and not isDependency(path)}
    unlisted = sorted(objects - units.keys())
    if unlisted:
        raise ValueError(f"{len(unlisted)} objects of the build are in no compile command: {', '.join(unlisted[:5])}")
    return {output: source for output, source in units.items()
            if output in objects and (wanted is None or output in wanted)}


def partition(units, sizes, shards):
    """The objects of @p units ({object: source}) as @p shards sorted lists, of about equal cost: the tests' units
    first, which cost the most, so that they spread evenly, then the others, each time the costliest to the lightest
    shard (ties to the lowest). @p sizes holds the sources' sizes in bytes; one not there, a generated source not
    generated yet, counts as empty."""
    load = [0] * shards
    owned = [[] for _ in range(shards)]
    def cost(output):
        return UNIT_BASE_BYTES + sizes.get(units[output], 0)
    for output in sorted(units, key=lambda output: (not units[output].endswith("_test.cpp"), -cost(output), output)):
        lightest = min(range(shards), key=lambda shard: (load[shard], shard))
        load[lightest] += cost(output)
        owned[lightest].append(output)
    return [sorted(members) for members in owned]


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
    scope.add_argument("--all", action="store_true")
    scope.add_argument("--modules", action="store_true")
    parser.add_argument("--built", help="what the build builds: `ninja -t inputs all`")
    parser.add_argument("--shard", type=int, help="print this shard's objects alone, from 1 (with --shards, --built)")
    parser.add_argument("--shards", type=int, help="how many shards the objects are split into")
    args = parser.parse_args(argv)
    sharding = (args.built, args.shard, args.shards)
    if any(value is not None for value in sharding):
        if None in sharding or args.modules or not 1 <= args.shard <= args.shards:
            parser.error("--shard K needs --shards N, 1 <= K <= N, and --built, and no --modules")
    elif args.all:
        parser.error("--all needs --built, --shard and --shards")
    sourceDir = pathlib.Path(args.source_dir).resolve()
    entries = json.loads(pathlib.Path(args.compile_commands).read_text(encoding="utf-8"))
    if args.modules:
        result = moduleUnits(entries, sourceDir)
        print(f"{len(result)} module translation units", file=sys.stderr)
        sys.stdout.write("".join(f"{output}\n" for output in result))
        return 0
    result = "ALL"
    changed = set()
    if not args.all:
        changed = {line.strip() for line in pathlib.Path(args.changed).read_text(encoding="utf-8").splitlines()
                   if line.strip()}
        result = selection(changed, firstPartyFiles(sourceDir), entries, sourceDir)
    if args.built is not None:
        built = pathlib.Path(args.built).read_text(encoding="utf-8").splitlines()
        try:
            units = builtUnits(entries, sourceDir, built, None if result == "ALL" else set(result))
        except ValueError as error:
            raise SystemExit(f"tidy-selection: {error}") from error
        sizes = {source: (sourceDir / source).stat().st_size for source in set(units.values())
                 if (sourceDir / source).is_file()}
        shards = partition(units, sizes, args.shards)
        print(f"{len(units)} translation units of {'every one' if result == 'ALL' else len(result)}, in shards of "
              f"{', '.join(str(len(members)) for members in shards)}", file=sys.stderr)
        sys.stdout.write("".join(f"{output}\n" for output in shards[args.shard - 1]))
        return 0
    if result == "ALL":
        print("ALL")
    else:
        print(f"{len(changed)} changed files select {len(result)} translation units", file=sys.stderr)
        sys.stdout.write("".join(f"{output}\n" for output in result))
    return 0


if __name__ == "__main__":
    sys.exit(main())
