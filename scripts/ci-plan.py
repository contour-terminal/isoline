#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Decides the Build workflow's lane, the job groups it runs, and the sharded jobs' matrices (docs/ci.md).

Three lanes, each running what the one before it runs:
  quick    a pull request's, a merge group's and a master push's: the required jobs (REQUIRED_CHECKS), each on fewer
           shards, each shard running the quick share of its suite (scripts/ctest-shards.py --lane quick); every
           other job is skipped unless a group of it is enabled. Its aim is a verdict within about 20 minutes,
           beside the other pull requests' runs.
  full     a dispatch's, a pull request's labelled ci:full, and a merge group's of which any pull request is
           labelled ci:full: every job, every entry, on every architecture, and every full-tier group.
  nightly  the scheduled run's, and a dispatch's that chooses it: the full lane and every group but the deferred
           ones, the nightly-tier ones too (the arm64 benchmark bars, hours).
Adding ci:full to an open pull request starts the full lane at once, through .github/workflows/ci-full.yml,
which calls this workflow; the next push to it runs the full lane here too, since the label is on it.

Job groups (GROUPS) are the jobs worth running alone, or not running by default: those of about 45 minutes or
more, or on scarce runners. Each group has a tier (full, nightly or deferred), an opt-in label, and optionally path
rules. A lane enables the groups of the tiers it runs whole (LANE_TIERS); labels add single groups to any lane, path
rules add full-tier groups, and a dispatch adds those it names. A nightly-tier group runs only in the nightly lane or
through its own label: neither ci:full nor a path rule ever enables it. A deferred-tier group, a deferred
platform's (DEFERRED_TIER), runs in no lane: only through its label on a pull request, or a dispatch naming it. The
plan's `groups` output lists the enabled groups, and each group's jobs run only when it is listed. No required
check is in a group. A sharded configuration may be (BuildJobs.group): Windows MSVC is, since the owner's decision
of 2026-12-10 took it off the required checks; a change that touches Windows runs it through the `windows` group's
path rules.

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
import importlib.util
import json
import os
import pathlib
import re
import subprocess
import sys
import time
import urllib.error
import urllib.request
from typing import NamedTuple, Optional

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
    verdict: str  # The configuration's one check: the build, every shard and any further job needed passed.
    # The group (GROUPS) that runs the three jobs, or "" for a configuration whose verdict the ruleset requires
    # (REQUIRED_CHECKS), which runs in every lane.
    group: str = ""

    @property
    def jobs(self):
        """The configuration's three jobs: build, shards and verdict."""
        return (self.build, self.shards, self.verdict)


# The jobs of each sharded configuration of MATRICES, by its key: scripts/ci-plan_test.py checks build.yml's wiring
# of each against this table.
BUILD_JOBS = {
    "asan": BuildJobs("linux-clang-asan-build", "linux-clang-asan", "linux-clang-asan-result"),
    "gcc": BuildJobs("linux-gcc-build", "linux-gcc", "linux-gcc-result", group="gcc"),
    "msvc": BuildJobs("windows-msvc-build", "windows-msvc", "windows-msvc-result", group="windows"),
    "macos": BuildJobs("macos-clang-build", "macos-clang", "macos-clang-result"),
    # The coverage report is the verdict: it merges the shards' profiles, and
    # checks the build and the shards last, so that a failed test does not hide the report.
    "coverage": BuildJobs("linux-clang-coverage-build", "linux-clang-coverage-shard", "linux-clang-coverage",
                          group="coverage"),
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
MACOS_CLANG = {"runner": "macos-15", "pace": "macos-clang", "build": "macos-clang"}
# The coverage builds have no compile cache (no `pace`): Pace 0.8.0 caches no coverage build.
COVERAGE_X64 = {"arch": "x64", "runner": "ubuntu-24.04", "suffix": "", "build": "coverage-x64"}
COVERAGE_ARM64 = {"arch": "arm64", "runner": "ubuntu-24.04-arm", "suffix": " arm64", "build": "coverage-arm64"}
GCC_DEBUG = {"runner": "ubuntu-24.04", "preset": "gcc-debug", "pace": "gcc-debug", "build": "gcc-debug"}
GCC_RELEASE = {"runner": "ubuntu-24.04", "preset": "gcc-release", "pace": "gcc-release", "build": "gcc-release"}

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
        "full": shardRows(3, lane="full", **GCC_DEBUG) + shardRows(1, lane="full", **GCC_RELEASE),
        "quick": shardRows(3, lane="quick", **GCC_DEBUG),
    },
    "msvc": {
        "full": shardRows(4, lane="full", **MSVC_X64) + shardRows(6, lane="full", **MSVC_ARM64),
        "quick": shardRows(3, lane="quick", **MSVC_X64),
    },
    "macos": {
        "full": shardRows(4, lane="full", **MACOS_CLANG),
        "quick": shardRows(3, lane="quick", **MACOS_CLANG),
    },
    # The coverage group's: six shards per architecture, in either lane. Its ratchet holds the whole suite, so a
    # quick run that enables the group (ci:coverage) runs the same shards, every entry (the shard job passes
    # --lane full whatever its row's lane). At four shards arm64's ran 1 h 40 to over 2 h against the jobs' 2-hour cap
    # (master's nightly of 2026-12-23 and #469's runs timed out in shards 2 and 4), and x86-64's 56 minutes to 1 h 41
    # (master's run of 2026-12-24 at c5d2cba43), past 2 h in shard 4 once the C API's components came (#469, run
    # 51598143248); six bring arm64's to about 75 minutes and x86-64's under 70.
    "coverage": {
        "full": shardRows(6, lane="full", **COVERAGE_X64) + shardRows(6, lane="full", **COVERAGE_ARM64),
        "quick": shardRows(6, lane="quick", **COVERAGE_X64) + shardRows(6, lane="quick", **COVERAGE_ARM64),
    },
}

