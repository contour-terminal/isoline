#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Decides the Build workflow's lane, and the sharded jobs' matrices for it (docs/ci.md).

Two lanes:
  quick  a pull request's, a merge group's and a master push's: the five jobs the ruleset requires, each on fewer
         shards, each shard running the quick share of its suite (scripts/ctest-shards.py --lane quick); every
         other job is skipped. Its aim is a verdict within about 20 minutes, beside the other pull requests' runs.
  full   the nightly run's, a dispatch's, a pull request's labelled ci:full, and a merge group's of which any pull
         request is labelled ci:full: every job, every entry, on every architecture, as the workflow ran before
         the lanes.
Adding ci:full to an open pull request starts the full lane at once, through .github/workflows/ci-full.yml,
which calls this workflow; the next push to it runs the full lane here too, since the label is on it.

A merge_group event carries no labels. The group's pull requests are read from its history instead: the merge
queue merges each one as a merge commit onto the one before, so the first-parent chain from base_sha to head_sha
holds one merge per pull request, whose second parent is that pull request's head; the API names the pull request
of each head, with its labels. Whatever of that cannot be read runs the full lane: a failure to look never lets a
ci:full change merge on the quick lane. A transient failure of a request (a 5xx, a 429, a timeout, a dropped
connection) is retried first, a bounded number of times (API_RETRY_DELAYS), so that one blip does not cost a group
of 20 minutes three hours.

The matrices are data: MATRICES holds one list of rows per sharded job and lane, each row the job's matrix
`include` entry. A shard more or less is an edit of a row's `shards`, never of the workflow. The lane rule is data
too: EVENT_LANES says how each event's run takes its lane.

Usage: python3 -I scripts/ci-plan.py >> "$GITHUB_OUTPUT"
       reading GITHUB_EVENT_NAME, GITHUB_REF and GITHUB_EVENT_PATH as GitHub Actions sets them, and
       ISOLINE_CI_LANE, a dispatch's choice (quick or full; empty: full). A merge group's run also reads
       GITHUB_TOKEN, GITHUB_API_URL and GITHUB_REPOSITORY, and runs git in a checkout holding the group's history
       down to its base.
"""

import json
import os
import pathlib
import re
import subprocess
import sys
import time
import urllib.error
import urllib.request

# The label that runs the full lane on a pull request, and on a merge group any of whose pull requests carries it.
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

# How each event's run takes its lane: a lane of LANES, or a rule of LANE_RULES. An event not listed here (a master
# push) runs DEFAULT_LANE.
EVENT_LANES = {
    "schedule": "full",
    "workflow_dispatch": "dispatch",
    "pull_request": "pull request's labels",
    "merge_group": "merge group's labels",
}
DEFAULT_LANE = "quick"

# The lane of a run whose pull requests' labels could not be read: the full one, so that a failure to look never
# lets a ci:full change merge on the quick lane.
UNREADABLE_LABELS_LANE = "full"

# A merge group's head ref: gh-readonly-queue/<base branch>/pr-<number>-<sha>, named after the pull request the
# entry was queued for, the last of the group.
QUEUE_REF = re.compile(r"(?:^|/)gh-readonly-queue/.+/pr-(\d+)-[0-9a-f]+$")


def labelsLane(labelSets):
    """The lane of a run whose pull requests carry @p labelSets, one set of names each; None when they could not be
    read."""
    if labelSets is None:
        return UNREADABLE_LABELS_LANE
    return "full" if any(FULL_LABEL in labels for labels in labelSets) else "quick"


def pullRequestLabels(event):
    """The label sets of a pull_request event's run: its pull request's, one set."""
    return [{label.get("name") for label in event.get("pull_request", {}).get("labels", [])}]


def queuedPullRequest(headRef):
    """The number of the pull request a merge group's @p headRef was queued for, or None when it is not a queue's."""
    match = QUEUE_REF.search(headRef)
    return int(match.group(1)) if match else None


def mergeGroupHeads(firstParentChain):
    """The heads of a merge group's pull requests, in queue order, from its first-parent chain from the base to the
    head: rows of a commit and its parents, newest first, as `git rev-list --first-parent --parents` prints them.
    Each commit of the chain is the merge of one pull request, whose second parent is its head; None when one is
    not such a merge, or the chain is empty, since the group's pull requests are then unknown."""
    if not firstParentChain or any(len(row) != 3 for row in firstParentChain):
        return None
    return [row[2] for row in reversed(firstParentChain)]


