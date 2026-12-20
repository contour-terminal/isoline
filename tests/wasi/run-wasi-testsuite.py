#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Runs the pinned wasi-testsuite's groups against `isoline run` (P14a D12).

    run-wasi-testsuite.py --isoline PROGRAM --suite DIRECTORY --work DIRECTORY --groups cli,clocks,...
                          --report REPORT.json [--call-log-dir DIRECTORY]
    run-wasi-testsuite.py --check-skips REPORT.json...
    run-wasi-testsuite.py --check-groups --suite DIRECTORY

--suite is what scripts/fetch-wasi-testsuite.py fetched (source/, prebuilt/, venv/). The wrapper stages one suite
directory per guest under --work/<group>/ from SuiteGroups.py (a guest no row lists, or a row without its guest, fails
staging), each with its own copy of the root its JSON names: the upstream runner shares a root between the guests of
a suite directory and leaves the `*.cleanup` symbolic links they make (its cleanup skips links), so one guest's
`parent.cleanup` would be the next one's unexpected entry. It warms the tool by loading each guest with
`isoline run --prepare-only` (untimed), and runs the upstream runner from the fetched venv once per group, on the
group's staged directories, with this directory's adapter, its per-test timeout 30 s times
ISOLINE_WASI_SUITE_TIMEOUT_SCALE. Each test's result is recorded in the report; a failure whose standard error
carries every marker of a SKIP_REASONS row is held as a skip of that reason (NeedsWasi029Layer: the guest is blocked
by a WASI 0.2 import outside D13's exception). It exits 1 on any other failure, 0 otherwise, and 77 when the suite
was not fetched (CTest's SKIP_RETURN_CODE).

--check-skips exits 1 when a report holds any skip (`wasi-suite-skips-are-zero`), 77 when no report exists.
--check-groups checks SuiteGroups.py against the fetched guests alone (`SuiteGroups.complete`).
Python standard library only (the runner's own packages live in the fetched venv).
"""

import argparse
import json
import os
import shutil
import subprocess
import sys
from collections import Counter
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import SuiteGroups  # noqa: E402  (after the path, which -I leaves out)

SKIPPED = 77
PREPARE_TIMEOUT_SECONDS = 1800
NOT_FETCHED = "wasi-testsuite not fetched (build the target wasi-testsuite-fetch)"


class StagingError(Exception):
    """The fetched guests and SuiteGroups.py disagree."""


def guests_of(suite):
    return {path.stem: path for path in (suite / "prebuilt").glob("*.wasm")}


def check_groups(suite):
    """Every fetched guest listed once, every row's guest present."""
    guests = guests_of(suite)
    names = Counter(row.name for row in SuiteGroups.SUITE_GROUPS)
    repeated = sorted(name for name, count in names.items() if count > 1)
    unlisted = sorted(set(guests) - set(names))
    missing = sorted(set(names) - set(guests))
    problems = []
    if repeated:
        problems.append(f"listed more than once: {', '.join(repeated)}")
    if unlisted:
        problems.append(f"not in SuiteGroups.py: {', '.join(unlisted)}")
    if missing:
        problems.append(f"no guest for: {', '.join(missing)}")
    if problems:
        raise StagingError("; ".join(problems))


def stage(suite, work, group):
    """The suite directories of one group, one per guest: the guest, its JSON and a copy of what the JSON names, and
    the manifest. A guest's directory is named as the guest is."""
    prebuilt = suite / "prebuilt"
    directory = work / group
    shutil.rmtree(directory, ignore_errors=True)
    directory.mkdir(parents=True)
    rows = [row for row in SuiteGroups.SUITE_GROUPS if row.group == group]
    for row in rows:
        own = directory / row.name
        own.mkdir()
        shutil.copy2(prebuilt / "manifest.json", own / "manifest.json")
        shutil.copy2(prebuilt / f"{row.name}.wasm", own / f"{row.name}.wasm")
        config = prebuilt / f"{row.name}.json"
        if not config.exists():
            continue
        shutil.copy2(config, own / config.name)
        root = json.loads(config.read_text(encoding="utf-8")).get("root")
        if root:
            shutil.copytree(prebuilt / root, own / root, symlinks=True)
    return directory, rows


def warm(isoline, directory, rows, environment):
    """Loads every guest once (`--prepare-only`), untimed: what each refuses is kept for the report."""
    refusals = {}
    for row in rows:
        result = subprocess.run([isoline, "run", "--prepare-only", str(directory / row.name / f"{row.name}.wasm")],
                                capture_output=True, text=True, env=environment, timeout=PREPARE_TIMEOUT_SECONDS,
                                check=False)
        if result.returncode != 0:
            refusals[row.name] = f"exit {result.returncode}: {result.stderr.strip()}"
    return refusals


def run_runner(suite, directories, json_output, environment):
    """The upstream runner, from the fetched venv, on the staged directories."""
    python = suite / "venv" / ("Scripts" if os.name == "nt" else "bin") / ("python.exe" if os.name == "nt" else "python")
    source = suite / "source"
    adapter = Path(__file__).resolve().parent / "isoline_adapter.py"
    # -I keeps the user's site and PYTHONPATH out, and the script's directory too, so the runner's package is put on
    # the path explicitly.
    bootstrap = ("import runpy, sys; sys.path.insert(0, sys.argv[1]); sys.argv = sys.argv[1:]; "
                 "runpy.run_module('wasi_test_runner', run_name='__main__', alter_sys=True)")
    command = [str(python), "-I", "-c", bootstrap, str(source), "-t", *(str(path) for path in directories),
               "-r", str(adapter), "--json-output-location", str(json_output), "--disable-colors"]
    return subprocess.run(command, env=environment, capture_output=True, text=True, check=False)


def skip_reason_of(failures):
    text = "\n".join(failures)
    for reason in SuiteGroups.SKIP_REASONS:
        if all(marker in text for marker in reason.stderrMarkers):
            return reason.name
    return None


# The upstream runner's outcomes (wasi_test_runner/test_case.py's Outcome) as the report counts them. No expectation
# file is passed, so an expected failure (xfail, xpass) is never one Isoline asked for: both count as failed, as does
# an outcome this table does not know.
RUNNER_OUTCOMES = {"pass": "passed", "skip": "skipped", "fail": "failed", "xfail": "failed", "xpass": "failed"}


def summarize(group, runner_json, rows, refusals):
    """The group's report: each test's outcome, and the counts."""
    tests = {}
    if runner_json.exists():
        for suite in json.loads(runner_json.read_text(encoding="utf-8")).get("results", []):
            for test in suite.get("tests", []):
                tests[test["name"]] = test
    entries = []
    for row in rows:
        test = tests.get(row.name)
        if test is None:
            entries.append({"name": row.name, "outcome": "failed",
                            "detail": refusals.get(row.name, "the runner reported no result")})
            continue
        outcome = RUNNER_OUTCOMES.get(test.get("outcome", ""), "failed")
        failures = test.get("failures", [])
        if outcome == "passed":
            entries.append({"name": row.name, "outcome": "passed"})
        elif outcome == "skipped":
            entries.append({"name": row.name, "outcome": "skipped", "reason": "runner", "detail": failures})
        else:
            reason = skip_reason_of(failures)
            if reason is not None:
                entries.append({"name": row.name, "outcome": "skipped", "reason": reason})
            else:
                entries.append({"name": row.name, "outcome": "failed", "detail": failures})
    counts = Counter(entry["outcome"] for entry in entries)
    reasons = Counter(entry["reason"] for entry in entries if entry["outcome"] == "skipped")
    return {"group": group, "passed": counts["passed"], "failed": counts["failed"], "skipped": counts["skipped"],
            "skipReasons": dict(reasons), "tests": entries}


def run_groups(options):
    suite = Path(options.suite).resolve()
    if not (suite / "prebuilt").is_dir() or not (suite / "source").is_dir():
        print(f"SKIP: {NOT_FETCHED}")
        return SKIPPED
    check_groups(suite)
    work = Path(options.work).resolve()
    work.mkdir(parents=True, exist_ok=True)
    environment = {name: value for name, value in os.environ.items() if not name.startswith("CONTOUR_")}
    environment["ISOLINE_PROGRAM"] = str(Path(options.isoline).resolve())
    environment.setdefault("ISOLINE_WASI_SUITE_TIMEOUT_SCALE", "1")
    if options.call_log_dir:
        Path(options.call_log_dir).mkdir(parents=True, exist_ok=True)
        environment["ISOLINE_WASI_CALL_LOG_DIR"] = str(Path(options.call_log_dir).resolve())
    reports = []
    for group in options.groups.split(","):
        directory, rows = stage(suite, work, group)
        refusals = warm(environment["ISOLINE_PROGRAM"], directory, rows, environment)
        runner_json = work / f"{group}.runner.json"
        runner_json.unlink(missing_ok=True)
        runner = run_runner(suite, [directory / row.name for row in rows], runner_json, environment)
        (work / f"{group}.runner.log").write_text(runner.stdout + runner.stderr, encoding="utf-8")
        reports.append(summarize(group, runner_json, rows, refusals))
    report = {"groups": reports}
    Path(options.report).write_text(json.dumps(report, indent=2), encoding="utf-8")
    failed = 0
    for entry in reports:
        reasons = ", ".join(f"{name} {count}" for name, count in sorted(entry["skipReasons"].items()))
        print(f"{entry['group']}: {entry['passed']} passed, {entry['failed']} failed, {entry['skipped']} skipped"
              + (f" ({reasons})" if reasons else ""))
        for test in entry["tests"]:
            if test["outcome"] == "failed":
                print(f"  FAILED {test['name']}: {test.get('detail')}")
        failed += entry["failed"]
    return 1 if failed else 0


def check_skips(paths):
    reports = [Path(path) for path in paths if Path(path).exists()]
    if not reports:
        print(f"SKIP: no report ({NOT_FETCHED})")
        return SKIPPED
    skips = []
    for path in reports:
        for entry in json.loads(path.read_text(encoding="utf-8"))["groups"]:
            skips += [f"{entry['group']}/{test['name']}: {test.get('reason')}" for test in entry["tests"]
                      if test["outcome"] == "skipped"]
    for skip in skips:
        print(f"skipped {skip}")
    print(f"{len(skips)} skipped")
    return 1 if skips else 0


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--isoline")
    parser.add_argument("--suite")
    parser.add_argument("--work")
    parser.add_argument("--groups", default=",".join(SuiteGroups.LOCAL_GROUPS))
    parser.add_argument("--report")
    parser.add_argument("--call-log-dir")
    parser.add_argument("--check-skips", nargs="+")
    parser.add_argument("--check-groups", action="store_true")
    options = parser.parse_args()
    try:
        if options.check_skips:
            return check_skips(options.check_skips)
        if options.check_groups:
            suite = Path(options.suite).resolve()
            if not (suite / "prebuilt").is_dir():
                print(f"SKIP: {NOT_FETCHED}")
                return SKIPPED
            check_groups(suite)
            print(f"{len(SuiteGroups.SUITE_GROUPS)} guests, each listed once")
            return 0
        if not (options.isoline and options.suite and options.work and options.report):
            parser.error("give --isoline, --suite, --work and --report")
        return run_groups(options)
    except StagingError as error:
        print(f"staging: {error}")
        return 1


if __name__ == "__main__":
    sys.exit(main())
