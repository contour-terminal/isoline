#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Decides the Build workflow's lane, the job groups it runs, and the sharded jobs' matrices (docs/ci.md).

Three lanes, each running what the one before it runs:
  quick    a pull request's, a merge group's and a master push's: the five jobs the ruleset requires, each on fewer
           shards, each shard running the quick share of its suite (scripts/ctest-shards.py --lane quick); every
           other job is skipped unless a group of it is enabled. Its aim is a verdict within about 20 minutes,
           beside the other pull requests' runs.
  full     a dispatch's, a pull request's labelled ci:full, and a merge group's of which any pull request is
           labelled ci:full: every job, every entry, on every architecture, and every full-tier group.
  nightly  the scheduled run's, and a dispatch's that chooses it: the full lane and every group, the nightly-tier
           ones too (the emulated FreeBSD arm64 build, five hours and more; the arm64 benchmark bars, hours).
Adding ci:full to an open pull request starts the full lane at once, through .github/workflows/ci-full.yml,
which calls this workflow; the next push to it runs the full lane here too, since the label is on it.

Job groups (GROUPS) are the jobs worth running alone, or not running by default: those of about 45 minutes or
more, or on scarce runners. Each group has a tier (full or nightly), an opt-in label, and optionally path rules.
A lane enables the groups of the tiers it runs whole (LANE_TIERS); labels add single groups to any lane, path
rules add full-tier groups, and a dispatch adds those it names. A nightly-tier group runs only in the nightly lane or
through its own label: neither ci:full nor a path rule ever enables it. The plan's `groups` output lists the
enabled groups, and each group's jobs run only when it is listed. No required check is in a group.

A merge_group event carries no labels. The group's pull requests are read from its history instead: the merge
queue merges each one as a merge commit onto the one before, so the first-parent chain from base_sha to head_sha
holds one merge per pull request, whose second parent is that pull request's head; the API names the pull request
of each head, with its labels. Whatever of that cannot be read runs the full lane: a failure to look never lets a
ci:full change merge on the quick lane. A transient failure of a request (a 5xx, a 429, a timeout, a dropped
connection) is retried first, a bounded number of times (API_RETRY_DELAYS), so that one blip does not cost a group
of 20 minutes three hours. A merge group's groups are its lane's and the full-tier ones of its members' labels:
a nightly-tier label is dropped there (LABEL_TIERS), since its member ran that group on its own pull request, and
the queue, waiting for the required checks alone, would merge the group with the hours-long job still running.

The matrices are data: MATRICES holds one list of rows per sharded job and lane, each row the job's matrix
`include` entry. A shard more or less is an edit of a row's `shards`, never of the workflow. Each row names its
`build`, the configuration it tests: one build job per configuration compiles it once and uploads the tree, and the
shard jobs download it and only test (BUILD_JOBS, docs/ci.md "Build once, test in shards"); the build jobs' matrix
is derived from the shards' (buildRows). The lane rule is data too: EVENT_LANES says how each event's run takes
its lane.

Usage: python3 -I scripts/ci-plan.py >> "$GITHUB_OUTPUT"
       reading GITHUB_EVENT_NAME, GITHUB_REF and GITHUB_EVENT_PATH as GitHub Actions sets them, ISOLINE_CI_LANE,
       a dispatch's choice (quick, full or nightly; empty: full), and ISOLINE_CI_GROUPS, the groups a dispatch
       adds (names separated by commas or spaces). A pull request's and a merge group's run read their changed
       files with git, for the path rules. A merge group's run also reads GITHUB_TOKEN, GITHUB_API_URL and
       GITHUB_REPOSITORY, and runs git in a checkout holding the group's history down to its base.
       python3 -I scripts/ci-plan.py --print-groups-table
       prints docs/ci.md's lane and group tables, which ci-plan_test.py checks the document against.
       python3 -I scripts/ci-plan.py --run-doc-checks
       runs the documentation checks (DOC_CHECKS), as a docs-only run does instead of the build.
