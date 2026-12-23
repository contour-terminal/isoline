#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""What ctest's JUnit report says of the entries scripts/windows-gate.sh asked it to run.

Prints "<outcome><TAB><name>" for every test case of the report, the outcome one of passed, skipped, disabled, failed
and notrun, and exits 0. When there is no report, it does not parse, or it lacks an entry of the list, it says so in
one line on standard error and exits 1: a run that reports nothing is no pass.

ctest (4.3.0) writes status="run" for a pass, "fail" for a failure, a crash or a timeout, "disabled" for a DISABLED
test, and "notrun" for both a skip, whose <skipped> message names SKIP_RETURN_CODE or SKIP_REGULAR_EXPRESSION, and a
test it could not start (a missing executable or file, a failed fixture).
"""

import argparse
import sys
import xml.etree.ElementTree as ElementTree
from pathlib import Path

OUTCOMES = {"run": "passed", "fail": "failed", "disabled": "disabled"}


def outcome(case):
    """The outcome of one <testcase>; a status this script does not know counts as not run."""
    status = case.get("status")
    if status == "notrun":
        skipped = case.find("skipped")
        if skipped is not None and skipped.get("message", "").startswith("SKIP_"):
            return "skipped"
    return OUTCOMES.get(status, "notrun")


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--tests", type=Path, required=True, help="the entries asked for, a name per line")
    parser.add_argument("--report", type=Path, required=True, help="ctest's --output-junit file")
    arguments = parser.parse_args()

    asked = arguments.tests.read_text(encoding="utf-8").splitlines()
    try:
        cases = list(ElementTree.parse(arguments.report).getroot().iter("testcase"))
    except FileNotFoundError:
        sys.exit(f"windows-gate: FAILED: ctest wrote no report at {arguments.report}: no result of {len(asked)} entries")
    except ElementTree.ParseError as error:
        sys.exit(f"windows-gate: FAILED: the report {arguments.report} does not parse: {error}")

    # The report may hold more than was asked for: ctest adds the fixtures a selected test requires.
    missing = sorted(set(asked) - {case.get("name") for case in cases})
    if missing:
        sys.exit(f"windows-gate: FAILED: the report {arguments.report} lacks {len(missing)} of {len(asked)} entries, "
                 f"the first {missing[0]}")
    for case in cases:
        print(f"{outcome(case)}\t{case.get('name')}")


if __name__ == "__main__":
    main()
