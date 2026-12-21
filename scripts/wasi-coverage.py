#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""The mechanical 100 % check's run half (P14a D11, Task 19): every bound WASI function in scope is reached by the
wasi-testsuite run or covered by a substitute test that passed, on every OS given.

    wasi-coverage.py --bound src/isoline/wasi/generated/BoundFunctions.cpp --substitutes tests/wasi/Substitutes.hpp
                     --logs <os>=<call-log file or directory>... --junit <os>=<Catch2 JUnit report or directory>...
                     [--scope all|p14a] [--output docs/wasi-coverage.md]

The obligations are BoundFunctions' rows, one per (path, direction); Coverage.witEqualsBound holds them equal to the
vendored WIT. They are two tables, never one count: WASI 0.3.2's functions in scope (all, the default since P14b
Task 18: every package; p14a: wasi:cli, wasi:clocks, wasi:filesystem, wasi:random), and the functions of the WASI 0.2.9 interfaces D13's exception
serves (paths `…@0.2.9#…`, and wasi:io, which has one version, bare). A call log holds one `<path> import|export` line
per function a run reached (`--wasi-call-log`); a directory's *.log files are one OS's run. A substitute counts on an
OS only when that OS's JUnit report shows its test passed (skipped is missing); a directory's *.xml files are one OS's
reports, one per test binary (isoline_wasi_test and isoline_wasi_http_test).

It writes the table (obligation by OS: `suite`, `substitute <test>`, or `—`) and exits 1 on a `—`, on a substitute
whose path is not bound, and on a stale substitute (one the suite reached on every OS); 0 otherwise, and 77 when a
call log is missing (CTest's SKIP_RETURN_CODE: the wasi-suite groups did not run).
Python standard library only.
"""

import argparse
import re
import sys
import xml.etree.ElementTree as ElementTree
from pathlib import Path

SKIPPED = 77
P14A_PACKAGES = ("wasi:cli/", "wasi:clocks/", "wasi:filesystem/", "wasi:random/")
BOUND_ROW = re.compile(r'BoundFunction \{ "([^"]+)", BindingDirection::(Import|Export)')
SUBSTITUTE_ROW = re.compile(
    r'\{\s*\.function =\s*"([^"]+)",\s*\.direction =\s*BindingDirection::(Import|Export),\s*'
    r'\.testName =\s*"([^"]+)",\s*(?:\.binary =\s*TestBinary::\w+,\s*)?\.services =\s*Services::(\w+),\s*'
    r'\.reason =\s*"([^"]*)"\s*\}')


def is_layer(path):
    """Whether a bound path is one of the WASI 0.2.9 layer's (D13)."""
    return "@0.2.9#" in path or path.startswith("wasi:io/")


def obligations_of(bound, scope):
    """The two tables of (path, direction): WASI 0.3.2's in scope, and the 0.2.9 layer's."""
    rows = [(path, direction.lower()) for path, direction in BOUND_ROW.findall(bound.read_text(encoding="utf-8"))]
    current = [row for row in rows if not is_layer(row[0]) and (scope == "all" or row[0].startswith(P14A_PACKAGES))]
    layer = [row for row in rows if is_layer(row[0])]
    return rows, current, layer


def substitutes_of(path):
    text = path.read_text(encoding="utf-8")
    return {(function, direction.lower()): test for function, direction, test, _services, _reason
            in SUBSTITUTE_ROW.findall(text)}


def reached_of(location):
    """The (path, direction) lines of one OS's call log(s)."""
    location = Path(location)
    files = sorted(location.glob("*.log")) if location.is_dir() else [location]
    reached = set()
    for file in files:
        for line in file.read_text(encoding="utf-8").splitlines():
            if line.strip():
                path, direction = line.rsplit(" ", 1)
                reached.add((path, direction))
    return reached


def passed_of(location):
    """The names of the tests one OS's Catch2 JUnit report(s) show passed."""
    location = Path(location)
    reports = sorted(location.glob("*.xml")) if location.is_dir() else [location]
    passed = set()
    for report in reports:
        for case in ElementTree.parse(report).getroot().iter("testcase"):
            if not any(child.tag in ("failure", "error", "skipped") for child in case):
                passed.add(case.get("name"))
    return passed


def pairs(values, option):
    result = {}
    for value in values or []:
        name, separator, location = value.partition("=")
        if not separator:
            raise SystemExit(f"{option} takes <os>=<path>, not {value}")
        result[name] = location
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--bound", required=True)
    parser.add_argument("--substitutes", required=True)
    parser.add_argument("--logs", nargs="+", required=True)
    parser.add_argument("--junit", nargs="+", required=True)
    parser.add_argument("--scope", choices=("all", "p14a"), default="all")
    parser.add_argument("--output")
    options = parser.parse_args()

    logs = pairs(options.logs, "--logs")
    reports = pairs(options.junit, "--junit")
    if set(logs) != set(reports):
        raise SystemExit(f"--logs names {sorted(logs)}, --junit names {sorted(reports)}: one of each per OS")
    systems = sorted(logs)
    missing = [location for location in logs.values() if not Path(location).exists()]
    if missing:
        print(f"SKIP: no call log at {', '.join(missing)} (the wasi-suite groups did not run)")
        return SKIPPED
    reached = {name: reached_of(location) for name, location in logs.items()}
    passed = {name: passed_of(location) for name, location in reports.items()}
    rows, current, layer = obligations_of(Path(options.bound), options.scope)
    substitutes = substitutes_of(Path(options.substitutes))

    problems = []
    for obligation in sorted(set(substitutes) - set(rows)):
        problems.append(f"substitute of an unbound function: {obligation[0]} {obligation[1]}")
    for obligation in sorted(substitutes):
        if all(obligation in reached[name] for name in systems):
            problems.append(f"stale substitute (the suite reaches it on every OS): {obligation[0]} {obligation[1]}")

    def cell(obligation, name):
        if obligation in reached[name]:
            return "suite"
        test = substitutes.get(obligation)
        if test is not None and test in passed[name]:
            return f"substitute `{test}`"
        problems.append(f"{name}: neither reached nor substituted by a passed test: {obligation[0]} {obligation[1]}")
        return "—"

    lines = ["# WASI coverage", "",
             "Generated by `scripts/wasi-coverage.py` (P14a D11): each bound function, by OS, is reached by the "
             "wasi-testsuite run (`suite`), covered by a substitute test that passed there, or neither (`—`).", ""]
    for title, table in ((f"WASI 0.3.2 ({options.scope})", current),
                         ("WASI 0.2.9, D13's exception (docs/conformance.md)", layer)):
        cells = [[cell(obligation, name) for name in systems] for obligation in table]
        covered = sum(1 for row in cells if "—" not in row)
        lines += [f"## {title}: {covered} of {len(table)}", "",
                  "| Function | Direction | " + " | ".join(systems) + " |",
                  "|---|---|" + "---|" * len(systems)]
        lines += [f"| `{path}` | {direction} | " + " | ".join(row) + " |"
                  for (path, direction), row in zip(table, cells)]
        lines.append("")
        print(f"{title}: {covered} of {len(table)} covered on {', '.join(systems)}")
    if options.output:
        Path(options.output).write_text("\n".join(lines), encoding="utf-8")
    for problem in problems:
        print(problem)
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