"""

import fnmatch
import json
import os
import pathlib
import re
import subprocess
import sys
import time
import urllib.error
import urllib.request
from typing import NamedTuple

# The label that runs the full lane on a pull request, and on a merge group any of whose pull requests carries it.
FULL_LABEL = "ci:full"

# The branch whose full runs publish (badges, reports), and whose runs alone refresh the compile caches.
DEFAULT_BRANCH_REF = "refs/heads/master"


def shardRows(count, **fields):
    """@p count matrix rows of @p fields, numbered shard 1 to @p count of @p count."""
    return [dict(fields, shard=shard, shards=count) for shard in range(1, count + 1)]


# The fields of a shard row that are the shard's own; every other field is its configuration's, which the build job
# that compiles that configuration takes too.
SHARD_FIELDS = ("shard", "shards")


def buildRows(rows):
    """The build jobs' matrix rows of the shard rows @p rows: one per configuration (`build`), in the order the rows
    first name it, each the row without SHARD_FIELDS. Two rows of one build that disagree on any other field are a
    mistake in MATRICES: one build cannot serve both."""
    builds = {}
    for row in rows:
        build = {key: value for key, value in row.items() if key not in SHARD_FIELDS}
        if builds.setdefault(row["build"], build) != build:
            raise ValueError(f"the rows of build {row['build']!r} disagree: {builds[row['build']]} and {build}")
    return list(builds.values())


class BuildJobs(NamedTuple):
    """A sharded configuration's jobs in build.yml, wired as docs/ci.md's "Build once, test in shards" says."""

    build: str  # Compiles each configuration once and uploads its tree (its matrix: <job>_build_matrix).
    shards: str  # Downloads its row's tree and runs its ctest shard (<job>_matrix); a failed build fails it.
    verdict: str  # The one check the ruleset requires: the build, every shard and any further job needed passed.


# The jobs of each sharded configuration of MATRICES, by its key: scripts/ci-plan_test.py checks build.yml's wiring
# of each against this table.
BUILD_JOBS = {
    "asan": BuildJobs("linux-clang-asan-build", "linux-clang-asan", "linux-clang-asan-result"),
    "gcc": BuildJobs("linux-gcc-build", "linux-gcc", "linux-gcc-result"),
    "msvc": BuildJobs("windows-msvc-build", "windows-msvc", "windows-msvc-result"),
    "macos": BuildJobs("macos-clang-build", "macos-clang", "macos-clang-result"),
}


ASAN_X64 = {"arch": "x64", "runner": "ubuntu-24.04", "suffix": "", "times": "asan", "hardening": "",
            "features": "", "pace": "clang-asan-x64", "build": "asan-x64"}
# Cobalt 100 (Neoverse N2): the runner VM's kernel reports PAC (paca) but not BTI, so the Arm64Hardening cases
# must prove PAC on silicon here; BTI's proof is qemu max's (arm64-cross.sh).
ASAN_ARM64 = {"arch": "arm64", "runner": "ubuntu-24.04-arm", "suffix": " arm64", "times": "asan-arm64",
              "hardening": "pac", "features": "paca", "pace": "clang-asan-arm64", "build": "asan-arm64"}
MSVC_X64 = {"arch": "x64", "runner": "windows-latest", "suffix": "", "tests": "", "pace": "msvc-debug-x64",
            "build": "msvc-x64"}
# Pace ships no Windows ARM64 build: the ARM64 rows compile without a cache (`pace` empty).
MSVC_ARM64 = {"arch": "arm64", "runner": "windows-11-arm", "suffix": " ARM64", "tests": "-L unit", "pace": "",
              "build": "msvc-arm64"}

# One entry per sharded job: its rows in each lane. Shard counts are sized from the measured tables
# (scripts/<build>-test-times.txt): the full lane's as the jobs' comments derive them; the quick lane's so that a
# shard's tests take at most about 20 minutes on the runners, now that a shard compiles nothing. The quick share
# took 49 minutes of tests under ASan on x86-64, 41 under GCC debug, 54 under MSVC on x64 and 52 under Apple Clang
# (master's quick run 48527915217, 2026-12-10, every shard's Test step summed): three shards each.
MATRICES = {
    "asan": {
        "full": shardRows(10, lane="full", **ASAN_X64) + shardRows(17, lane="full", **ASAN_ARM64),
        "quick": shardRows(3, lane="quick", **ASAN_X64),
    },
    # Release too in the full lane: its optimizer raises warnings, -Wmaybe-uninitialized among them, Debug
    # does not.
    "gcc": {
        "full": shardRows(3, lane="full", preset="gcc-debug", pace="gcc-debug", build="gcc-debug")
        + shardRows(1, lane="full", preset="gcc-release", pace="gcc-release", build="gcc-release"),
        "quick": shardRows(3, lane="quick", preset="gcc-debug", pace="gcc-debug", build="gcc-debug"),
    },
    "msvc": {
        "full": shardRows(4, lane="full", **MSVC_X64) + shardRows(6, lane="full", **MSVC_ARM64),
        "quick": shardRows(3, lane="quick", **MSVC_X64),
    },
    "macos": {
        "full": shardRows(4, lane="full", pace="macos-clang", build="macos-clang"),
        "quick": shardRows(3, lane="quick", pace="macos-clang", build="macos-clang"),
    },
}

LANES = ("quick", "full", "nightly")

# The lane of MATRICES, and of the jobs gated on the plan's `lane` output, that each lane runs: the nightly lane runs
# the full lane's jobs and matrices, and adds the nightly-tier groups.
JOBS_LANE = {"quick": "quick", "full": "full", "nightly": "full"}

# The tiers whose groups a lane enables whole, before labels, path rules and a dispatch's choice add single ones.
TIERS = ("full", "nightly")
LANE_TIERS = {"quick": (), "full": ("full",), "nightly": ("full", "nightly")}

# What docs/ci.md's lane table says of each lane: when it runs, and what it runs besides its groups.
LANE_DOCS = {
    "quick": ("every pull request push, every merge group, every master push",
              "the five checks the ruleset requires, on fewer shards, each running the quick share of its suite; "
              "clang-format, the vendor and guest checks"),
    "full": ("a dispatch, a pull request labelled `ci:full`, a merge group with any pull request so labelled",
             "every job, every test, every architecture"),
    "nightly": ("the schedule (Build 01:23 UTC, Benchmark arm64 03:07 UTC), a dispatch choosing it", "the full lane"),
}


class Group(NamedTuple):
    """A row of GROUPS: jobs enabled together, by their tier's lanes, their label, or a changed file."""

    name: str  # The name the plan's `groups` output lists, and each of its jobs' `if` tests for.
    tier: str  # One of TIERS: the lowest lane that enables the group whole.
    label: str  # The pull request label that enables the group in any lane.
    jobs: tuple  # The ids of the group's jobs in `workflow`.
    title: str  # What the jobs run, for docs/ci.md.
    measured: str  # The jobs' measured durations, a job's each, for docs/ci.md.
    paths: tuple = ()  # Path rules (fnmatch patterns, `*` matching `/` too): a changed file matching one enables it.
    workflow: str = "build.yml"  # The workflow under .github/workflows that holds the jobs.