def mergeGroupLabels(event, firstParentChain, pullsOfCommit):
    """The labels of a merge_group event's pull requests, {number: set of names} in queue order, or None when they
    cannot be read. @p firstParentChain(base, head) gives the group's first-parent chain (mergeGroupHeads);
    @p pullsOfCommit(sha) the pull requests the API associates with a commit. Every head must be the head of a pull
    request, and the pull request the group was queued for must be among them; any failure, raised or found, reads
    as None."""
    try:
        group = event["merge_group"]
        queued = queuedPullRequest(group["head_ref"])
        heads = mergeGroupHeads(firstParentChain(group["base_sha"], group["head_sha"]))
        if queued is None or heads is None:
            return None
        members = {}
        for head in heads:
            pulls = [pull for pull in pullsOfCommit(head) if pull.get("head", {}).get("sha") == head]
            if not pulls:
                return None
            for pull in pulls:
                members[pull["number"]] = {label["name"] for label in pull.get("labels", [])}
        return members if queued in members else None
    except Exception as error:  # Any failure to read the group fails safe, to the full lane.
        print(f"merge group: its pull requests cannot be read: {error!r}", file=sys.stderr)
        return None


def chosenLane(dispatchLane):
    """A dispatch's lane: its choice, full when it made none."""
    lane = dispatchLane or "full"
    if lane not in LANES:
        raise SystemExit(f"unknown lane {lane!r}: expected one of {', '.join(LANES)}")
    return lane


# The rules of EVENT_LANES, each given the run's event payload, a dispatch's choice and a merge group's label sets:
# a dispatch takes its choice; a pull request the full lane when it carries FULL_LABEL; a merge group the full lane
# when any of its pull requests does, or when their labels could not be read.
LANE_RULES = {
    "dispatch": lambda event, dispatchLane, groupLabels: chosenLane(dispatchLane),
    "pull request's labels": lambda event, dispatchLane, groupLabels: labelsLane(pullRequestLabels(event)),
    "merge group's labels": lambda event, dispatchLane, groupLabels: labelsLane(groupLabels),
}


def plan(eventName, ref, event, dispatchLane, groupLabels=None):
    """The plan of a run: {lane, publish, matrices}. @p groupLabels are a merge group's pull requests' label sets
    (mergeGroupLabels), None when they could not be read. publish is whether the run is the default branch's full run
    that publishes its reports and refreshes the compile caches: the nightly one, or a dispatch of the full lane."""
    rule = EVENT_LANES.get(eventName, DEFAULT_LANE)
    lane = rule if rule in LANES else LANE_RULES[rule](event, dispatchLane, groupLabels)
    publish = lane == "full" and eventName in ("schedule", "workflow_dispatch") and ref == DEFAULT_BRANCH_REF
    matrices = {job: {"include": lanes[lane]} for job, lanes in MATRICES.items()}
    return {"lane": lane, "publish": publish, "matrices": matrices}


def outputs(result):
    """The plan as GITHUB_OUTPUT lines: lane, publish, and one <job>_matrix per sharded job (an underscore: an
    expression reads it as needs.plan.outputs.<job>_matrix)."""
    lines = [f"lane={result['lane']}", f"publish={'true' if result['publish'] else 'false'}"]
    lines += [f"{job}_matrix={json.dumps(matrix, separators=(',', ':'))}" for job, matrix in result["matrices"].items()]
    return "".join(f"{line}\n" for line in lines)