class Platform(NamedTuple):
    """A kind of runner of ours: a row of PLATFORMS."""

    labels: list  # The labels every runner of the kind carries, and no hosted runner does.
    switch: str  # The repository variable that turns the kind on (SELF_HOSTED_ON) or off: its kill switch.
    cpuFeatureCap: Optional[str]  # The CPU feature cap its rows test under (ISOLINE_CPU_FEATURE_CAP); None: uncapped.


# Our own runners (docs/ci.md, "Self-hosted runners"), by kind. A job runs on them only in a trusted run (TRUST_RULES)
# while its kind's switch is on; any other run, a fork's pull request above all, keeps the hosted runners. Each kind
# has a switch of its own, so that a Mac that is off sends the macOS rows back to hosted runners and nothing else
# (the watchdog, scripts/runner-watchdog.py, turns each off by itself). Never named in a workflow: a job takes its
# runner from the plan, so that the trust rule and the switches decide for every job.
# The Linux machines run two images (.github/runner/image): Fedora's, whose compilers are the hosts' own, for the clang
# lanes, and the GCC 14 check's, for the minimum GCC's lane. Each image's compilers are the ones
# the developers' local builds use, so CI and local builds share the Pace fleet's cache.
# Each image's runners carry a label of their own in place of `isoline`, so that neither ever takes a job meant for the
# other, nor one a workflow names `isoline` for.
#
# cpuFeatureCap is the CPU feature cap a kind's rows test under (issue #178): ISOLINE_CPU_FEATURE_CAP, a row of the
# engine's CpuFeatureCapTable (src/isoline/execution/CpuFeatureCap.hpp), which a test build's CPU probe, and so every
# tier selection, reads. Our Linux desktop is a Zen 5 with AVX-512, the hosted x64 runners have AVX2: capped, its rows
# test the AVX2 tiers a hosted run would, before the merge. The Mac is arm64, where the cap's x86 tiers mean nothing,
# so it has none; hosted rows stay uncapped, and the AVX-512 tiers keep their own job (linux-avx512-sde).
PLATFORMS = {
    "linux": Platform(["self-hosted", "linux", "x64", "isoline-fedora"], "ISOLINE_SELF_HOSTED", "avx2"),
    "linux-gcc14": Platform(["self-hosted", "linux", "x64", "isoline-gcc14"], "ISOLINE_SELF_HOSTED_GCC14", "avx2"),
    "macos": Platform(["self-hosted", "macos", "arm64", "isoline"], "ISOLINE_SELF_HOSTED_MACOS", None),
}
SELF_HOSTED_RUNNER = PLATFORMS["linux"].labels


def ours(configuration, parallel, platform="linux"):
    """@p configuration, a hosted x86-64 row's fields, on our runners: the same build and selection, its tests run
    @p parallel at a time (ctest --parallel: one of our machines has 30 or 32 threads where a hosted runner has 4),
    in the build's own job (testsInBuild): a shard job would download the tree the build job uploads, 2.7 GB for
    ASan, and our uplink carries 6 MB/s (measured 2026-12-10), seven minutes for nothing. So such a row is the one
    shard of its build, and the shards' matrix leaves it out (outputs). @p platform is the kind of runner of ours
    (PLATFORMS). Where the kind caps its CPU (cpuFeatureCap), the row carries the cap, which its jobs pass to the
    tests as ISOLINE_CPU_FEATURE_CAP; a row without the key runs uncapped."""
    row = dict(configuration, runner=PLATFORMS[platform].labels, parallel=parallel, testsInBuild=True)
    if PLATFORMS[platform].cpuFeatureCap:
        row["cpuFeatureCap"] = PLATFORMS[platform].cpuFeatureCap
    return row