# The job groups. A group is for jobs of about 45 minutes or more, or on scarce runners (macOS Intel, Windows arm64),
# measured on the full runs of 2026-12-06 to 2026-12-10 (Build 47795286968, 48054470453, 48306975743, 48475962780;
# Benchmark arm64 48418437972 to 48475962832). A required check's jobs are never in one: they run in every lane.
# Path rules only for full-tier groups: a nightly-tier group, a job of hours, runs on a pull request through its own
# label alone.
GROUPS = (
    Group("freebsd-x86", "full", "ci:freebsd", ("freebsd-x86",),
          "FreeBSD x86_64 Clang, in a VM", "10–22 min",
          paths=("*FreeBSD*", "*FreeBsd*", ".github/actions/freebsd/*")),
    Group("freebsd-arm64", "nightly", "ci:freebsd-arm64", ("freebsd-arm64",),
          "FreeBSD aarch64 Clang, in an emulated VM", "222–300 min (its cap)"),
    # Hours, so nightly-tier (the owner's rule: a job of hours runs on a pull request only when chosen): ci:bench
    # alone runs it on one. Per pull request, performance is guarded by the instruction counts each train member
    # measures (CONTRIBUTING.md, "Merge flow"); a CI gate on them is #149.
    Group("bench-arm64", "nightly", "ci:bench", ("bars",),
          "Floor and Wasmtime bars (arm64), nightly at 03:07 UTC", "71–211 min", workflow="benchmark-arm64.yml"),
    Group("coverage", "full", "ci:coverage", ("linux-clang-coverage-shard", "linux-clang-coverage"),
          "Linux Clang coverage, x86-64 and arm64, four shards each, and the ratchet", "56–86 min",
          paths=("coverage-baseline*.txt", "scripts/coverage-check.py", "scripts/coverage-test-times.txt")),
    Group("fuzz-smoke", "full", "ci:fuzz", ("linux-clang-fuzz-smoke",),
          "fuzz smoke, x86-64 and arm64", "41–60 min",
          paths=("tests/fuzz/*", ".github/workflows/fuzz.yml")),
    Group("tsan", "full", "ci:tsan", ("linux-clang-tsan",),
          "Linux Clang TSan, eight shards", "70–96 min"),
    Group("modules", "full", "ci:modules", ("linux-clang-modules", "linux-gcc-modules", "windows-msvc-modules"),
          "C++ modules: Clang (four rows), GCC (two shards), MSVC", "39–95 min"),
    Group("cxx26", "full", "ci:cxx26", ("linux-gcc-cxx26",),
          "GCC 16 C++26 reflection and contracts, six shards", "56–92 min"),
    Group("qemu", "full", "ci:qemu", ("linux-arm64-qemu-smoke", "linux-gcc-s390x-qemu"),
          "arm64 cross under qemu (cortex-a53), s390x big-endian under qemu", "46–82 min"),
    Group("hardening", "full", "ci:hardening",
          ("linux-shadow-stack", "linux-clang-libcxx-hardened", "windows-cfg-cet"),
          "CET shadow stacks, hardened libc++, Windows /guard:cf /CETCOMPAT", "11–80 min"),
    Group("linux-arm64", "full", "ci:linux-arm64", ("linux-arm64-clang", "linux-clang-release-perf-arm64"),
          "Linux arm64 Clang, release interrupt latency (arm64)", "34–59 min"),
    Group("macos", "full", "ci:macos", ("macos-hardened-jit", "macos-x86_64-compile"),
          "macOS hardened runtime (arm64, and x86-64 on macos-15-intel), macOS x86-64 compile", "5–89 min"),
    Group("windows-arm64", "full", "ci:windows-arm64", ("windows-arm64-compile",),
          "Windows arm64 MSVC compile and unwind, on windows-11-arm", "7–14 min"),
)
GROUP_NAMES = tuple(group.name for group in GROUPS)