# The API's retry policy, a merge group's lookups' (docs/ci.md): a transient failure (a status of
# TRANSIENT_HTTP_STATUS, a timeout, a failed or dropped connection) is retried after each wait of API_RETRY_DELAYS in
# turn, so three attempts in all; a response's Retry-After, in seconds, replaces the wait, up to RETRY_AFTER_CAP. Any
# other failure (401, 403, 404, a malformed answer) raises at once, as does the last attempt's, and the group then
# fails safe to the full lane. No wait starts past API_RETRY_BUDGET_SECONDS from the first lookup: the plan job's
# five minutes hold the budget, a last attempt's API_TIMEOUT_SECONDS and the checkout.
API_RETRY_DELAYS = (2, 4)
RETRY_AFTER_CAP = 10
TRANSIENT_HTTP_STATUS = frozenset({429, *range(500, 600)})
API_TIMEOUT_SECONDS = 20
API_RETRY_BUDGET_SECONDS = 120


def isTransient(error):
    """Whether @p error, an API request's, may pass when the request is made again."""
    if isinstance(error, urllib.error.HTTPError):
        return error.code in TRANSIENT_HTTP_STATUS
    return isinstance(error, (urllib.error.URLError, TimeoutError, ConnectionError))


def retryWait(error, delay):
    """The seconds to wait before the next attempt after @p error: its response's Retry-After in seconds, up to
    RETRY_AFTER_CAP, else the policy's @p delay."""
    headers = getattr(error, "headers", None)
    try:
        return min(max(float(headers.get("Retry-After")), 0.0), RETRY_AFTER_CAP)
    except (AttributeError, TypeError, ValueError):  # No headers, no Retry-After, or an HTTP date: the policy's wait.
        return delay


def retrying(fetch, sleep=time.sleep, clock=time.monotonic):
    """@p fetch with its transient failures retried by the policy above; @p sleep and @p clock are the waiting and
    the budget's time, injected so that a test waits for neither. The budget starts here, shared by every call."""
    deadline = clock() + API_RETRY_BUDGET_SECONDS

    def fetchWithRetry(*arguments):
        for delay in (*API_RETRY_DELAYS, None):
            try:
                return fetch(*arguments)
            except Exception as error:
                if delay is None or not isTransient(error):
                    raise
                wait = retryWait(error, delay)
                if clock() + wait > deadline:
                    raise
                print(f"merge group: {error!r}, attempting again in {wait:g} s", file=sys.stderr)
                sleep(wait)

    return fetchWithRetry


def gitFirstParentChain(base, head):
    """The first-parent chain from @p base to @p head in the checkout, as mergeGroupHeads reads it."""
    output = subprocess.run(["git", "rev-list", "--first-parent", "--parents", f"{base}..{head}"], check=True,
                            capture_output=True, text=True).stdout
    return [line.split() for line in output.splitlines()]


def githubPullsOfCommit(sha):
    """The pull requests GitHub associates with commit @p sha, read with the run's token."""
    url = f"{os.environ['GITHUB_API_URL']}/repos/{os.environ['GITHUB_REPOSITORY']}/commits/{sha}/pulls?per_page=100"
    request = urllib.request.Request(url, headers={"Accept": "application/vnd.github+json",
                                                   "Authorization": f"Bearer {os.environ['GITHUB_TOKEN']}",
                                                   "X-GitHub-Api-Version": "2022-11-28"})
    with urllib.request.urlopen(request, timeout=API_TIMEOUT_SECONDS) as response:
        return json.load(response)


def main():
    eventPath = os.environ.get("GITHUB_EVENT_PATH", "")
    event = json.loads(pathlib.Path(eventPath).read_text(encoding="utf-8")) if eventPath else {}
    eventName = os.environ.get("GITHUB_EVENT_NAME", "")
    groupLabels = None
    if eventName == "merge_group":
        groupLabels = mergeGroupLabels(event, gitFirstParentChain, retrying(githubPullsOfCommit))
        members = ", ".join(f"#{number}{' (' + FULL_LABEL + ')' if FULL_LABEL in labels else ''}"
                            for number, labels in (groupLabels or {}).items())
        print(f"merge group: {members or 'unread'}", file=sys.stderr)
        groupLabels = None if groupLabels is None else list(groupLabels.values())
    result = plan(eventName, os.environ.get("GITHUB_REF", ""), event, os.environ.get("ISOLINE_CI_LANE", ""),
                  groupLabels)
    print(f"lane {result['lane']}, publish {result['publish']}", file=sys.stderr)
    sys.stdout.write(outputs(result))
    return 0


if __name__ == "__main__":
    sys.exit(main())