# The sharded jobs' rows on our runners, by job and lane; a job or lane absent here keeps MATRICES' rows. Each row is
# its hosted twin's configuration (ours()) built and tested in one job, the arm64 rows stay as they are: the quick
# share took 49 minutes of tests serially under ASan and 41 under GCC debug, the full suite 346 and 68 (the tables of
# 2026-12-04 and 2026-12-08), so eight at a time leave each quick build about 6 minutes of tests and the full ASan
# suite about 45, beside the arm64 shards' hosted hour.
SELF_HOSTED_MATRICES = {
    "asan": {
        "full": shardRows(1, lane="full", **ours(ASAN_X64, 8)) + shardRows(17, lane="full", **ASAN_ARM64),
        "quick": shardRows(1, lane="quick", **ours(ASAN_X64, 8)),
    },
    "gcc": {
        "full": shardRows(1, lane="full", **ours(GCC_DEBUG, 8, "linux-gcc14"))
        + shardRows(1, lane="full", **ours(GCC_RELEASE, 8, "linux-gcc14")),
        "quick": shardRows(1, lane="quick", **ours(GCC_DEBUG, 8, "linux-gcc14")),
    },
    # The M1 Max's 8 performance cores, its one slot, shared with the macOS session's own builds: the quick share took
    # 52 minutes of tests serially under Apple Clang (2026-12-10), so four at a time leave about 13; the full suite,
    # 131 (2026-12-04), about 33. Six at a time timed out the CPU-heavy cases (Translator, InterpreterThreads,
    # TypedHostContext, Disassembler) whenever the Mac also built (2026-12-21/22, #448, #456, #461, #463).
    "macos": {
        "full": shardRows(1, lane="full", **ours(MACOS_CLANG, 4, "macos")),
        "quick": shardRows(1, lane="quick", **ours(MACOS_CLANG, 4, "macos")),
    },
}

# The kind of runner of ours each job of SELF_HOSTED_MATRICES takes, whose switch decides for it.
MATRIX_PLATFORMS = {"asan": "linux", "gcc": "linux-gcc14", "macos": "macos"}

# The jobs outside MATRICES that may run on our runners, each with the hosted runner it takes otherwise: the plan's
# `runners` output, which each job's runs-on reads. Left out, and why (docs/ci.md): TSan sets a kernel sysctl, the
# arm64 cross lane needs binfmt and podman, the hardware proofs (CET, AVX-512 under SDE, arm64 PAC) need the hosted
# kernels and CPUs, the jobs with a container of their own need nesting; coverage, modules and s390x wait for the
# capacity, measured, as do the jobs that publish; and the light jobs of HOSTED_JOBS.
RUNNER_JOBS = {
    "linux-clang-tidy": "ubuntu-24.04",
    "docs": "ubuntu-24.04",
}

# linux-clang-tidy's shards on hosted runners. A whole tree is about 2'500 units, more than one runner checks in a job:
# it was cancelled at 120 minutes in every run looked at (52014877666, 52076121084). Six shards, four units at a time,
# took 47, 87, 104, 113 and 170 minutes in run 52095919758, and one lost its runner after 108. Units of 3 GiB each had
# left the runner 1.6 GiB, so a shard checks three at a time now, which takes up to a third longer. A share is not all a
# shard compiles: where a unit needs a file the isoline tool generates, the tool's some 600 units come first. Eight such
# shards took 79 to 167 minutes in run 52146417035, of the job's 350. A change that selects fewer units
# (scripts/tidy-selection.py) takes a shard for each TIDY_SOURCES_PER_SHARD of its sources, an eighth of the tree's; our
# runners take the whole in one job.
TIDY_SHARDS = 8
TIDY_SOURCES_PER_SHARD = 190