# The checks the ruleset requires (CONTRIBUTING.md): their jobs are in no group, and run in every lane.
REQUIRED_CHECKS = ("clang-format", "Linux GCC (gcc-debug)", "Linux Clang (ASan + UBSan, clang-tidy)", "Windows MSVC",
                   "macOS Apple Clang")

# The tiers whose groups a label may enable, by event; any other event's labels enable groups of every tier. A merge
# group's members ran their nightly-tier groups on their own pull requests, and the queue waits for the required
# checks alone: a nightly-tier job there would hold a runner for hours on a ref already merged and deleted, again
# for every group the queue re-forms. So a merge group drops its members' nightly-tier labels, saying so in the log.
LABEL_TIERS = {"merge_group": ("full",)}

# A label of this prefix that is neither FULL_LABEL nor a group's is a typo or a group since removed: warned of, and
# ignored.
CI_LABEL_PREFIX = "ci:"

# The condition that skips a draft pull request's runs (docs/ci.md): the plan job's `if`, and that of every job of
# Build, CI full and Benchmark arm64 that needs no plan. A draft's required checks then report as skipped, and run
# when it is marked ready for review (the pull_request type ready_for_review).
DRAFT_SKIP = "github.event.pull_request.draft != true"

# How each event's run takes its lane: a lane of LANES, or a rule of LANE_RULES. An event not listed here (a master
# push) runs DEFAULT_LANE.
EVENT_LANES = {
    "schedule": "nightly",
    "workflow_dispatch": "dispatch",
    "pull_request": "pull request's labels",
    "merge_group": "merge group's labels",
}
DEFAULT_LANE = "quick"

