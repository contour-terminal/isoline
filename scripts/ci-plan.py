#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Decides the Build workflow's lane, and the sharded jobs' matrices for it (docs/ci.md).

Two lanes:
  quick  a pull request's and a master push's: the five jobs the ruleset requires, each on fewer shards, each
         shard running the quick share of its suite (scripts/ctest-shards.py --lane quick); every other job
         is skipped. Its aim is a verdict within about 20 minutes, beside the other pull requests' runs.
  full   the nightly run's, a dispatch's, and a pull request's labelled ci:full: every job, every entry, on
         every architecture, as the workflow ran before the lanes.
Adding ci:full to an open pull request starts the full lane at once, through .github/workflows/ci-full.yml,
which calls this workflow; the next push to it runs the full lane here too, since the label is on it.

The matrices are data: MATRICES holds one list of rows per sharded job and lane, each row the job's matrix
`include` entry. A shard more or less is an edit of a row's `shards`, never of the workflow.

Usage: python3 -I scripts/ci-plan.py >> "$GITHUB_OUTPUT"
       reading GITHUB_EVENT_NAME, GITHUB_REF and GITHUB_EVENT_PATH as GitHub Actions sets them, and
       ISOLINE_CI_LANE, a dispatch's choice (quick or full; empty: full).
"""

import json
import os
import pathlib
import sys

# The label that runs the full lane on a pull request.
FULL_LABEL = "ci:full"

# The branch whose full runs publish (badges, reports) and refresh the compile caches.
DEFAULT_BRANCH_REF = "refs/heads/master"


def shardRows(count, **fields):
    """@p count matrix rows of @p fields, numbered shard 1 to @p count of @p count."""
    return [dict(fields, shard=shard, shards=count) for shard in range(1, count + 1)]


ASAN_X64 = {"arch": "x64", "runner": "ubuntu-24.04", "suffix": "", "times": "asan", "hardening": "",
            "features": "", "pace": "clang-asan-x64"}
# Cobalt 100 (Neoverse N2): the runner VM's kernel reports PAC (paca) but not BTI, so the Arm64Hardening cases
# must prove PAC on silicon here; BTI's proof is qemu max's (arm64-cross.sh).
ASAN_ARM64 = {"arch": "arm64", "runner": "ubuntu-24.04-arm", "suffix": " arm64", "times": "asan-arm64",
              "hardening": "pac", "features": "paca", "pace": "clang-asan-arm64"}
MSVC_X64 = {"arch": "x64", "runner": "windows-latest", "suffix": "", "tests": "", "pace": "msvc-debug-x64"}
# Pace ships no Windows ARM64 build: the ARM64 rows compile without a cache (`pace` empty).
MSVC_ARM64 = {"arch": "arm64", "runner": "windows-11-arm", "suffix": " ARM64", "tests": "-L unit", "pace": ""}

# One entry per sharded job: its rows in each lane. Shard counts are sized from the measured tables
# (scripts/<build>-test-times.txt): the full lane's as the jobs' comments derive them, the quick lane's so that
# a shard's quick share takes about 10 minutes of tests (46 minutes under ASan on x86-64: four shards; 23
# under GCC debug: two; 30 under MSVC on x64: two; 32 under Apple Clang: three; the tables of 2026-12-08).
MATRICES = {
    "asan": {
        "full": shardRows(10, lane="full", **ASAN_X64) + shardRows(17, lane="full", **ASAN_ARM64),
        "quick": shardRows(4, lane="quick", **ASAN_X64),
    },
    # Release too in the full lane: its optimizer raises warnings, -Wmaybe-uninitialized among them, Debug
    # does not.
    "gcc": {
        "full": shardRows(3, lane="full", preset="gcc-debug", pace="gcc-debug")
        + shardRows(1, lane="full", preset="gcc-release", pace="gcc-release"),
        "quick": shardRows(2, lane="quick", preset="gcc-debug", pace="gcc-debug"),
    },
    "msvc": {
        "full": shardRows(4, lane="full", **MSVC_X64) + shardRows(6, lane="full", **MSVC_ARM64),
        "quick": shardRows(2, lane="quick", **MSVC_X64),
    },
    "macos": {
        "full": shardRows(4, lane="full", pace="macos-clang"),
        "quick": shardRows(3, lane="quick", pace="macos-clang"),
    },
}

LANES = ("quick", "full")


def pullRequestLane(event):
    """The lane of a pull_request event: full when the pull request carries ci:full, else quick."""
    labels = {label.get("name") for label in event.get("pull_request", {}).get("labels", [])}
    return "full" if FULL_LABEL in labels else "quick"


def plan(eventName, ref, event, dispatchLane):
    """The plan of a run: {lane, publish, matrices}. publish is whether the run is the default branch's full run
    that publishes its reports and refreshes the compile caches: the nightly one, or a dispatch of the full lane."""
    if eventName == "schedule":
        lane = "full"
    elif eventName == "workflow_dispatch":
        lane = dispatchLane or "full"
        if lane not in LANES:
            raise SystemExit(f"unknown lane {lane!r}: expected one of {', '.join(LANES)}")
    elif eventName == "pull_request":
        lane = pullRequestLane(event)
    else:
        lane = "quick"
    publish = lane == "full" and eventName in ("schedule", "workflow_dispatch") and ref == DEFAULT_BRANCH_REF
    matrices = {job: {"include": lanes[lane]} for job, lanes in MATRICES.items()}
    return {"lane": lane, "publish": publish, "matrices": matrices}


def outputs(result):
    """The plan as GITHUB_OUTPUT lines: lane, publish, and one <job>_matrix per sharded job (an underscore: an
    expression reads it as needs.plan.outputs.<job>_matrix)."""
    lines = [f"lane={result['lane']}", f"publish={'true' if result['publish'] else 'false'}"]
    lines += [f"{job}_matrix={json.dumps(matrix, separators=(',', ':'))}" for job, matrix in result["matrices"].items()]
    return "".join(f"{line}\n" for line in lines)


def main():
    eventPath = os.environ.get("GITHUB_EVENT_PATH", "")
    event = json.loads(pathlib.Path(eventPath).read_text(encoding="utf-8")) if eventPath else {}
    result = plan(os.environ.get("GITHUB_EVENT_NAME", ""), os.environ.get("GITHUB_REF", ""), event,
                  os.environ.get("ISOLINE_CI_LANE", ""))
    print(f"lane {result['lane']}, publish {result['publish']}", file=sys.stderr)
    sys.stdout.write(outputs(result))
    return 0


if __name__ == "__main__":
    sys.exit(main())