def tidyRows(sources, selfHosted):
    """linux-clang-tidy's matrix rows, `{shard, shards}`: for @p sources to check, None for every one, on our runners
    when @p selfHosted."""
    shards = TIDY_SHARDS if sources is None else min(TIDY_SHARDS, max(1, -(-sources // TIDY_SOURCES_PER_SHARD)))
    shards = 1 if selfHosted else shards
    return [{"shard": shard, "shards": shards} for shard in range(1, shards + 1)]


# The light jobs: seconds to minutes each, needing neither our compile cache nor our toolchains, so they run on a
# hosted runner in every run, trusted or not (issue #214). On ours they queued for hours behind the hour-long builds
# of the one desktop runner, and a whole run waited on its plan (2026-12-11, 2026-12-22/23). Each job's runs-on names
# LIGHT_RUNNER literally, and a job that needs no plan does not wait for one. The price: a hosted job waits for a
# hosted runner, under the organization's cap of concurrent jobs, which took 20 minutes and more on 2026-12-10.
LIGHT_RUNNER = "ubuntu-24.04"
HOSTED_JOBS = {
    "plan": "Python over the event and the API, seconds",
    "vendor-check": "a CMake script comparing files with its MANIFEST, and the lowering-data lists against their "
    "merge base, seconds",
    "clang-format": "apt.llvm.org's clang-format, the release ours runs, over the sources, a minute",
    "linux-clang-asan-result": "a verdict over its needs' results, seconds",
    "linux-gcc-result": "a verdict over its needs' results, seconds",
    "windows-msvc-result": "a verdict over its needs' results, seconds",
    "macos-clang-result": "a verdict over its needs' results, seconds",
    "doc-checks": "Python over the documents, seconds",
    "extension-guests": "the pinned tools, fetched through the Actions cache, rebuild the guests, minutes",
    "benchmark-guests": "the pinned tools, fetched through the Actions cache, rebuild the guests, minutes",
}

# The jobs that need no plan, the plan's own among them: each is light (HOSTED_JOBS), and starts with the run.
PLANLESS_JOBS = ("plan", "vendor-check", "clang-format")

# The condition of a job that only the schedule runs, whose events no pull request and no quick lane are: it needs no
# plan, skips no draft, and stays on a hosted runner (scripts/nightly-run.py's yield-to-the-night, which looks for the
# night's run whether or not a machine of ours is up).
SCHEDULE_ONLY = "github.event_name == 'schedule'"

# The kill switches: one repository variable per kind of runner (PLATFORMS), which the plan job reads. Only
# SELF_HOSTED_ON gives a trusted run that kind; off, or absent, its jobs run hosted, so a dead runner never strands a
# run. Any other value is warned of, and reads as off. The Linux one also decides for the jobs of RUNNER_JOBS.
SELF_HOSTED_SWITCH = PLATFORMS["linux"].switch
SELF_HOSTED_ON = "on"
SELF_HOSTED_VALUES = (SELF_HOSTED_ON, "off", "")

# Which runs are trusted with our runners, by event: anything not listed (a fork's pull_request_target, an
# issue_comment, ...) is not. The runner image's job-started hook (.github/runner/image/job-started.sh) applies the
# same rule before a job's first step, since a fork's pull request runs the fork's workflow, which could name our
# labels itself; ci-plan_test.py checks the two agree.
TRUSTED_PUSH_REFS = ("refs/heads/master", "refs/heads/train/*")
TRUST_RULES = {
    "workflow_dispatch": "always",  # write access
    "schedule": "always",  # the default branch's workflow
    "merge_group": "always",  # the queue's, of pull requests already allowed in
    "push": "a trusted ref",
    "pull_request": "a head of this repository",  # a fork's never
}
TRUST_CHECKS = {
    "always": lambda ref, event, repository: True,
    "a trusted ref": lambda ref, event, repository: any(fnmatch.fnmatchcase(ref, pattern)
                                                        for pattern in TRUSTED_PUSH_REFS),
    "a head of this repository": lambda ref, event, repository: bool(repository) and repository == (
        ((event.get("pull_request") or {}).get("head") or {}).get("repo") or {}).get("full_name"),
}


def trustedRun(eventName, ref, event, repository):
    """Whether a run of @p eventName on @p ref, its payload @p event, may use our runners (TRUST_RULES)."""
    rule = TRUST_RULES.get(eventName)
    return rule is not None and TRUST_CHECKS[rule](ref, event, repository)


LANES = ("quick", "full", "nightly")

# The lane of MATRICES, and of the jobs gated on the plan's `lane` output, that each lane runs: the nightly lane runs
# the full lane's jobs and matrices, and adds the nightly-tier groups.
JOBS_LANE = {"quick": "quick", "full": "full", "nightly": "full"}

# The lanes that leave our runners alone whatever the switches say: the machines stand beside people who sleep when the
# nightly lane runs (the owner's decision of 2026-12-16).
HOSTED_LANES = ("nightly",)

# The tier of a deferred platform's groups, which no lane enables whole and which have no path rules: they run only
# through their label on a pull request, or a dispatch naming them, so their jobs stay ready for the platform's
# revival without CI spending on them. FreeBSD's since the owner's decision of 2026-12-10 (features first, the
# platform later): its code, presets and .github/actions/freebsd are kept. Reviving a platform moves its groups back
# to their tier (FreeBSD's: freebsd-x86 full, with its path rules; freebsd-arm64 nightly).
DEFERRED_TIER = "deferred"

# The tiers whose groups a lane enables whole, before labels, path rules and a dispatch's choice add single ones.
# No lane runs DEFERRED_TIER.
TIERS = ("full", "nightly", DEFERRED_TIER)
LANE_TIERS = {"quick": (), "full": ("full",), "nightly": ("full", "nightly")}

# What docs/ci.md's lane table says of each lane: when it runs, and what it runs besides its groups.
LANE_DOCS = {
    "quick": ("every pull request push, every merge group, every master push",
              "the required checks: ASan and macOS, on fewer shards, each running the quick share of its suite, "
              "clang-format and the documentation site; the vendor and guest checks"),
    "full": ("a dispatch, a pull request labelled `ci:full`, a merge group with any pull request so labelled",
             "every job, every test, every architecture"),
    "nightly": ("a timer of ours by a dispatch, at night (the schedule, Build 01:23 UTC and Benchmark arm64 03:07 UTC, "
                "where it did not)", "the full lane"),
}


class Group(NamedTuple):
    """A row of GROUPS: jobs enabled together, by their tier's lanes, their label, or a changed file."""

    name: str  # The name the plan's `groups` output lists, and each of its jobs' `if` tests for.
    tier: str  # One of TIERS: the lowest lane that enables the group whole (none for DEFERRED_TIER).
    label: str  # The pull request label that enables the group in any lane.
    jobs: tuple  # The ids of the group's jobs in `workflow`.
    title: str  # What the jobs run, for docs/ci.md.
    measured: str  # The jobs' measured durations, a job's each, for docs/ci.md.
    paths: tuple = ()  # Path rules (fnmatch patterns, `*` matching `/` too): a changed file matching one enables it.
    workflow: str = "build.yml"  # The workflow under .github/workflows that holds the jobs.


# The job groups. A group is for jobs of about 45 minutes or more, or on scarce runners (macOS Intel, Windows arm64),
# measured on the full runs of 2026-12-06 to 2026-12-10 (Build 47795286968, 48054470453, 48306975743, 48475962780;
# Benchmark arm64 48418437972 to 48475962832), or for a platform the owner took off the required checks (Windows,
# 2026-12-10: a required Windows check held every other change up). A required check's jobs are never in one: they run in every lane.
# Path rules only for full-tier groups: a nightly-tier group, a job of hours, runs on a pull request through its own
# label alone.
GROUPS = (
    # FreeBSD is deferred (DEFERRED_TIER, the owner's decision of 2026-12-10): run by its label or a dispatch alone.
    # On revival freebsd-x86 is full-tier again, with its path rules "*FreeBSD*", "*FreeBsd*",
    # ".github/actions/freebsd/*"; freebsd-arm64 nightly-tier.
    Group("freebsd-x86", DEFERRED_TIER, "ci:freebsd", ("freebsd-x86",),
          "FreeBSD x86_64 Clang, in a VM", "10–22 min"),
    Group("freebsd-arm64", DEFERRED_TIER, "ci:freebsd-arm64", ("freebsd-arm64",),
          "FreeBSD aarch64 Clang, in an emulated VM", "222–300 min (its cap)"),
    # Hours, so nightly-tier (the owner's rule: a job of hours runs on a pull request only when chosen): ci:bench
    # alone runs it on one. Per pull request, performance is guarded by the instruction counts each train member
    # measures (CONTRIBUTING.md, "Merge flow"); a CI gate on them is #149.
    Group("bench-arm64", "nightly", "ci:bench", ("bars",),
          "Floor and Wasmtime bars (arm64), nightly at 03:07 UTC", "71–211 min", workflow="benchmark-arm64.yml"),
    # Built once per architecture and tested in shards (BUILD_JOBS["coverage"]).
    Group("coverage", "full", "ci:coverage",
          ("linux-clang-coverage-build", "linux-clang-coverage-shard", "linux-clang-coverage"),
          "Linux Clang coverage, x86-64 and arm64: one build each, six shards each, and the ratchet", "over 120 min",
          paths=("coverage-baseline*.txt", "scripts/coverage-check.py", "scripts/coverage-test-times.txt")),
    Group("fuzz-smoke", "full", "ci:fuzz", ("linux-clang-fuzz-smoke", "linux-clang-oss-fuzz"),
          "fuzz smoke, x86-64 and arm64; the OSS-Fuzz build and its fuzzers, "
          "x86-64 (40 min for address, 42 for undefined)", "41–60 min",
          paths=("tests/fuzz/*", ".github/workflows/fuzz.yml", "scripts/fuzz-tables.py", "scripts/build-kinds.txt",
                 "scripts/oss-fuzz*", "cmake/IsolineOssFuzz.cmake")),
    Group("tsan", "full", "ci:tsan", ("linux-clang-tsan",),
          "Linux Clang TSan, twelve shards", "over 180 min"),
    # GCC 14, built once per preset and tested in shards (BUILD_JOBS["gcc"]): in the quick lane's three debug shards of
    # the quick share when its label enables it; in the full lane the debug and the release build's whole suites. No
    # path rule (the owner's decision of 2026-12-16): a change is compiled with GCC locally before it merges
    # (CONTRIBUTING.md, rule 5), and the nightly run tests it.
    Group("gcc", "full", "ci:gcc", ("linux-gcc-build", "linux-gcc", "linux-gcc-result"),
          "Linux GCC 14: debug (quick lane: three shards of the quick share), and release in the full lane",
          "15–48 min"),
    Group("modules", "full", "ci:modules", ("linux-clang-modules", "linux-gcc-modules", "windows-msvc-modules"),
          "C++ modules: Clang (four rows), GCC (three shards), MSVC", "39 to over 180 min"),
    Group("cxx26", "full", "ci:cxx26", ("linux-gcc-cxx26",),
          "GCC 16 C++26 reflection and contracts, six shards", "56–92 min"),
    Group("qemu", "full", "ci:qemu", ("linux-arm64-qemu-smoke", "linux-gcc-s390x-qemu"),
          "arm64 cross under qemu (cortex-a53), s390x big-endian under qemu", "over 120 min"),
    Group("hardening", "full", "ci:hardening",
          ("linux-shadow-stack", "linux-clang-libcxx-hardened", "windows-cfg-cet"),
          "CET shadow stacks, hardened libc++, Windows /guard:cf /CETCOMPAT", "11 to over 180 min"),
    # x86-64's SIMD tiers under Intel SDE (P5b D27): the schedule and a dispatch run it, a pull request only through
    # its label or ci:full, never through a path rule (D29, the owner's ruling of 2026-12-08: not on every pull
    # request; a red night blocks the next merge that touches compiler/x86_64/). scripts/simd-tiers-sde.py holds
    # what runs under each emulated CPU.
    Group("simd-sde", "full", "ci:simd-sde", ("x86-simd-tiers-sde",),
          "x86-64 SIMD tiers under Intel SDE (`-hsw`, `-icx`): the `[simd]` cases, and the SIMD spec directories "
          "once x86-64 compiles them", "not yet measured"),
    Group("linux-arm64", "full", "ci:linux-arm64", ("linux-arm64-clang", "linux-clang-release-perf-arm64"),
          "Linux arm64 Clang, release interrupt latency (arm64)", "34 to over 120 min"),
    Group("macos", "full", "ci:macos", ("macos-hardened-jit", "macos-x86_64-compile"),
          "macOS hardened runtime (arm64, and x86-64 on macos-15-intel), macOS x86-64 compile", "5–89 min"),
    # Windows MSVC, built once per architecture and tested in shards (BUILD_JOBS["msvc"]): x64 in the quick lane's
    # three shards of the quick share when a label or a path rule enables it; in the full lane x64's whole suite and
    # ARM64's unit label.
    # Its path rules are the file names of the Windows and MSVC sources, tests, toolchains and timing tables, under the
    # directories that hold code: a document or a script about Windows (docs/windows-gate.md, the local gate's
    # scripts) is not one.
    Group("windows", "full", "ci:windows", ("windows-msvc-build", "windows-msvc", "windows-msvc-result"),
          "Windows MSVC: x64 (quick lane: three shards of the quick share), and ARM64's unit label in the full lane",
          "25 to over 120 min", paths=tuple(f"{root}/*{name}*" for root in ("src", "tests", "cmake")
                                   for name in ("Windows", "windows", "Win32", "win32", "Msvc", "msvc", "MSVC"))
          # Another core-cpp, whose Windows backends change with it.
          + ("scripts/msvc-*", "cmake/IsolineCoreCppPin.cmake")),
    Group("windows-arm64", "full", "ci:windows-arm64", ("windows-arm64-compile",),
          "Windows arm64 MSVC compile and unwind, on windows-11-arm", "7–14 min",
          paths=("*WindowsArm64*", "*Arm64Windows*", "*arm64-windows*")),
    # Short, and a group for its path rules: they run it on the pull requests that can break it, in the quick lane too.
    Group("emscripten", "full", "ci:emscripten", ("linux-emscripten-binary",),
          "the module model alone (`ISOLINE_BINARY_ONLY`), built with Emscripten and tested in node",
          "not yet measured",
          paths=("src/isoline/binary/*", "cmake/Isoline*", "CMakePresets.json")),
    # The one job that does not build the pinned core-cpp, for what a distribution does (scripts/system-core-cpp.sh).
    Group("system-core-cpp", "full", "ci:system-core-cpp", ("linux-system-core-cpp",),
          "Isoline built offline against an installed core-cpp, and consumed from C++ and C", "not yet measured",
          paths=("cmake/IsolineCoreCpp*", "cmake/core-cpp-probe/*", "cmake/IsolineDependencies.cmake",
                 "cmake/IsolineInstall.cmake", "cmake/IsolinePicTwins.cmake", "src/isoline/c/CMakeLists.txt",
                 "tests/c/CheckInstall.cmake", "tests/cmake/check-install.cmake", "scripts/system-core-cpp.sh")),
)
GROUP_NAMES = tuple(group.name for group in GROUPS)

# The checks the ruleset requires (CONTRIBUTING.md): their jobs are in no group, and run in every lane.
# Windows MSVC is not one since 2026-12-10 (the owner's decision): it is the windows group. Nor is GCC since
# 2026-12-16 (the owner's decision too), the gcc group: the ruleset still names Linux GCC (gcc-debug), which a run
# without the group reports as skipped, and GitHub counts a skipped check as passed.
# The documentation site (the docs job: the website's gate, scripts/site-gate.sh) is one since 2026-12-21 (the
# owner's decision): every page, example and reference it shows is built and checked on every run.
REQUIRED_CHECKS = ("clang-format", "Linux Clang (ASan + UBSan, clang-tidy)", "macOS Apple Clang", "Documentation site")

# The tiers whose groups a label may enable, by event; any other event's labels enable groups of every tier. A merge
# group's members ran their nightly-tier groups on their own pull requests, and the queue waits for the required
# checks alone: a nightly-tier job there would hold a runner for hours on a ref already merged and deleted, again
# for every group the queue re-forms. So a merge group drops its members' nightly-tier labels, saying so in the log,
# and their deferred-tier ones too: a deferred platform is run when asked for, on its pull request.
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
    "docs/conformance.md", "docs/cross-compiling.md", "docs/debug-symbols.md", "docs/debugging.md",
    "docs/design/component-model.md", "docs/embedding.md", "docs/fuzzing.md", "docs/interpreter.md", "docs/language-features.md", "docs/modules.md",
    "docs/performance.md", "docs/platform.md", "docs/project-board.md", "docs/wasi.md",
    "scripts/testdata/mkdocs-snippets/pages/index.md", "website/news/index.md", "website/reference/api-names.md",
)
# Documents the sources name without reading them, each with where and why.
DOCS_NAMED_NOT_READ = {
    "docs/building.md": "messages of cmake/IsolineCoreCpp.cmake and cmake/IsolineDependencies.cmake point a reader to it",
    "docs/ci.md": "scripts/tidy-selection_test.py names it as a changed file; DOC_CHECKS' ci-plan_test.py reads it",
    "docs/windows-gate.md": "scripts/windows-affected_test.py names it as a changed path no rule may flag",
    "website/index.md": "scripts/check-site-pages_test.py writes one of its own; DOC_CHECKS runs it over the real pages",
    "website/benchmarks/methodology.md": "the website's pages are the docs job's, which runs on a docs-only change too",
    "website/cache/embedding.md": "the website's pages are the docs job's, which runs on a docs-only change too",
    "website/components.md": "the website's pages are the docs job's, which runs on a docs-only change too",
    "website/embedding/index.md": "the website's pages are the docs job's, which runs on a docs-only change too",
    "website/internals/component-model.md": "a bare component-model.md names it too; the site's stub of"
                                            " docs/design/component-model.md, which the docs job builds",
    "website/platforms.md": "the website's pages are the docs job's, which runs on a docs-only change too",
    "website/security-model.md": "the website's pages are the docs job's, which runs on a docs-only change too",
    "website/wasi/permissions.md": "the website's pages are the docs job's, which runs on a docs-only change too",
    "website/reference/performance.md": "a bare performance.md names it too; the site's stub of docs/performance.md,"
                                        " which the docs job builds",
    "website/reference/cli.md": "a bare cli.md names it too; the site's stub of docs/cli.md, which the docs job builds",
    "website/reference/conformance.md": "a bare conformance.md names it too; the site's stub of docs/conformance.md,"
                                        " which the docs job builds",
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
    ("scripts/c-api-reentrancy-docs.py", "check", "--source", "."),  # docs/c-api.md's re-entrancy table
    ("scripts/check-site-pages_test.py",),  # website/'s pages include their code from examples/website/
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


def plan(eventName, ref, event, dispatchLane, groupLabels=None, changedFiles=(), dispatchGroups="", repository="",
         selfHostedSwitch="", switches=None, tidySources=0):
    """The plan of a run: {lane, jobsLane, groups, publish, storeSave, docsOnly, matrices, warnings, notes}.
    @p groupLabels
    are a merge group's pull requests' label sets (mergeGroupLabels), None when they could not be read;
    @p changedFiles the files a pull request or merge group changes, for the path rules (None when they could not be
    read); @p dispatchGroups the groups a dispatch adds (requestedGroups). publish is whether the run is the default
    branch's full run that publishes its reports: the nightly one, or a dispatch of the full or nightly lane.
    storeSave is the minutes of STORE_SAVES when the run refreshes the compile cache's stores, None when it does
    not. docsOnly is whether the run changes documentation alone (DOC_PATHS), and runs no build or test job.
    selfHosted is whether the run takes our runners (a trusted run, TRUST_RULES, of @p repository, its lane none of
    HOSTED_LANES, while
    @p selfHostedSwitch, the Linux switch, is SELF_HOSTED_ON): then runners, RUNNER_JOBS' runs-on by job, names ours.
    @p switches holds every kind's switch by its variable's name (PLATFORMS), the Linux one defaulting to
    @p selfHostedSwitch; a sharded job takes SELF_HOSTED_MATRICES' rows where its kind's switch is on in a trusted
    run, unless the run saves a store. @p tidySources is how many sources the change makes clang-tidy check, None for
    every one, as the full lane does whatever it says (tidyRows)."""
    rule = EVENT_LANES.get(eventName, DEFAULT_LANE)
    lane = rule if rule in LANES else LANE_RULES[rule](event, dispatchLane, groupLabels)
    labelSets = pullRequestLabels(event) if eventName == "pull_request" else groupLabels or []
    jobsLane = JOBS_LANE[lane]
    publish = jobsLane == "full" and eventName in ("schedule", "workflow_dispatch") and ref == DEFAULT_BRANCH_REF
    switches = {SELF_HOSTED_SWITCH: selfHostedSwitch, **(switches or {})}
    trusted = trustedRun(eventName, ref, event, repository) and lane not in HOSTED_LANES
    kindsOn = {kind for kind, platform in PLATFORMS.items() if trusted and switches.get(platform.switch) == SELF_HOSTED_ON}
    selfHosted = "linux" in kindsOn
    storeSave = STORE_SAVES.get(eventName) if ref == DEFAULT_BRANCH_REF else None
    # A run that saves a store keeps the sharded jobs' hosted rows: the stores are the Actions cache's, which the
    # hosted runs (a fork's, any with the switch off) compile from, and our runners never save one.
    ourRows = {job: rows for job, rows in SELF_HOSTED_MATRICES.items()
               if MATRIX_PLATFORMS[job] in kindsOn and storeSave is None}
    matrices = {job: {"include": ourRows.get(job, {}).get(jobsLane, lanes[jobsLane])} for job, lanes in MATRICES.items()}
    runners = {job: SELF_HOSTED_RUNNER if selfHosted else hosted for job, hosted in RUNNER_JOBS.items()}
    labelTiers = LABEL_TIERS.get(eventName, TIERS)
    groups = enabledGroups(lane, labelSets, changedFiles, requestedGroups(dispatchGroups), labelTiers)
    notes = [f"label {group.label} is left to its pull request: a {eventName} runs no {group.tier}-tier group"
             for group in GROUPS if group.tier not in labelTiers and any(group.label in labels for labels in labelSets)]
    warnings = [f"label {label} names no CI group (docs/ci.md), ignored" for label in unknownLabels(labelSets)]
    if changedFiles is None:
        warnings.append("the changed files could not be read: every group with path rules runs")
    warnings += [f"the variable {name} is {value!r}, neither on nor off: read as off"
                 for name, value in switches.items() if value not in SELF_HOSTED_VALUES]
    # A label or a group asks for the build: only a quick run with no group is docs-only.
    docsOnly = (eventName in DOCS_ONLY_EVENTS and jobsLane == "quick" and not groups and bool(changedFiles)
                and all(isDocumentation(path) for path in changedFiles))
    return {"lane": lane, "jobsLane": jobsLane, "groups": groups, "publish": publish, "storeSave": storeSave,
            "docsOnly": docsOnly, "selfHosted": selfHosted, "runners": runners, "matrices": matrices,
            "tidyRows": tidyRows(None if jobsLane == "full" else tidySources, selfHosted),
            "warnings": warnings, "notes": notes}


def outputs(result):
    """The plan as GITHUB_OUTPUT lines: lane (the jobs' lane, quick or full: the nightly lane runs the full lane's
    jobs), groups (a JSON array of the enabled groups' names), publish, store_save (the minutes of STORE_SAVES, empty
    when the run saves no store), docs_only, self_hosted, runners (RUNNER_JOBS' runs-on, a JSON object), sharded (a
    JSON array of the sharded jobs with a shard job to run: a row that tests in its build job is none), tidy_matrix
    (tidyRows), and per
    sharded job its shards' <job>_matrix and its builds' <job>_build_matrix (an underscore: an expression reads it as
    needs.plan.outputs.<job>_matrix)."""
    def compact(value):
        return json.dumps(value, separators=(",", ":"))

    storeSave = "" if result["storeSave"] is None else str(result["storeSave"])
    lines = [f"lane={result['jobsLane']}", f"groups={compact(result['groups'])}",
             f"publish={'true' if result['publish'] else 'false'}", f"store_save={storeSave}",
             f"docs_only={'true' if result['docsOnly'] else 'false'}",
             f"self_hosted={'true' if result['selfHosted'] else 'false'}", f"runners={compact(result['runners'])}"]
    shards = {job: [row for row in matrix["include"] if not row.get("testsInBuild")]
              for job, matrix in result["matrices"].items()}
    lines += [f"sharded={compact([job for job, rows in shards.items() if rows])}",
              f"tidy_matrix={compact({'include': result['tidyRows']})}"]
    for job, matrix in result["matrices"].items():
        builds = {"include": buildRows(matrix["include"])}
        lines += [f"{job}_matrix={compact({'include': shards[job]})}", f"{job}_build_matrix={compact(builds)}"]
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


def tidySources(eventName, event, diff, root):
    """How many sources of the checkout at @p root the run's change makes clang-tidy check, None for every one, and
    where that cannot be told: the job's own selection (its step "Select the translation units"), before there is a
    build tree. A merge group's change is read as changedFiles() does, any other run's as its commit's against the
    first parent."""
    try:
        changed = (changedFiles(eventName, event, diff) if eventName == "merge_group" else diff("HEAD^1", "HEAD"))
        script = pathlib.Path(__file__).resolve().parent / "tidy-selection.py"
        spec = importlib.util.spec_from_file_location("tidySelection", script)
        selection = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(selection)
        files = selection.firstPartyFiles(root)
        return selection.affectedUnits(set(changed), files) if files and changed is not None else None
    except Exception as error:  # Unread, clang-tidy takes the whole tree's shards.
        print(f"clang-tidy's sources: {error!r}", file=sys.stderr)
        return None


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
                  groupLabels, changedFiles(eventName, event, gitChangedFiles), os.environ.get("ISOLINE_CI_GROUPS", ""),
                  os.environ.get("GITHUB_REPOSITORY", ""), os.environ.get(SELF_HOSTED_SWITCH, ""),
                  {platform.switch: os.environ.get(platform.switch, "") for platform in PLATFORMS.values()},
                  tidySources(eventName, event, gitChangedFiles, pathlib.Path(__file__).resolve().parent.parent))
    # Workflow commands on stderr: stdout is GITHUB_OUTPUT's.
    for warning in result["warnings"]:
        print(f"::warning title=ci-plan::{warning}", file=sys.stderr)
    for note in result["notes"]:
        print(f"note: {note}", file=sys.stderr)
    print(f"lane {result['lane']}, groups {', '.join(result['groups']) or 'none'}, publish {result['publish']}, "
          f"runners {'ours' if result['selfHosted'] else 'hosted'}, clang-tidy shards {len(result['tidyRows'])}",
          file=sys.stderr)
    sys.stdout.write(outputs(result))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