# The runs that refresh the compile cache's stores (docs/ci.md, "The compile cache"), the default branch's alone: by
# event, the minutes a store's newest entry must have aged before the run saves another. The nightly run and a
# dispatch always save; a master push at most every two hours, so that after a merge that touches a widely included
# header the pull requests are warm again within the hour rather than after the next night (#154), without a store
# saved for every push of a train.
STORE_SAVES = {"schedule": 0, "workflow_dispatch": 0, "push": 120}

# A change to documentation alone (docs/ci.md, "A change to documentation alone"): a pull request or a merge group
# whose every changed file matches DOC_PATHS, and none DOCS_READ_BY_TESTS, runs no build or test job, only the
# documentation checks (DOC_CHECKS) beside the jobs that need no plan. The required checks' verdicts are skipped then,
# which the ruleset counts as passed, as it does a draft's. Patterns as GROUPS' path rules (`*` matching `/` too).
DOC_PATHS = ("*.md", "docs/*", "LICENSE*", "NOTICE", "*.png", "*.svg", "*.jpg", "*.jpeg", "*.gif", "*.webp")
DOCS_ONLY_EVENTS = ("pull_request", "merge_group")

# The documents a test, a script a test runs, or the configure reads: a change to one is checked by the build alone,
# so it is never docs-only. Conservative: scripts/ci-plan_test.py finds every document the sources name outside a
# comment or a docstring (documentsNamedBySources) and fails until it is listed here or in DOCS_NAMED_NOT_READ.
DOCS_READ_BY_TESTS = (
    "CONTRIBUTING.md", "README.md", "docs/c-api.md", "docs/cache.md", "docs/cli.md", "docs/compiler.md",
    "docs/conformance.md", "docs/cross-compiling.md", "docs/design/component-model.md", "docs/embedding.md",
    "docs/fuzzing.md", "docs/interpreter.md", "docs/language-features.md", "docs/modules.md", "docs/performance.md",
    "docs/platform.md", "docs/project-board.md",
)
# Documents the sources name without reading them, each with where and why.
DOCS_NAMED_NOT_READ = {
    "docs/ci.md": "scripts/tidy-selection_test.py names it as a changed file; DOC_CHECKS' ci-plan_test.py reads it",
}

# The documentation checks a docs-only run runs instead of the build (`--run-doc-checks`): each a script of the
# ctest suite's lint label that reads only the source tree, as it is run there. A document the build's tests read
# needs no row: a change to it is not docs-only.
DOC_CHECKS = (
    ("scripts/ci-plan_test.py",),  # docs/ci.md's tables are the script's
    ("scripts/badges.py", "readme"),  # README's badges
    ("scripts/check-conformance.py",),  # docs/conformance.md lists the suites' exclusions
    ("scripts/derive-spec-tests.py", "--check"),  # docs/conformance.md pins the compiled engine's totals
    ("scripts/c-api-error-docs.py", "check", "--source", "."),  # docs/c-api.md's Errors section
)

# Where documentsNamedBySources looks, and in which files: every directory a test, its scripts or the configure
# come from. ci-plan.py and its selftest name documents as data, not as inputs.
DOC_SCAN_ROOTS = ("src", "tests", "benchmarks", "examples", "cmake", "CMakeLists.txt", "scripts")
DOC_SCAN_SUFFIXES = (".cpp", ".hpp", ".h", ".c", ".cmake", ".py", ".in", ".txt", ".sh")
DOC_SCAN_SKIP = ("scripts/ci-plan.py", "scripts/ci-plan_test.py")
DOC_SCAN_IGNORED = ("vendor/", "out/", ".git/")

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


