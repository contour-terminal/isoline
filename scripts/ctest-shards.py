#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Splits a ctest suite into shards of equal measured duration, for CI jobs that each run one of them.

ctest's own -I Start,End,Stride takes every shard-th entry whatever it costs, so a run of slow entries (the
guard-page fuzz cases, the differential spec suites, the hostile budgets) can pile onto one shard and push
it past the job's cap while another idles. This script assigns by cost instead: longest first, each entry to
the shard with the least so far (the LPT heuristic), from the seconds a previous run measured
(scripts/<build>-test-times.txt, one table per sharded build: coverage, asan, asan-arm64, tsan, gcc-debug,
gcc-modules, gcc-cxx26, gcc-cxx26-modules, msvc-x64, msvc-arm64, macos-clang). Every job computes the same
partition from the same inputs, so the shards are disjoint and together run every test the preset selects (the
entries sharing a fixture on one shard, since ctest runs a selected entry's fixture setups wherever it runs); an
entry the table does not know yet (a quick one, or a new test) costs DEFAULT_SECONDS and still runs, on
whichever shard is lightest.

  shard   reads `ctest --show-only=json-v1` (the preset's selection) and prints the names of shard K of N,
          one per line, for `ctest --tests-from-file`; the shards' predicted minutes go to stderr.
  times   reads ctest logs (a CI job's, timestamps and all) and prints the table of measured seconds, of
          the entries that took RECORDED_SECONDS or more, for the named build: rerun it over every shard's
          log when the suite has grown or a shard's time has drifted from its prediction.

Usage: python3 -I scripts/ctest-shards.py shard --tests <tests.json> --times <times.txt> --shard K --shards N
                                          [--lane quick]
       python3 -I scripts/ctest-shards.py times --build <build> <ctest.log>... > scripts/<build>-test-times.txt
"""

import argparse
import json
import pathlib
import re
import sys

# The table records only the entries that took at least this many seconds: the 2026-12-02 coverage run's
# 182 such entries were 97 % of its time, and the 3,145 others averaged 0.05 s.
RECORDED_SECONDS = 1.0

# What an entry the table does not know is taken to cost, in seconds: about what an unrecorded one averages.
DEFAULT_SECONDS = 0.05

# One finished entry in a ctest log: `  12/345 Test  #67: name ....   Passed    1.23 sec`.
RESULT_LINE = re.compile(r"\d+/\d+ Test +#\d+: (\S+) .*?([0-9]+(?:\.[0-9]+)?) sec")

# The builds whose CI shards are balanced by a table of their own, scripts/<build>-test-times.txt: asan and
# asan-arm64 are the ASan job's on x86-64 and on arm64 (Cobalt 100), gcc-cxx26 and gcc-cxx26-modules the GCC 16
# C++26 job's two rows, msvc-x64 and msvc-arm64 the Windows MSVC job's debug builds on x64 and on ARM64,
# macos-clang the macOS job's on Apple silicon.
BUILDS = ("coverage", "asan", "asan-arm64", "tsan", "gcc-debug", "gcc-modules", "gcc-cxx26", "gcc-cxx26-modules",
          "msvc-x64", "msvc-arm64", "macos-clang")

# The quick lane's selection (`shard --lane quick`, the pull-request lane, docs/ci.md): the full lane (nightly,
# and a pull request labelled ci:full) runs every entry; the quick lane leaves out what costs much and rarely
# fails on a change that the rest passes. Two rules, both data:
#  - QUICK_SKIP_EXECUTABLES: the executables, the part of an entry's name before its first dot, whose entries are
#    stress, differential, fuzz, benchmark, timing and memory-cap runs: in run 47235346180 (2026-12-04) they
#    were 259 of the 347 minutes the ASan suite took serially on x86-64. isoline_crosshost_matrix is the goldens
#    of every CPU tier and bounds layout (#534), which a pull request of #528 runs by their ctest label `goldens`.
#  - QUICK_MAX_SECONDS: any other entry the build's table measured above this; the 19 such ASan entries were
#    54 more minutes.
# What remains takes 46 minutes under ASan, 23 under GCC debug, 30 under MSVC and 32 under Apple Clang (the
# tables of 2026-12-08).
# Entries sharing a fixture stay together: a group with one left-out member is left out whole, since ctest
# would run the member's fixture setups anyway.
QUICK_SKIP_EXECUTABLES = re.compile(
    r"^isoline_(hostile|differential_test|fuzz_test|benchmark|component_benchmark|timing|crosshost_matrix)|memory")
QUICK_MAX_SECONDS = 90.0
#  - QUICK_SKIP_ENTRIES: entries, by their whole name, that are differential runs inside an executable that is
#    not: the threads lanes' T1 parts, 1'000 programs compared on every engine (60 s each under ASan), and the spec
#    suite on debug code with every state compared, whose sample of every 64th (spec.debug-sample.*) it keeps. And
#    two scans that compile the sources for minutes: the enum-first tables', split into parts that each cost less than
#    QUICK_MAX_SECONDS, seven minutes in all, and the C API's precondition scan, ten.
#  - QUICK_KEEP_ENTRIES: entries kept whatever their measured cost, which QUICK_MAX_SECONDS would otherwise leave
#    out: the threads lanes' rest (the generator's shapes and the lanes' own cases) and
#    raceFreeModeIsScheduleIndependent, which the quick lane ran whole before T1 was split off (P21b Task 20). The
#    default goldens of both backends, whose further CPU tiers are isoline_crosshost_matrix, left out above; but not
#    isoline_crosshost_test.linux, which the ASan lane has left out for its cost before. And the two install
#    tests that cost more on Windows, install-core-cpp and install-examples: either would take every install test with
#    it, as they share a fixture.
QUICK_SKIP_ENTRIES = re.compile(
    r"^((isoline_threads_lanes_test\.t1|spec\.debug-(compare|step)(-stress)?|enum-tables-current)\."
    r"|c-api-require-reach$)")
QUICK_KEEP_ENTRIES = re.compile(
    r"^(isoline_threads_lanes_test(\.raceFreeModeIsScheduleIndependent)?|install-(core-cpp|examples)"
    r"|isoline_crosshost_(x64_)?test(\.(apple|windows|systemv|corpus\.[0-9]+))?)$")

LANES = ("full", "quick")

TIMES_HEADER = """\
# The seconds each ctest entry took under the {build} build, measured by CI (scripts/ctest-shards.py times
# over the shards' logs); scripts/ctest-shards.py shard balances the {build} shards by them. Only the
# ratios matter. Entries under a second are left out and cost the script's default, as a new one does.
"""


def testNames(showOnly):
    """The names of the entries in ctest's --show-only=json-v1 output, in its order."""
    return [test["name"] for test in showOnly["tests"]]


def fixtureGroups(showOnly):
    """The entries that share a fixture (FIXTURES_SETUP, FIXTURES_REQUIRED or FIXTURES_CLEANUP), directly or
    through another entry, as lists of names in ctest's order; an entry without a fixture is in none.

    ctest adds a selected entry's fixture setups to the run whatever the selection, so a group split across
    shards would run its setups on each of them."""
    parent = {}

    def root(node):
        while parent[node] != node:
            node = parent[node]
        return node

    order = []
    for test in showOnly["tests"]:
        for prop in test.get("properties", []):
            if prop["name"] not in ("FIXTURES_SETUP", "FIXTURES_REQUIRED", "FIXTURES_CLEANUP"):
                continue
            values = prop["value"] if isinstance(prop["value"], list) else [prop["value"]]
            for fixture in values:
                for node in (("test", test["name"]), ("fixture", fixture)):
                    parent.setdefault(node, node)
                parent[root(("test", test["name"]))] = root(("fixture", fixture))
            if values and test["name"] not in order:
                order.append(test["name"])
    groups = {}
    for name in order:
        groups.setdefault(root(("test", name)), []).append(name)
    return list(groups.values())


def parseTimes(text):
    """The table of `seconds name` lines as {name: seconds}; # comments and blank lines are skipped."""
    times = {}
    for number, line in enumerate(text.splitlines(), 1):
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        fields = line.split()
        if len(fields) != 2:
            raise ValueError(f"line {number}: expected `seconds name`, got {line!r}")
        times[fields[1]] = float(fields[0])
    return times


def partition(names, times, shards, groups=()):
    """Assigns each name to one of @p shards shards, longest first to the lightest (ties to the lowest shard);
    the names of each of @p groups go together, as one entry costing their sum.

    Returns a list of (seconds, [names]) per shard, each list in the order the names were given."""
    selected = set(names)
    units = {}
    for group in groups:
        members = [name for name in group if name in selected]
        if members:
            units[members[0]] = members
    grouped = {name for members in units.values() for name in members}
    units.update((name, [name]) for name in names if name not in grouped)
    cost = {key: sum(times.get(name, DEFAULT_SECONDS) for name in members) for key, members in units.items()}
    load = [0.0] * shards
    owner = {}
    for key in sorted(cost, key=lambda key: (-cost[key], key)):
        lightest = min(range(shards), key=lambda shard: (load[shard], shard))
        load[lightest] += cost[key]
        owner.update((name, lightest) for name in units[key])
    return [(load[shard], [name for name in names if owner[name] == shard]) for shard in range(shards)]


def isQuickSkippedByName(name):
    """Whether the quick lane leaves out the entry @p name by its executable or its own name."""
    executable = name.split(".", 1)[0]
    return QUICK_SKIP_EXECUTABLES.search(executable) is not None or QUICK_SKIP_ENTRIES.search(name) is not None


def isQuickSkipped(name, times):
    """Whether the quick lane leaves out the entry @p name: by its executable or its own name, or by its measured
    cost unless it is one the lane keeps whatever it costs."""
    if isQuickSkippedByName(name):
        return True
    return QUICK_KEEP_ENTRIES.search(name) is None and times.get(name, 0.0) > QUICK_MAX_SECONDS


def quickSelection(names, times, groups=()):
    """The quick lane's share of @p names: those isQuickSkipped() keeps, a fixture group of @p groups kept or left
    out whole. Returns (kept, left out), each a list in the order the names were given."""
    selected = set(names)
    leftOut = {name for name in names if isQuickSkipped(name, times)}
    for group in groups:
        members = [name for name in group if name in selected]
        if any(name in leftOut for name in members):
            leftOut.update(members)
    return [name for name in names if name not in leftOut], [name for name in names if name in leftOut]


def measuredTimes(logs):
    """{name: seconds} of every finished entry in the given ctest logs; a later log's entry wins."""
    times = {}
    for text in logs:
        for match in RESULT_LINE.finditer(text):
            times[match.group(1)] = float(match.group(2))
    return times


def formatTimes(times, build):
    """The table text of @p build for the entries of @p times that took RECORDED_SECONDS or more, slowest first,
    then by name."""
    rows = sorted(((name, seconds) for name, seconds in times.items() if seconds >= RECORDED_SECONDS),
                  key=lambda item: (-item[1], item[0]))
    return TIMES_HEADER.format(build=build) + "".join(f"{seconds:.2f} {name}\n" for name, seconds in rows)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    commands = parser.add_subparsers(dest="command", required=True)
    shard = commands.add_parser("shard", help="print the names of one shard")
    shard.add_argument("--tests", required=True, help="ctest --show-only=json-v1 output")
    shard.add_argument("--times", required=True, help="the measured seconds (scripts/<build>-test-times.txt)")
    shard.add_argument("--shard", type=int, required=True, help="which shard, from 1")
    shard.add_argument("--shards", type=int, required=True, help="how many shards")
    shard.add_argument("--lane", choices=LANES, default="full",
                       help="full: every entry the preset selects; quick: the pull-request lane's share of them")
    times = commands.add_parser("times", help="print the table of measured seconds from ctest logs")
    times.add_argument("--build", required=True, choices=BUILDS, help="the build the logs ran")
    times.add_argument("logs", nargs="+", help="ctest logs")
    args = parser.parse_args(argv)

    if args.command == "times":
        logs = [pathlib.Path(log).read_text(encoding="utf-8", errors="replace") for log in args.logs]
        measured = measuredTimes(logs)
        if not measured:
            raise SystemExit("no finished ctest entries in the logs")
        sys.stdout.write(formatTimes(measured, args.build))
        return 0

    if not 1 <= args.shard <= args.shards:
        parser.error(f"--shard must be within 1..{args.shards}")
    showOnly = json.loads(pathlib.Path(args.tests).read_text(encoding="utf-8"))
    names = testNames(showOnly)
    if not names:
        raise SystemExit("the preset selects no tests")
    table = parseTimes(pathlib.Path(args.times).read_text(encoding="utf-8"))
    groups = fixtureGroups(showOnly)
    if args.lane == "quick":
        names, leftOut = quickSelection(names, table, groups)
        print(f"quick lane: {len(leftOut)} tests left out, "
              f"{sum(table.get(name, DEFAULT_SECONDS) for name in leftOut) / 60:.1f} min measured "
              f"(the full lane runs them)", file=sys.stderr)
        # By name, those no rule names: a table's new measurement can cost the lane a test without a word otherwise.
        for name in leftOut:
            if not isQuickSkippedByName(name):
                print(f"quick lane: left out for its cost, or its fixture group's: {name} "
                      f"({table.get(name, DEFAULT_SECONDS):g} s)", file=sys.stderr)
        if not names:
            raise SystemExit("the quick lane selects no tests")
    shards = partition(names, table, args.shards, groups)
    unknown = sum(1 for name in names if name not in table)
    for number, (seconds, members) in enumerate(shards, 1):
        print(f"shard {number}/{args.shards}: {len(members)} tests, {seconds / 60:.1f} min measured",
              file=sys.stderr)
    print(f"{unknown} of {len(names)} tests not in {args.times}, each taken as {DEFAULT_SECONDS:g} s",
          file=sys.stderr)
    members = shards[args.shard - 1][1]
    if not members:
        raise SystemExit(f"shard {args.shard} of {args.shards} has no tests: fewer tests than shards")
    sys.stdout.write("".join(f"{name}\n" for name in members))
    return 0


if __name__ == "__main__":
    sys.exit(main())