def requestedGroups(text):
    """The groups a dispatch names in @p text, separated by commas or spaces; an unknown name stops the run."""
    names = [name for name in re.split(r"[\s,]+", text or "") if name]
    unknown = [name for name in names if name not in GROUP_NAMES]
    if unknown:
        raise SystemExit(f"unknown group {', '.join(unknown)}: expected some of {', '.join(GROUP_NAMES)}")
    return set(names)


def matchesPaths(group, changedFiles):
    """Whether one of @p changedFiles matches a path rule of @p group."""
    return any(fnmatch.fnmatchcase(path, pattern) for path in changedFiles for pattern in group.paths)


def enabledGroups(lane, labelSets, changedFiles, requested=(), labelTiers=TIERS):
    """The names of the groups a run of @p lane enables, in GROUPS' order: the tiers its lane runs whole, those of
    @p labelTiers whose label one of @p labelSets carries, the full-tier ones a file of @p changedFiles matches the
    path rules of (every full-tier one with path rules when @p changedFiles is None: they could not be read), and the
    @p requested ones."""
    labels = set().union(*labelSets) if labelSets else set()

    def labelled(group):
        return group.label in labels and group.tier in labelTiers

    def enabled(group):
        if group.tier in LANE_TIERS[lane] or labelled(group) or group.name in requested:
            return True
        if group.tier != "full" or not group.paths:
            return False
        return changedFiles is None or matchesPaths(group, changedFiles)

    return [group.name for group in GROUPS if enabled(group)]


def unknownLabels(labelSets):
    """The labels of @p labelSets that look like CI's (CI_LABEL_PREFIX) but name nothing: sorted."""
    known = {FULL_LABEL, *(group.label for group in GROUPS)}
    return sorted({label for labels in labelSets or () for label in labels
                   if label.startswith(CI_LABEL_PREFIX) and label not in known})


def isDocumentation(path):
    """Whether the changed file @p path is documentation that no test reads."""
    return (any(fnmatch.fnmatchcase(path, pattern) for pattern in DOC_PATHS)
            and path not in DOCS_READ_BY_TESTS)


def documentsNamedBySources(root):
    """The repository's documents (*.md outside DOC_SCAN_IGNORED) that a file of DOC_SCAN_ROOTS under @p root names
    outside a comment line or a Python docstring: a path, or a bare file name (the root's file of that name, else
    every document of it)."""
    root = pathlib.Path(root)
    documents = {path.relative_to(root).as_posix() for path in root.rglob("*.md")}
    documents = {path for path in documents if not path.startswith(DOC_SCAN_IGNORED)}
    name, comment = re.compile(r"[\w./-]*\.md\b"), re.compile(r"^\s*(#|//|/\*|\*)")
    docstring = re.compile('""".*?"""', re.S)

    def resolve(text):
        text = text.lstrip("./")
        if "/" in text:
            return {path for path in documents if path == text or path.endswith(f"/{text}")}
        return {text} if text in documents else {path for path in documents if path.rsplit("/", 1)[-1] == text}

    named = set()
    for top in DOC_SCAN_ROOTS:
        base = root / top
        files = [base] if base.is_file() else [path for path in base.rglob("*") if path.is_file() and (
            path.suffix in DOC_SCAN_SUFFIXES or path.name == "CMakeLists.txt")]
        for path in files:
            if path.relative_to(root).as_posix() in DOC_SCAN_SKIP:
                continue
            text = path.read_text(encoding="utf-8", errors="ignore")
            if path.suffix == ".py":
                text = docstring.sub("", text)
            named.update(document for line in text.splitlines() if not comment.match(line)
                         for found in name.findall(line) for document in resolve(found))
    return named


def runDocChecks(root, run=subprocess.run):
    """Runs DOC_CHECKS in @p root, each with this interpreter in isolated mode; the number that failed."""
    failed = 0
    for check in DOC_CHECKS:
        print(f"::group::{' '.join(check)}", flush=True)
        code = run([sys.executable, "-I", *check], cwd=root).returncode
        print("::endgroup::", flush=True)
        if code != 0:
            print(f"::error title=Documentation check::{' '.join(check)} failed ({code})", flush=True)
            failed += 1
    return failed


def plan(eventName, ref, event, dispatchLane, groupLabels=None, changedFiles=(), dispatchGroups=""):
    """The plan of a run: {lane, jobsLane, groups, publish, storeSave, docsOnly, matrices, warnings, notes}.
    @p groupLabels
    are a merge group's pull requests' label sets (mergeGroupLabels), None when they could not be read;
    @p changedFiles the files a pull request or merge group changes, for the path rules (None when they could not be
    read); @p dispatchGroups the groups a dispatch adds (requestedGroups). publish is whether the run is the default
    branch's full run that publishes its reports: the nightly one, or a dispatch of the full or nightly lane.
    storeSave is the minutes of STORE_SAVES when the run refreshes the compile cache's stores, None when it does
    not. docsOnly is whether the run changes documentation alone (DOC_PATHS), and runs no build or test job."""
    rule = EVENT_LANES.get(eventName, DEFAULT_LANE)
    lane = rule if rule in LANES else LANE_RULES[rule](event, dispatchLane, groupLabels)
    labelSets = pullRequestLabels(event) if eventName == "pull_request" else groupLabels or []
    jobsLane = JOBS_LANE[lane]
    publish = jobsLane == "full" and eventName in ("schedule", "workflow_dispatch") and ref == DEFAULT_BRANCH_REF
    matrices = {job: {"include": lanes[jobsLane]} for job, lanes in MATRICES.items()}
    labelTiers = LABEL_TIERS.get(eventName, TIERS)
    groups = enabledGroups(lane, labelSets, changedFiles, requestedGroups(dispatchGroups), labelTiers)
    notes = [f"label {group.label} is left to its pull request: a {eventName} runs no {group.tier}-tier group"
             for group in GROUPS if group.tier not in labelTiers and any(group.label in labels for labels in labelSets)]
    warnings = [f"label {label} names no CI group (docs/ci.md), ignored" for label in unknownLabels(labelSets)]
    if changedFiles is None:
        warnings.append("the changed files could not be read: every group with path rules runs")
    storeSave = STORE_SAVES.get(eventName) if ref == DEFAULT_BRANCH_REF else None
    # A label or a group asks for the build: only a quick run with no group is docs-only.
    docsOnly = (eventName in DOCS_ONLY_EVENTS and jobsLane == "quick" and not groups and bool(changedFiles)
                and all(isDocumentation(path) for path in changedFiles))
    return {"lane": lane, "jobsLane": jobsLane, "groups": groups, "publish": publish, "storeSave": storeSave,
            "docsOnly": docsOnly, "matrices": matrices, "warnings": warnings, "notes": notes}


def outputs(result):
    """The plan as GITHUB_OUTPUT lines: lane (the jobs' lane, quick or full: the nightly lane runs the full lane's
    jobs), groups (a JSON array of the enabled groups' names), publish, store_save (the minutes of STORE_SAVES, empty
    when the run saves no store), docs_only, and per sharded job its shards' <job>_matrix
    and its builds' <job>_build_matrix (an underscore: an expression reads it as needs.plan.outputs.<job>_matrix)."""
    def compact(value):
        return json.dumps(value, separators=(",", ":"))

    storeSave = "" if result["storeSave"] is None else str(result["storeSave"])
    lines = [f"lane={result['jobsLane']}", f"groups={compact(result['groups'])}",
             f"publish={'true' if result['publish'] else 'false'}", f"store_save={storeSave}",
             f"docs_only={'true' if result['docsOnly'] else 'false'}"]
    for job, matrix in result["matrices"].items():
        builds = {"include": buildRows(matrix["include"])}
        lines += [f"{job}_matrix={compact(matrix)}", f"{job}_build_matrix={compact(builds)}"]
    return "".join(f"{line}\n" for line in lines)


def groupsTable():
    """docs/ci.md's lane and group tables, in Markdown, from LANE_DOCS and GROUPS: what --print-groups-table
    prints, between the document's markers."""
    def code(text):
        return f"`{text}`"

    lines = ["| Lane | Runs on | What it runs | Groups |", "| --- | --- | --- | --- |"]
    for lane in LANES:
        runsOn, runs = LANE_DOCS[lane]
        groups = ", ".join(code(name) for name in enabledGroups(lane, [], ())) or "none, unless labelled or matched"
        lines.append(f"| **{lane}** | {runsOn} | {runs} | {groups} |")
    lines += ["", "| Group | Jobs | Measured | Tier | Label | Path rules |", "| --- | --- | --- | --- | --- | --- |"]
    for group in GROUPS:
        workflow = "" if group.workflow == "build.yml" else f" ({code(group.workflow)})"
        paths = ", ".join(code(pattern) for pattern in group.paths) or "none"
        lines.append(f"| {code(group.name)} | {group.title}{workflow} | {group.measured} | {group.tier} "
                     f"| {code(group.label)} | {paths} |")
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


def gitChangedFiles(base, head):
    """The files changed from @p base to @p head in the checkout. Without rename detection: it would fetch the blobs
    a partial clone leaves out, and a rename lists both of its paths anyway."""
    output = subprocess.run(["git", "diff", "--no-renames", "--name-only", base, head], check=True,
                            capture_output=True, text=True).stdout
    return output.splitlines()


def changedFiles(eventName, event, diff):
    """The files a pull request (its merge commit against its base, the first parent) or a merge group (its head
    against its base) changes, by @p diff(base, head); () for any other event, which has no path rules; None when
    they cannot be read."""
    try:
        if eventName == "pull_request":
            return diff("HEAD^1", "HEAD")
        if eventName == "merge_group":
            return diff(event["merge_group"]["base_sha"], event["merge_group"]["head_sha"])
        return ()
    except Exception as error:  # Unread, every group with path rules runs (plan's warning).
        print(f"changed files: {error!r}", file=sys.stderr)
        return None


def main(arguments):
    if arguments == ["--print-groups-table"]:
        sys.stdout.write(groupsTable())
        return 0
    if arguments == ["--run-doc-checks"]:
        return 1 if runDocChecks(pathlib.Path(__file__).resolve().parent.parent) else 0
    if arguments:
        raise SystemExit("usage: ci-plan.py [--print-groups-table | --run-doc-checks]")
    eventPath = os.environ.get("GITHUB_EVENT_PATH", "")
    event = json.loads(pathlib.Path(eventPath).read_text(encoding="utf-8")) if eventPath else {}
    eventName = os.environ.get("GITHUB_EVENT_NAME", "")
    groupLabels = None
    if eventName == "merge_group":
        groupLabels = mergeGroupLabels(event, gitFirstParentChain, retrying(githubPullsOfCommit))
        members = ", ".join(f"#{number}{' (' + ', '.join(sorted(labels)) + ')' if labels else ''}"
                            for number, labels in (groupLabels or {}).items())
        print(f"merge group: {members or 'unread'}", file=sys.stderr)
        groupLabels = None if groupLabels is None else list(groupLabels.values())
    result = plan(eventName, os.environ.get("GITHUB_REF", ""), event, os.environ.get("ISOLINE_CI_LANE", ""),
                  groupLabels, changedFiles(eventName, event, gitChangedFiles), os.environ.get("ISOLINE_CI_GROUPS", ""))
    # Workflow commands on stderr: stdout is GITHUB_OUTPUT's.
    for warning in result["warnings"]:
        print(f"::warning title=ci-plan::{warning}", file=sys.stderr)
    for note in result["notes"]:
        print(f"note: {note}", file=sys.stderr)
    print(f"lane {result['lane']}, groups {', '.join(result['groups']) or 'none'}, publish {result['publish']}",
          file=sys.stderr)
    sys.stdout.write(outputs(result))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
