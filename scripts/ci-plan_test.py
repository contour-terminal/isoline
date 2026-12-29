#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Self-test of ci-plan.py: which lane each event runs, a merge group's from its pull requests' labels, which job
groups each run enables, the matrices each lane's jobs get, and that the workflows and docs/ci.md agree with the
group table."""

import contextlib
import importlib.util
import io
import json
import ntpath
import os
import pathlib
import posixpath
import re
import shutil
import subprocess
import tempfile
import unittest
import urllib.error

SCRIPTS = pathlib.Path(__file__).resolve().parent
SCRIPT = SCRIPTS / "ci-plan.py"
WORKFLOWS = SCRIPTS.parent / ".github" / "workflows"
CI_DOC = SCRIPTS.parent / "docs" / "ci.md"


def loadCiPlan():
    """Loads ci-plan.py by path: its name is not an importable module name."""
    spec = importlib.util.spec_from_file_location("ci_plan", SCRIPT)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


ciPlan = loadCiPlan()
MASTER = ciPlan.DEFAULT_BRANCH_REF


def pullRequest(action="synchronize", labels=(), label=None):
    """A pull_request event's payload, as GITHUB_EVENT_PATH holds it, reduced to what the plan reads."""
    event = {"action": action, "pull_request": {"labels": [{"name": name} for name in labels]}}
    if label is not None:
        event["label"] = {"name": label}
    return event


BASE = "b" * 40
FIRST, SECOND = "1" * 40, "2" * 40
MERGE1, MERGE2 = "a" * 40, "c" * 40


def mergeGroup(queuedFor=12):
    """A merge_group event's payload, reduced to what the plan reads: queued for pull request @p queuedFor."""
    return {"merge_group": {"base_sha": BASE, "head_sha": MERGE2, "base_ref": "refs/heads/master",
                            "head_ref": f"refs/heads/gh-readonly-queue/master/pr-{queuedFor}-{SECOND}"}}


def chainOf(*rows):
    """A fake of gitFirstParentChain giving @p rows for the group's base and head, and failing for any other."""
    def chain(base, head):
        if (base, head) != (BASE, MERGE2):
            raise AssertionError(f"unexpected range {base}..{head}")
        return [list(row) for row in rows]
    return chain


# The group of two: #11 (head FIRST) merged onto the base, then #12 (head SECOND) onto that; newest first.
TWO_MERGES = ((MERGE2, MERGE1, SECOND), (MERGE1, BASE, FIRST))


def pullsOf(labelsByHead):
    """A fake of githubPullsOfCommit: for each head, its pull request (numbered 11, 12, … by head) with labels."""
    numbers = {FIRST: 11, SECOND: 12}
    def pulls(sha):
        if sha not in labelsByHead:
            return []
        return [{"number": numbers[sha], "head": {"sha": sha}, "labels": [{"name": n} for n in labelsByHead[sha]]}]
    return pulls


def failing(*arguments):
    raise OSError("HTTP Error 403: Resource not accessible by integration")


def groupLane(event, chain, pulls):
    """The lane a merge group's run takes, its labels read through the fakes."""
    labels = ciPlan.mergeGroupLabels(event, chain, pulls)
    return ciPlan.plan("merge_group", event["merge_group"]["head_ref"], event, "",
                       None if labels is None else list(labels.values()))


def httpError(code, retryAfter=None):
    """An HTTPError of @p code, as urlopen raises it, with a Retry-After header when @p retryAfter is given."""
    headers = {} if retryAfter is None else {"Retry-After": retryAfter}
    error = urllib.error.HTTPError("https://api.github.com/x", code, "", headers, io.BytesIO())
    error.close()  # Its empty body, closed: an unclosed one warns when the error is collected.
    return error


class Flaky:
    """A fake of githubPullsOfCommit whose first calls raise @p failures in turn, then answer as @p answer does; it
    counts the calls. Paired with a fake clock its sleeps advance, so a test waits for nothing."""

    def __init__(self, failures, answer):
        self.failures, self.answer, self.calls, self.slept, self.now = list(failures), answer, 0, [], 0.0

    def __call__(self, sha):
        self.calls += 1
        if self.failures:
            raise self.failures.pop(0)
        return self.answer(sha)

    def sleep(self, seconds):
        self.slept.append(seconds)
        self.now += seconds

    def clock(self):
        return self.now

    def retrying(self):
        return ciPlan.retrying(self, sleep=self.sleep, clock=self.clock)


class CiPlanTest(unittest.TestCase):
    def test_aPullRequestRunsTheQuickLane(self):
        result = ciPlan.plan("pull_request", "refs/pull/7/merge", pullRequest(), "")
        self.assertEqual((result["lane"], result["publish"]), ("quick", False))

    def test_theFullLabelRunsTheFullLane(self):
        result = ciPlan.plan("pull_request", "refs/pull/7/merge", pullRequest(labels=[ciPlan.FULL_LABEL]), "")
        self.assertEqual((result["lane"], result["publish"]), ("full", False))

    def test_addingTheFullLabelRunsTheFullLane(self):
        event = pullRequest("labeled", labels=[ciPlan.FULL_LABEL], label=ciPlan.FULL_LABEL)
        self.assertEqual(ciPlan.plan("pull_request", "refs/pull/7/merge", event, "")["lane"], "full")

    def test_removingTheFullLabelRunsTheQuickLaneAgain(self):
        event = pullRequest("unlabeled", labels=[], label=ciPlan.FULL_LABEL)
        self.assertEqual(ciPlan.plan("pull_request", "refs/pull/7/merge", event, "")["lane"], "quick")

    def test_anyOtherLabelKeepsTheLaneTheLabelsGive(self):
        event = pullRequest("labeled", labels=["type/bug"], label="type/bug")
        self.assertEqual(ciPlan.plan("pull_request", "refs/pull/7/merge", event, "")["lane"], "quick")

    def test_aMasterPushRunsTheQuickLane(self):
        self.assertEqual(ciPlan.plan("push", MASTER, {}, "")["lane"], "quick")

    def test_theNightlyRunIsTheNightlyLaneRunsTheFullLanesJobsAndPublishes(self):
        result = ciPlan.plan("schedule", MASTER, {}, "")
        self.assertEqual((result["lane"], result["jobsLane"], result["publish"]), ("nightly", "full", True))
        self.assertIn("lane=full\n", ciPlan.outputs(result))

    def test_aDispatchChoosesItsLaneAndPublishesOnlyMastersFullRun(self):
        self.assertEqual(ciPlan.plan("workflow_dispatch", MASTER, {}, "")["publish"], True)
        self.assertEqual(ciPlan.plan("workflow_dispatch", MASTER, {}, "quick")["publish"], False)
        self.assertEqual(ciPlan.plan("workflow_dispatch", "refs/heads/topic", {}, "full")["publish"], False)
        self.assertEqual(ciPlan.plan("workflow_dispatch", MASTER, {}, "nightly")["publish"], True)
        with self.assertRaises(SystemExit):
            ciPlan.plan("workflow_dispatch", MASTER, {}, "everything")

    def test_aMergeGroupWithoutTheFullLabelRunsTheQuickLane(self):
        result = groupLane(mergeGroup(), chainOf(*TWO_MERGES), pullsOf({FIRST: ["performance"], SECOND: []}))
        self.assertEqual((result["lane"], result["publish"]), ("quick", False))

    def test_aMergeGroupWithOneFullLabelledMemberRunsTheFullLane(self):
        # The member ahead in the queue carries it, not the one the group was queued for: the tree holds both.
        result = groupLane(mergeGroup(), chainOf(*TWO_MERGES), pullsOf({FIRST: [ciPlan.FULL_LABEL], SECOND: []}))
        self.assertEqual((result["lane"], result["publish"]), ("full", False))

    def test_aMergeGroupsMembersAreReadInQueueOrder(self):
        labels = ciPlan.mergeGroupLabels(mergeGroup(), chainOf(*TWO_MERGES), pullsOf({FIRST: ["ci:full"], SECOND: []}))
        self.assertEqual(labels, {11: {"ci:full"}, 12: set()})
        self.assertEqual(list(labels), [11, 12])

    def test_aMergeGroupWhoseLabelsCannotBeReadRunsTheFullLane(self):
        bothUnlabelled = pullsOf({FIRST: [], SECOND: []})
        notAQueue = {"merge_group": dict(mergeGroup()["merge_group"], head_ref="refs/heads/topic")}
        cases = {
            "the API fails": (mergeGroup(), chainOf(*TWO_MERGES), failing),
            "git fails": (mergeGroup(), failing, bothUnlabelled),
            "a head has no pull request": (mergeGroup(), chainOf(*TWO_MERGES), pullsOf({SECOND: []})),
            "the chain holds a commit that is no merge": (mergeGroup(), chainOf(TWO_MERGES[0], (MERGE1, BASE)),
                                                          bothUnlabelled),
            "the chain is empty": (mergeGroup(), chainOf(), pullsOf({})),
            "the queued pull request is no member": (mergeGroup(queuedFor=99), chainOf(*TWO_MERGES), bothUnlabelled),
            "the head ref is not a queue's": (notAQueue, chainOf(*TWO_MERGES), bothUnlabelled),
            "the payload lacks the group": ({}, chainOf(*TWO_MERGES), bothUnlabelled),
        }
        for name, (event, chain, pulls) in cases.items():
            with self.subTest(name), contextlib.redirect_stderr(io.StringIO()):
                self.assertIsNone(ciPlan.mergeGroupLabels(event, chain, pulls))
                self.assertEqual(ciPlan.plan("merge_group", "refs/heads/x", event, "", None)["lane"], "full")

    def test_aCommitOfSeveralPullRequestsCountsOnlyTheOneItHeads(self):
        # A stacked pull request contains its base's head too; the API lists both, only the one it heads counts.
        def pulls(sha):
            return [{"number": 30, "head": {"sha": "f" * 40}, "labels": [{"name": ciPlan.FULL_LABEL}]},
                    {"number": {FIRST: 11, SECOND: 12}[sha], "head": {"sha": sha}, "labels": []}]
        self.assertEqual(groupLane(mergeGroup(), chainOf(*TWO_MERGES), pulls)["lane"], "quick")

    def test_aTransientFailureIsRetriedAndTheGroupKeepsTheQuickLane(self):
        flaky = Flaky([httpError(503)], pullsOf({FIRST: [], SECOND: []}))
        with contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(groupLane(mergeGroup(), chainOf(*TWO_MERGES), flaky.retrying())["lane"], "quick")
        self.assertEqual(flaky.slept, [ciPlan.API_RETRY_DELAYS[0]])

    def test_aTransientFailureOnEveryAttemptRunsTheFullLane(self):
        flaky = Flaky([httpError(502)] * 10, pullsOf({FIRST: [], SECOND: []}))
        with contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(groupLane(mergeGroup(), chainOf(*TWO_MERGES), flaky.retrying())["lane"], "full")
        self.assertEqual(flaky.calls, len(ciPlan.API_RETRY_DELAYS) + 1)
        self.assertEqual(flaky.slept, list(ciPlan.API_RETRY_DELAYS))

    def test_aNonTransientFailureRunsTheFullLaneWithoutRetrying(self):
        for error in (httpError(401), httpError(403), httpError(404), ValueError("malformed JSON")):
            with self.subTest(error=repr(error)):
                flaky = Flaky([error], pullsOf({FIRST: [], SECOND: []}))
                with contextlib.redirect_stderr(io.StringIO()):
                    self.assertEqual(groupLane(mergeGroup(), chainOf(*TWO_MERGES), flaky.retrying())["lane"], "full")
                self.assertEqual((flaky.calls, flaky.slept), (1, []))

    def test_whatIsTransient(self):
        for error in (httpError(429), httpError(500), httpError(503), urllib.error.URLError("refused"),
                      TimeoutError("timed out"), ConnectionResetError("reset")):
            with self.subTest(error=repr(error)):
                self.assertTrue(ciPlan.isTransient(error))
        for error in (httpError(400), httpError(401), httpError(403), httpError(404), httpError(422),
                      ValueError("malformed"), KeyError("number")):
            with self.subTest(error=repr(error)):
                self.assertFalse(ciPlan.isTransient(error))

    def test_retryAfterReplacesTheWaitUpToItsCap(self):
        cases = {"7": 7.0, str(ciPlan.RETRY_AFTER_CAP * 10): ciPlan.RETRY_AFTER_CAP,
                 "Wed, 21 Oct 2026 07:28:00 GMT": ciPlan.API_RETRY_DELAYS[0], None: ciPlan.API_RETRY_DELAYS[0]}
        for retryAfter, wait in cases.items():
            with self.subTest(retryAfter=retryAfter):
                flaky = Flaky([httpError(429, retryAfter)], lambda sha: [])
                with contextlib.redirect_stderr(io.StringIO()):
                    self.assertEqual(flaky.retrying()(FIRST), [])
                self.assertEqual(flaky.slept, [wait])

    def test_noWaitStartsPastTheBudget(self):
        flaky = Flaky([httpError(503)], lambda sha: [])
        fetch = flaky.retrying()
        flaky.now = ciPlan.API_RETRY_BUDGET_SECONDS - ciPlan.API_RETRY_DELAYS[0] + 1
        with self.assertRaises(urllib.error.HTTPError):
            fetch(FIRST)
        self.assertEqual((flaky.calls, flaky.slept), (1, []))

    def test_theRetryPolicyFitsThePlanJob(self):
        # Every wait at its longest, before the budget stops them, and a last attempt's timeout: within the plan
        # job's five minutes, with room for its checkout.
        self.assertLessEqual(ciPlan.API_RETRY_BUDGET_SECONDS + ciPlan.RETRY_AFTER_CAP + ciPlan.API_TIMEOUT_SECONDS,
                             4 * 60)

    def test_theQueuedPullRequestIsReadFromTheHeadRef(self):
        self.assertEqual(ciPlan.queuedPullRequest(f"refs/heads/gh-readonly-queue/master/pr-138-{SECOND}"), 138)
        self.assertEqual(ciPlan.queuedPullRequest(f"gh-readonly-queue/release/1.x/pr-7-{SECOND}"), 7)
        self.assertIsNone(ciPlan.queuedPullRequest("refs/heads/master"))

    def test_everyEventOfTheLaneTableNamesALaneOrARule(self):
        for event, rule in ciPlan.EVENT_LANES.items():
            with self.subTest(event=event):
                self.assertTrue(rule in ciPlan.LANES or rule in ciPlan.LANE_RULES)
        self.assertIn(ciPlan.DEFAULT_LANE, ciPlan.LANES)
        self.assertIn(ciPlan.UNREADABLE_LABELS_LANE, ciPlan.LANES)
        self.assertEqual(ciPlan.UNREADABLE_LABELS_LANE, "full")

    def test_everyShardedJobHasBothLanesAndConsistentShards(self):
        for job, lanes in ciPlan.MATRICES.items():
            for lane in sorted(set(ciPlan.JOBS_LANE.values())):
                with self.subTest(job=job, lane=lane):
                    rows = lanes[lane]
                    self.assertTrue(rows)
                    self.assertTrue(all(row["lane"] == lane for row in rows))
                    # Per configuration (every field but the shard), the shards run 1..shards exactly once.
                    configurations = {}
                    for row in rows:
                        key = json.dumps({k: v for k, v in row.items() if k != "shard"}, sort_keys=True)
                        configurations.setdefault(key, []).append(row["shard"])
                    for key, shards in configurations.items():
                        self.assertEqual(sorted(shards), list(range(1, json.loads(key)["shards"] + 1)))

    def test_theQuickLaneIsASubsetOfTheFullLanesConfigurations(self):
        # The quick lane narrows the full one; it never runs a configuration the full lane does not.
        for job, lanes in ciPlan.MATRICES.items():
            def configurations(lane):
                return {json.dumps({k: v for k, v in row.items() if k not in ("shard", "shards", "lane")},
                                   sort_keys=True) for row in lanes[lane]}
            with self.subTest(job=job):
                self.assertLessEqual(configurations("quick"), configurations("full"))

    def test_onlyMastersRunsRefreshTheStores(self):
        def storeSave(eventName, ref, event=None, lane=""):
            return ciPlan.plan(eventName, ref, event if event is not None else {}, lane)["storeSave"]

        self.assertEqual(storeSave("schedule", MASTER), 0)
        self.assertEqual(storeSave("push", MASTER), 120)
        self.assertEqual(storeSave("workflow_dispatch", MASTER, lane="quick"), 0)
        self.assertIsNone(storeSave("workflow_dispatch", "refs/heads/ci/build-once", lane="quick"))
        self.assertIsNone(storeSave("pull_request", "refs/pull/7/merge", pullRequest()))
        self.assertIsNone(storeSave("push", "refs/tags/bench-arm64/x"))
        group = mergeGroup()
        self.assertIsNone(ciPlan.plan("merge_group", group["merge_group"]["head_ref"], group, "", [set()])["storeSave"])
        text = ciPlan.outputs(ciPlan.plan("push", MASTER, {}, ""))
        self.assertIn("store_save=120\n", text)

    def test_eachBuildRowIsItsShardsConfiguration(self):
        # One build row per configuration the shards name, each a shard row without the shard's own fields.
        for job, lanes in ciPlan.MATRICES.items():
            for lane, rows in lanes.items():
                with self.subTest(job=job, lane=lane):
                    builds = ciPlan.buildRows(rows)
                    names = [build["build"] for build in builds]
                    self.assertEqual(len(set(names)), len(names))
                    self.assertEqual(set(names), {row["build"] for row in rows})
                    byName = {build["build"]: build for build in builds}
                    for row in rows:
                        self.assertEqual(byName[row["build"]], {k: v for k, v in row.items()
                                                                if k not in ciPlan.SHARD_FIELDS})

    def test_rowsOfOneBuildThatDisagreeAreRefused(self):
        rows = ciPlan.shardRows(2, lane="quick", build="b", preset="gcc-debug")
        rows[1]["preset"] = "gcc-release"
        with self.assertRaises(ValueError):
            ciPlan.buildRows(rows)

    def test_everyBuildOfALaneIsItsOwnArtifact(self):
        # The build tree's artifact is named after the build: two jobs' builds of one name would overwrite each
        # other's in a run.
        for lane in sorted(set(ciPlan.JOBS_LANE.values())):
            with self.subTest(lane=lane):
                names = [build["build"] for lanes in ciPlan.MATRICES.values()
                         for build in ciPlan.buildRows(lanes[lane])]
                self.assertEqual(len(set(names)), len(names))

    def test_eachShardedJobHasItsBuildJobs(self):
        self.assertEqual(set(ciPlan.BUILD_JOBS), set(ciPlan.MATRICES))

    def test_theOutputsAreOneLineEach(self):
        text = ciPlan.outputs(ciPlan.plan("pull_request", "refs/pull/7/merge", pullRequest(), ""))
        lines = text.splitlines()
        self.assertEqual(lines[:8], ["lane=quick", "groups=[]", "publish=false", "store_save=", "docs_only=false",
                                     "self_hosted=false", f"runners={json.dumps(ciPlan.RUNNER_JOBS, separators=(',', ':'))}",
                                     'sharded=["asan","gcc","msvc","macos","coverage"]'])
        for line in lines[8:]:
            name, value = line.split("=", 1)
            self.assertTrue(name.endswith("_matrix"))
            self.assertIn("include", json.loads(value))



FULL_TIER = [group.name for group in ciPlan.GROUPS if group.tier == "full"]
EVERY_GROUP = list(ciPlan.GROUP_NAMES)
# The groups of a deferred platform (FreeBSD, the owner's decision of 2026-12-10), which no lane runs.
DEFERRED = ["freebsd-x86", "freebsd-arm64"]
# The groups the nightly lane runs: every group but the deferred ones.
EVERY_RUN_GROUP = [name for name in EVERY_GROUP if name not in DEFERRED]
NO_CHANGE = ()


def groupsOf(event, changed=NO_CHANGE, eventName="pull_request", dispatchLane="", dispatchGroups=""):
    """The groups a run of @p eventName enables."""
    return ciPlan.plan(eventName, "refs/pull/7/merge", event, dispatchLane, changedFiles=changed,
                       dispatchGroups=dispatchGroups)["groups"]


class JobGroupsTest(unittest.TestCase):
    """#151's acceptance list, the path rules, a dispatch's groups, and the table's own consistency."""

    def test_aQuickPullRequestRunsNoGroup(self):
        self.assertEqual(groupsOf(pullRequest(labels=["performance"])), [])

    def test_theFullLabelRunsEveryFullTierGroupButNotTheJobsOfHours(self):
        groups = groupsOf(pullRequest(labels=[ciPlan.FULL_LABEL]))
        self.assertEqual(groups, FULL_TIER)
        self.assertNotIn("freebsd-arm64", groups)
        self.assertNotIn("bench-arm64", groups)
        self.assertNotIn("freebsd-x86", groups)

    def test_theFreeBsdLabelAloneRunsFreeBsdX86Only(self):
        result = ciPlan.plan("pull_request", "refs/pull/7/merge", pullRequest(labels=["ci:freebsd"]), "")
        self.assertEqual((result["lane"], result["groups"]), ("quick", ["freebsd-x86"]))

    def test_theFreeBsdArm64LabelRunsThatGroup(self):
        self.assertEqual(groupsOf(pullRequest(labels=["ci:freebsd-arm64"])), ["freebsd-arm64"])
        # Beside ci:full too: the label adds it, the lane does not.
        self.assertEqual(groupsOf(pullRequest(labels=[ciPlan.FULL_LABEL, "ci:freebsd-arm64", "ci:bench"])),
                         [name for name in EVERY_GROUP if name != "freebsd-x86"])

    def test_freeBsdIsDeferredRunByNoLaneNorPathOnlyByItsLabelOrADispatch(self):
        # The owner's decision of 2026-12-10: FreeBSD is deferred, its code kept. Its groups are the deferred tier.
        self.assertEqual([group.name for group in ciPlan.GROUPS if group.tier == ciPlan.DEFERRED_TIER], DEFERRED)
        self.assertNotIn(ciPlan.DEFERRED_TIER, [tier for tiers in ciPlan.LANE_TIERS.values() for tier in tiers])
        # No lane runs them: not ci:full, not a dispatch of the full or the nightly lane, not the schedule.
        for groups in (groupsOf(pullRequest(labels=[ciPlan.FULL_LABEL])), groupsOf({}, eventName="schedule"),
                       groupsOf({}, eventName="workflow_dispatch"),
                       groupsOf({}, eventName="workflow_dispatch", dispatchLane="nightly"),
                       groupsOf({}, eventName="push")):
            self.assertFalse(set(DEFERRED) & set(groups))
        # No path rule: a FreeBSD source or the VM action runs nothing.
        for path in ("src/isoline/platform/FaultContextFreeBSDArm64.cpp", ".github/actions/freebsd/action.yml"):
            with self.subTest(path=path):
                self.assertEqual(groupsOf(pullRequest(), changed=[path]), [])
        # Its label on a pull request, or a dispatch naming it, still runs it.
        self.assertEqual(groupsOf(pullRequest(labels=["ci:freebsd"])), ["freebsd-x86"])
        self.assertEqual(groupsOf({}, eventName="workflow_dispatch", dispatchLane="quick",
                                  dispatchGroups="freebsd-x86,freebsd-arm64"), DEFERRED)
        # A merge group drops the label, saying so: its member ran the group on its own pull request.
        event = mergeGroup()
        labels = ciPlan.mergeGroupLabels(event, chainOf(*TWO_MERGES), pullsOf({FIRST: ["ci:freebsd"], SECOND: []}))
        result = ciPlan.plan("merge_group", event["merge_group"]["head_ref"], event, "", list(labels.values()))
        self.assertEqual(result["groups"], [])
        self.assertEqual(len(result["notes"]), 1)
        self.assertIn("ci:freebsd", result["notes"][0])

    def test_theArm64BarsRunOnlyThroughTheirLabelOrNightly(self):
        compilerChange = ["src/isoline/compiler/arm64/Emitter.cpp", "benchmarks/shootout/fib.wat",
                          "scripts/benchmark.py", ".github/workflows/benchmark-arm64.yml"]
        self.assertNotIn("bench-arm64", groupsOf(pullRequest(), changed=compilerChange))
        self.assertNotIn("bench-arm64", groupsOf(pullRequest(labels=[ciPlan.FULL_LABEL]), changed=compilerChange))
        self.assertEqual(groupsOf(pullRequest(labels=["ci:bench"]), changed=compilerChange), ["bench-arm64"])
        self.assertIn("bench-arm64", groupsOf({}, eventName="schedule"))
        self.assertIn("bench-arm64", groupsOf({}, eventName="workflow_dispatch", dispatchLane="nightly"))

    def test_theSimdTiersUnderSdeRunNightlyByDispatchOrLabelButNotOnEveryPullRequest(self):
        # P5b D29: the schedule and a dispatch run x86-simd-tiers-sde; a pull request only through its label or
        # ci:full (#103), never because it changed x86-64's compiler.
        x86Change = ["src/isoline/compiler/x86_64/Emitter.cpp", "src/isoline/compiler/x86_64/SimdTierTable.hpp",
                     "scripts/simd-tiers-sde.py", "tests/spec/compiled-skips.txt"]
        self.assertNotIn("simd-sde", groupsOf(pullRequest(), changed=x86Change))
        self.assertNotIn("simd-sde", groupsOf({}, eventName="push"))
        self.assertEqual(groupsOf(pullRequest(labels=["ci:simd-sde"])), ["simd-sde"])
        self.assertIn("simd-sde", groupsOf(pullRequest(labels=[ciPlan.FULL_LABEL])))
        self.assertIn("simd-sde", groupsOf({}, eventName="schedule"))
        self.assertIn("simd-sde", groupsOf({}, eventName="workflow_dispatch"))
        # On GitHub's x86-64 runners, never ours: SDE's injector needs the kernel's ptrace_scope lowered. A Release
        # build (D27), the two targets the runner script runs, and the script itself.
        job = workflowJobs("build.yml")["x86-simd-tiers-sde"]
        self.assertNotIn("x86-simd-tiers-sde", ciPlan.RUNNER_JOBS)
        self.assertIn("    runs-on: ubuntu-24.04\n", job["text"])
        self.assertIn("sudo sysctl -w kernel.yama.ptrace_scope=0", job["text"])
        self.assertIn("cmake --preset clang-release", job["text"])
        self.assertIn("--target isoline_test isoline_spec_runner", job["text"])
        self.assertIn('python3 -I scripts/simd-tiers-sde.py --sde "$SDE" --build out/clang-release', job["text"])
        # The nightly report names it, so that a red night opens the issue (its needs span several lines).
        self.assertRegex(workflowJobs("build.yml")["nightly-report"]["text"], r"\bx86-simd-tiers-sde,")

    def test_windowsIsNoLongerInTheQuickLane(self):
        # The owner's decision of 2026-12-10: Windows MSVC is no required check, but the windows group, which its
        # label, the full lane, the nightly lane and its path rules run.
        self.assertNotIn("Windows MSVC", ciPlan.REQUIRED_CHECKS)
        self.assertNotIn("windows", groupsOf(pullRequest()))
        self.assertNotIn("windows", groupsOf({}, eventName="push"))
        result = ciPlan.plan("pull_request", "refs/pull/7/merge", pullRequest(labels=["ci:windows"]), "")
        self.assertEqual((result["lane"], result["groups"]), ("quick", ["windows"]))
        self.assertIn("windows", groupsOf(pullRequest(labels=[ciPlan.FULL_LABEL])))
        self.assertIn("windows", groupsOf({}, eventName="schedule"))
        self.assertEqual(groupsOf(pullRequest(), changed=["src/isoline/cli/HostWindows.cpp"]), ["windows"])
        # The quick lane's label runs the quick rows: x64, three shards of the quick share.
        rows = result["matrices"]["msvc"]["include"]
        self.assertEqual({(row["arch"], row["lane"], row["shards"]) for row in rows}, {("x64", "quick", 3)})

    def test_gccIsNoLongerInTheQuickLane(self):
        # The owner's decision of 2026-12-16: GCC's jobs are the gcc group, which the nightly and the full lane run,
        # and a pull request through its label alone: no path rule, the local GCC gate compiles every change.
        self.assertNotIn("Linux GCC (gcc-debug)", ciPlan.REQUIRED_CHECKS)
        changed = ["src/isoline/cli/Main.cpp", "cmake/IsolinePedantic.cmake"]
        self.assertNotIn("gcc", groupsOf(pullRequest(), changed=changed))
        self.assertNotIn("gcc", groupsOf({}, eventName="push"))
        self.assertIn("gcc", groupsOf({}, eventName="schedule"))
        self.assertIn("gcc", groupsOf(pullRequest(labels=[ciPlan.FULL_LABEL])))
        result = ciPlan.plan("pull_request", "refs/pull/7/merge", pullRequest(labels=["ci:gcc"]), "")
        self.assertEqual((result["lane"], result["groups"]), ("quick", ["gcc"]))
        self.assertEqual({(row["preset"], row["lane"]) for row in result["matrices"]["gcc"]["include"]},
                         {("gcc-debug", "quick")})

    def test_aGroupedConfigurationsGroupHoldsItsJobs(self):
        # BuildJobs.group names the group whose jobs are the configuration's build, shards and verdict; a
        # configuration of no group is a required check's.
        groups = {group.name: group for group in ciPlan.GROUPS}
        for matrix, wiring in ciPlan.BUILD_JOBS.items():
            with self.subTest(matrix=matrix):
                if wiring.group:
                    self.assertEqual(set(groups[wiring.group].jobs), set(wiring.jobs))
                    self.assertEqual(groups[wiring.group].workflow, "build.yml")
                else:
                    self.assertFalse(any(job in group.jobs for group in ciPlan.GROUPS for job in wiring.jobs))
        self.assertEqual(ciPlan.BUILD_JOBS["msvc"].group, "windows")

    def test_labelsCombine(self):
        self.assertEqual(groupsOf(pullRequest(labels=["ci:tsan", "ci:freebsd", "ci:bench"])),
                         ["freebsd-x86", "bench-arm64", "tsan"])

    def test_theNightlyLaneRunsEveryGroupButTheDeferredOnes(self):
        self.assertEqual(groupsOf({}, eventName="schedule"), EVERY_RUN_GROUP)
        self.assertEqual(groupsOf({}, eventName="workflow_dispatch", dispatchLane="nightly"), EVERY_RUN_GROUP)

    def test_aDispatchRunsItsLanesGroupsAndThoseItNames(self):
        self.assertEqual(groupsOf({}, eventName="workflow_dispatch"), FULL_TIER)
        self.assertEqual(groupsOf({}, eventName="workflow_dispatch", dispatchLane="quick",
                                  dispatchGroups="freebsd-arm64, tsan"), ["freebsd-arm64", "tsan"])
        self.assertEqual(groupsOf({}, eventName="workflow_dispatch", dispatchLane="full",
                                  dispatchGroups="freebsd-arm64,bench-arm64"),
                         [name for name in EVERY_GROUP if name != "freebsd-x86"])
        with self.assertRaises(SystemExit):
            groupsOf({}, eventName="workflow_dispatch", dispatchGroups="freebsd")

    def test_aMasterPushRunsNoGroupAndATagPushThoseItNames(self):
        self.assertEqual(groupsOf({}, eventName="push"), [])
        self.assertEqual(groupsOf({}, eventName="push", dispatchGroups="bench-arm64"), ["bench-arm64"])
        # Benchmark arm64's dispatch names its group too: its full lane alone would not run a nightly-tier one.
        self.assertEqual(set(groupsOf({}, eventName="workflow_dispatch", dispatchGroups="bench-arm64")),
                         {*FULL_TIER, "bench-arm64"})

    def test_aMergeGroupRunsTheUnionOfItsMembersLabels(self):
        event = mergeGroup()
        labels = ciPlan.mergeGroupLabels(event, chainOf(*TWO_MERGES),
                                         pullsOf({FIRST: ["ci:fuzz"], SECOND: ["ci:tsan", "ci:coverage"]}))
        result = ciPlan.plan("merge_group", event["merge_group"]["head_ref"], event, "", list(labels.values()))
        self.assertEqual((result["lane"], result["groups"]), ("quick", ["coverage", "fuzz-smoke", "tsan"]))
        # With a ci:full member: its lane's groups, the full tier.
        labels = ciPlan.mergeGroupLabels(event, chainOf(*TWO_MERGES),
                                         pullsOf({FIRST: [ciPlan.FULL_LABEL], SECOND: ["ci:tsan"]}))
        result = ciPlan.plan("merge_group", event["merge_group"]["head_ref"], event, "", list(labels.values()))
        self.assertEqual((result["lane"], result["groups"]), ("full", FULL_TIER))

    def test_aMergeGroupDropsItsMembersNightlyTierLabels(self):
        # The members ran them on their pull requests; the queue would merge with the hours-long job still running.
        event = mergeGroup()
        for lane, memberLabels, groups in (("quick", ["ci:freebsd-arm64", "ci:bench", "ci:qemu"], ["qemu"]),
                                           ("full", [ciPlan.FULL_LABEL, "ci:freebsd-arm64", "ci:bench"], FULL_TIER)):
            with self.subTest(lane=lane):
                labels = ciPlan.mergeGroupLabels(event, chainOf(*TWO_MERGES),
                                                 pullsOf({FIRST: memberLabels, SECOND: []}))
                result = ciPlan.plan("merge_group", event["merge_group"]["head_ref"], event, "", list(labels.values()))
                self.assertEqual((result["lane"], result["groups"]), (lane, groups))
                self.assertEqual(len(result["notes"]), 2)
                self.assertTrue(any("ci:freebsd-arm64" in note for note in result["notes"]))
                self.assertTrue(any("ci:bench" in note for note in result["notes"]))
                self.assertEqual(result["warnings"], [])
        # The same labels on a pull request run those groups.
        result = ciPlan.plan("pull_request", "refs/pull/7/merge", pullRequest(labels=["ci:freebsd-arm64", "ci:bench"]),
                             "")
        self.assertEqual((result["groups"], result["notes"]), (["freebsd-arm64", "bench-arm64"], []))

    def test_aMergeGroupWhoseLabelsCannotBeReadRunsTheFullTier(self):
        with contextlib.redirect_stderr(io.StringIO()):
            result = groupLane(mergeGroup(), chainOf(*TWO_MERGES), failing)
        self.assertEqual((result["lane"], result["groups"]), ("full", FULL_TIER))

    def test_anUnknownCiLabelIsIgnoredWithAWarning(self):
        result = ciPlan.plan("pull_request", "refs/pull/7/merge",
                             pullRequest(labels=["ci:freebsd-x86", "ci:tsan", "performance"]), "")
        self.assertEqual(result["groups"], ["tsan"])
        self.assertEqual(len(result["warnings"]), 1)
        self.assertIn("ci:freebsd-x86", result["warnings"][0])
        self.assertEqual(ciPlan.plan("pull_request", "refs/pull/7/merge", pullRequest(labels=["ci:full"]),
                                     "")["warnings"], [])

    def test_aPathRuleRunsItsGroup(self):
        cases = {
            "src/isoline/compiler/arm64/Emitter.cpp": [],
            "benchmarks/shootout/fib.wat": [],
            # FreeBSD is deferred (2026-12-10): its groups have no path rules.
            "src/isoline/platform/FaultContextFreeBSDArm64.cpp": [],
            "src/isoline/execution/StackBoundsFreeBsd.cpp": [],
            "tests/fuzz/CompileFuzzer.cpp": ["fuzz-smoke"],
            "coverage-baseline-arm64.txt": ["coverage"],
            "src/isoline/interpreter/Interpreter.cpp": [],
            "docs/ci.md": [],
            "src/isoline/binary/Encoder.cpp": ["emscripten"],
            "cmake/IsolineOptions.cmake": ["emscripten"],
            "CMakePresets.json": ["emscripten"],
            "cmake/IsolineCoreCppPin.cmake": ["windows", "emscripten", "system-core-cpp"],
            "src/isoline/c/CMakeLists.txt": ["system-core-cpp"],
            "src/isoline/platform/VirtualMemoryWindows.cpp": ["windows"],
            "src/isoline/execution/CpuidMsvc.cpp": ["windows"],
            "cmake/toolchains/msvc-wine-common.cmake": ["windows"],
            "scripts/msvc-x64-test-times.txt": ["windows"],
            "src/isoline/platform/FaultContextWindowsArm64.cpp": ["windows", "windows-arm64"],
            "tests/determinism/arm64-windows.sha256": ["windows", "windows-arm64"],
            "src/isoline/c/win32/Exports.cpp": ["windows"],
            ".github/workflows/build.yml": [],
            # A document or a script about Windows is no Windows code.
            "docs/windows-gate.md": [],
            "scripts/windows-affected.py": [],
            "scripts/windows-gate.sh": [],
            "scripts/install-msvc-wine.sh": [],
        }
        for path, groups in cases.items():
            with self.subTest(path=path):
                self.assertEqual(groupsOf(pullRequest(), changed=[path]), groups)

    def test_noPathRuleRunsANightlyOrDeferredTierGroup(self):
        for group in ciPlan.GROUPS:
            if group.tier != "full":
                with self.subTest(group=group.name):
                    self.assertEqual(group.paths, ())
        everything = [f"{group.name}/{pattern}" for group in ciPlan.GROUPS for pattern in group.paths]
        nightly = {group.name for group in ciPlan.GROUPS if group.tier == "nightly"}
        self.assertEqual(nightly, {"bench-arm64"})
        unpathed = nightly | set(DEFERRED)
        self.assertFalse(unpathed & set(groupsOf(pullRequest(), changed=everything + ["x/FreeBSDArm64.cpp"])))
        with contextlib.redirect_stderr(io.StringIO()):
            self.assertFalse(unpathed & set(groupsOf(pullRequest(), changed=None)))

    def test_unreadChangedFilesRunEveryGroupWithPathRules(self):
        result = ciPlan.plan("pull_request", "refs/pull/7/merge", pullRequest(), "", changedFiles=None)
        self.assertEqual(result["groups"], [group.name for group in ciPlan.GROUPS if group.paths])
        self.assertTrue(any("changed files" in warning for warning in result["warnings"]))

    def test_theChangedFilesComeFromTheMergeCommitOrTheGroupsRange(self):
        calls = []

        def diff(base, head):
            calls.append((base, head))
            return ["a.cpp"]

        self.assertEqual(ciPlan.changedFiles("pull_request", {}, diff), ["a.cpp"])
        self.assertEqual(ciPlan.changedFiles("merge_group", mergeGroup(), diff), ["a.cpp"])
        self.assertEqual(ciPlan.changedFiles("schedule", {}, diff), ())
        self.assertEqual(calls, [("HEAD^1", "HEAD"), (BASE, MERGE2)])
        with contextlib.redirect_stderr(io.StringIO()):
            self.assertIsNone(ciPlan.changedFiles("pull_request", {}, failing))
            self.assertIsNone(ciPlan.changedFiles("merge_group", {}, diff))

    def test_theGroupsOutputIsAJsonArray(self):
        text = ciPlan.outputs(ciPlan.plan("pull_request", "refs/pull/7/merge", pullRequest(labels=["ci:qemu"]), ""))
        self.assertIn('groups=["qemu"]\n', text)

    def test_theTableIsConsistent(self):
        self.assertEqual(len(set(ciPlan.GROUP_NAMES)), len(ciPlan.GROUPS))
        labels = [group.label for group in ciPlan.GROUPS]
        self.assertEqual(len(set(labels)), len(labels))
        self.assertNotIn(ciPlan.FULL_LABEL, labels)
        jobs = [(group.workflow, job) for group in ciPlan.GROUPS for job in group.jobs]
        self.assertEqual(len(set(jobs)), len(jobs), "a job in two groups")
        for group in ciPlan.GROUPS:
            with self.subTest(group=group.name):
                self.assertIn(group.tier, ciPlan.TIERS)
                self.assertTrue(group.label.startswith(ciPlan.CI_LABEL_PREFIX))
                self.assertTrue(group.jobs and group.title and group.measured)
                self.assertTrue((WORKFLOWS / group.workflow).is_file())
        # Each lane covers the one before.
        for lower, higher in zip(ciPlan.LANES, ciPlan.LANES[1:]):
            self.assertLessEqual(set(ciPlan.LANE_TIERS[lower]), set(ciPlan.LANE_TIERS[higher]))
        self.assertEqual(set(ciPlan.LANE_TIERS["nightly"]), set(ciPlan.TIERS) - {ciPlan.DEFERRED_TIER})

    def test_theDocumentsTablesAreTheScripts(self):
        text = CI_DOC.read_text(encoding="utf-8")
        match = re.search(r"<!-- groups-table:begin -->\n(.*?)<!-- groups-table:end -->", text, re.S)
        self.assertIsNotNone(match, "docs/ci.md lacks its groups-table markers")
        self.assertEqual(match.group(1), ciPlan.groupsTable(),
                         "docs/ci.md's tables differ from the script's: python3 -I scripts/ci-plan.py "
                         "--print-groups-table, and paste it between the markers")


def workflowJobs(name):
    """The jobs of workflow @p name: {id: {"name", "if", "needs", "text"}}, read line by line (no YAML parser: the
    selftest runs wherever ctest does). Each job's keys are at four spaces' indentation, its `if` on one line; `text`
    is the job's whole block."""
    text = (WORKFLOWS / name).read_text(encoding="utf-8")
    jobs = {}
    for match in re.finditer(r"^  ([A-Za-z0-9_-]+):\n((?:(?!^  \S).*\n|\n)*)", text[text.index("\njobs:\n"):], re.M):
        def key(field):
            found = re.search(rf"^    {field}: (.*)$", match.group(2), re.M)
            return found.group(1).strip() if found else ""
        needs = key("needs").strip("[]")
        jobs[match.group(1)] = {"name": key("name"), "if": key("if"), "text": match.group(2),
                                "needs": [need.strip() for need in needs.split(",") if need.strip()]}
    return jobs


def cpuFeatureCapNames():
    """The names of the engine's CPU feature caps, as ISOLINE_CPU_FEATURE_CAP takes them: the rows of
    CpuFeatureCapTable (src/isoline/execution/CpuFeatureCap.hpp)."""
    text = (SCRIPTS.parent / "src" / "isoline" / "execution" / "CpuFeatureCap.hpp").read_text(encoding="utf-8")
    names = re.findall(r'\{ CpuFeatureCap::\w+,\s*"([^"]+)"', text)
    if not names:
        raise AssertionError("CpuFeatureCap.hpp holds no CpuFeatureCapTable row")
    return names


def pullRequestTypes(name):
    """The pull_request types workflow @p name runs on."""
    text = (WORKFLOWS / name).read_text(encoding="utf-8")
    match = re.search(r"^  pull_request:\n(?:(?:    |  +#).*\n)*?    types: \[(.*)\]", text, re.M)
    return [kind.strip() for kind in match.group(1).split(",")] if match else []


def scheduleCrons(name):
    """The cron lines of workflow @p name's schedule trigger."""
    text = (WORKFLOWS / name).read_text(encoding="utf-8")
    match = re.search(r"^  schedule:\n((?:(?:    |  +#).*\n)*)", text, re.M)
    return re.findall(r"^    - cron: \"([^\"]+)\"", match.group(1), re.M) if match else []


def groupCondition(name):
    return f"contains(fromJSON(needs.plan.outputs.groups), '{name}')"


def shardsCondition(matrix, group=""):
    """The `if` of sharded configuration @p matrix's shard job: whenever the plan ran, so that a failed build fails
    it, unless the run is docs-only or every build tests itself; and, in a group, when the group is enabled."""
    sharded = f"contains(fromJSON(needs.plan.outputs.sharded), '{matrix}')"
    grouped = f" && {groupCondition(group)}" if group else ""
    return ("${{ !cancelled() && needs.plan.result == 'success' && needs.plan.outputs.docs_only != 'true' && "
            f"{sharded}{grouped} }}}}")


def verdictCondition(group=""):
    """The `if` of a sharded configuration's verdict: whenever the plan ran and the run is not docs-only (a required
    check's, which a skip would pass); in a group, whenever the plan succeeded and enabled it."""
    if group:
        return f"${{{{ !cancelled() && needs.plan.result == 'success' && {groupCondition(group)} }}}}"
    return "${{ !cancelled() && needs.plan.result != 'skipped' && needs.plan.outputs.docs_only != 'true' }}"


def groupedJobCondition(workflow, job, group):
    """The `if` of @p job of @p group in @p workflow: the group's condition alone, but for a grouped sharded
    configuration's shards and verdict, which run after a failed build too, to fail with it."""
    for matrix, wiring in ciPlan.BUILD_JOBS.items():
        if workflow == "build.yml" and wiring.group == group:
            if job == wiring.shards:
                return shardsCondition(matrix, group)
            if job == wiring.verdict:
                return verdictCondition(group)
    return groupCondition(group)


def docsOnly(changed, eventName="pull_request", event=None, ref="refs/pull/7/merge", dispatchLane=""):
    """Whether a run of @p eventName changing @p changed is docs-only (ci-plan.py, DOC_PATHS)."""
    event = pullRequest() if event is None else event
    return ciPlan.plan(eventName, ref, event, dispatchLane, changedFiles=changed)["docsOnly"]


SOURCE_ROOT = SCRIPTS.parent


class DocsOnlyTest(unittest.TestCase):
    """docs/ci.md, "A change to documentation alone": no build or test job, the documentation checks instead."""

    def test_aChangeToDocumentationAloneBuildsNothing(self):
        self.assertTrue(docsOnly(["docs/ci.md"]))
        self.assertTrue(docsOnly(["SECURITY.md", "docs/design/component-model-notes.md", "LICENSE"]))
        self.assertTrue(docsOnly(["docs/images/lanes.svg", "NOTICE"]))

    def test_anyOtherFileBuilds(self):
        self.assertFalse(docsOnly(["docs/ci.md", "scripts/ci-plan.py"]))
        self.assertFalse(docsOnly(["src/isoline/api/Store.hpp"]))
        self.assertFalse(docsOnly([".github/workflows/build.yml"]))

    def test_aDocumentATestReadsBuilds(self):
        # A compiled test or the configure reads it: only the build can check a change to it.
        for document in ("README.md", "docs/embedding.md", "docs/cache.md", "docs/conformance.md"):
            with self.subTest(document=document):
                self.assertIn(document, ciPlan.DOCS_READ_BY_TESTS)
                self.assertFalse(docsOnly([document]))
                self.assertFalse(docsOnly(["docs/ci.md", document]))

    def test_nothingChangedOrUnreadBuilds(self):
        self.assertFalse(docsOnly([]))
        self.assertFalse(docsOnly(None))

    def test_onlyAPullRequestOrAMergeGroupIsDocsOnly(self):
        group = mergeGroup()
        self.assertTrue(ciPlan.plan("merge_group", group["merge_group"]["head_ref"], group, "", [set()],
                                    changedFiles=["docs/ci.md"])["docsOnly"])
        self.assertFalse(docsOnly(["docs/ci.md"], "push", {}, MASTER))
        self.assertFalse(docsOnly(["docs/ci.md"], "workflow_dispatch", {}, "refs/heads/x", "quick"))
        self.assertFalse(docsOnly(["docs/ci.md"], "schedule", {}, MASTER))

    def test_aLabelOrAGroupAsksForTheBuild(self):
        self.assertFalse(docsOnly(["docs/ci.md"], event=pullRequest(labels=["ci:full"])))
        self.assertFalse(docsOnly(["docs/ci.md"], event=pullRequest(labels=["ci:tsan"])))

    def test_theOutputSaysSo(self):
        text = ciPlan.outputs(ciPlan.plan("pull_request", "refs/pull/7/merge", pullRequest(), "",
                                          changedFiles=["docs/ci.md"]))
        self.assertIn("docs_only=true\n", text)
        self.assertIn("docs_only=false\n", ciPlan.outputs(ciPlan.plan("push", MASTER, {}, "")))

    def test_everyDocumentTheSourcesNameIsReadByTests(self):
        # Conservative: a document a compiled test, a script a test runs, or the configure names outside a comment
        # counts as read, so a change to it builds. A new one fails here until DOCS_READ_BY_TESTS lists it.
        self.assertEqual(sorted(ciPlan.documentsNamedBySources(SOURCE_ROOT)),
                         sorted({*ciPlan.DOCS_READ_BY_TESTS, *ciPlan.DOCS_NAMED_NOT_READ}))
        self.assertFalse(set(ciPlan.DOCS_READ_BY_TESTS) & set(ciPlan.DOCS_NAMED_NOT_READ))

    def test_theDocumentationChecksAreScriptsOfTheTree(self):
        # What the doc-checks job runs on a docs-only change, each a script over the source tree alone.
        self.assertTrue(ciPlan.DOC_CHECKS)
        for check in ciPlan.DOC_CHECKS:
            with self.subTest(check=check):
                self.assertTrue((SOURCE_ROOT / check[0]).is_file())

    def test_aFailedDocumentationCheckFailsTheJob(self):
        class Done:
            def __init__(self, code):
                self.returncode = code
        codes = iter([0, 3, *([0] * len(ciPlan.DOC_CHECKS))])
        calls = []

        def run(command, cwd):
            calls.append(command)
            return Done(next(codes))
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(ciPlan.runDocChecks(SOURCE_ROOT, run), 1)
        self.assertEqual(len(calls), len(ciPlan.DOC_CHECKS))
        self.assertEqual(calls[0][1:], ["-I", *ciPlan.DOC_CHECKS[0]])


REPOSITORY = "contour-terminal/isoline"


def isWslLauncher(program, platform=os.name, paths=os.path, systemRoot=None):
    """Whether @p program is Windows' own bash.exe, the WSL launcher, and not a shell: it lives in the system
    directory or among the app execution aliases (WindowsApps), and on a machine without a distribution it only
    prints that none is installed. @p platform, @p paths and @p systemRoot are the host's (os.name, os.path and
    %SYSTEMROOT%) unless a test names Windows' on another host."""
    if platform != "nt":
        return False
    directory = paths.normcase(paths.dirname(paths.abspath(program)))
    root = paths.normcase(systemRoot or os.environ.get("SYSTEMROOT", r"C:\Windows"))
    return paths.basename(directory) == "windowsapps" or directory.startswith(paths.join(root, ""))


def findBash():
    """The full path of the first bash on PATH that is a shell (Git for Windows' on Windows), or None. Named by its
    full path when run: a bare "bash" would be found by CreateProcess in the system directory before PATH, which is
    the WSL launcher."""
    for directory in os.get_exec_path():
        program = shutil.which("bash", path=directory)
        if program and not isWslLauncher(program):
            return program
    return None


BASH = findBash()


def runHook(environment):
    """Runs the image's job-started hook's rule under @p environment, its `stop` replaced: sourced, never run, since
    the installed hook's stop ends every process of its user."""
    script = 'source "$1"; stop() { echo STOPPED; exit 1; }; main'
    return subprocess.run([BASH, "-c", script, "hook", str(RUNNER_IMAGE / "job-started.sh")], env=environment,
                          capture_output=True, text=True)
RUNNER_IMAGE = SCRIPTS.parent / ".github" / "runner" / "image"


def sameRepositoryPullRequest(head=REPOSITORY, labels=()):
    """A pull_request event's payload whose head is a branch of @p head."""
    event = pullRequest(labels=labels)
    event["pull_request"]["head"] = {"repo": {"full_name": head} if head else None}
    return event


def runnersOf(eventName, ref, event, switch="on", lane="", storeSave=None, macos=None):
    """The plan's runner choices for a run: {selfHosted, runners, matrices}. @p switch is every kind's switch, unless
    @p macos names the Mac's apart."""
    switches = {platform.switch: switch for platform in ciPlan.PLATFORMS.values()}
    if macos is not None:
        switches[ciPlan.PLATFORMS["macos"].switch] = macos
    result = ciPlan.plan(eventName, ref, event, lane, [set()] if eventName == "merge_group" else None,
                         repository=REPOSITORY, selfHostedSwitch=switch, switches=switches)
    return result


def runsOnOf(result, job):
    """Every runs-on of sharded job @p job's shard rows in @p result."""
    return [row["runner"] for row in result["matrices"][job]["include"]]


class SelfHostedTest(unittest.TestCase):
    """docs/ci.md, "Self-hosted runners": trusted runs alone, behind the kill switch, and fork pull requests never."""

    def test_aTrustedRunTakesOurRunnersWhenTheSwitchIsOn(self):
        # The schedule is trusted too, but its lane, the nightly one, leaves ours alone (HOSTED_LANES).
        trusted = [("workflow_dispatch", "refs/heads/ci/x", {}), ("push", MASTER, {}),
                   ("push", "refs/heads/train/b", {}), ("merge_group", mergeGroup()["merge_group"]["head_ref"],
                                                         mergeGroup()),
                   ("pull_request", "refs/pull/7/merge", sameRepositoryPullRequest())]
        for eventName, ref, event in trusted:
            with self.subTest(event=eventName, ref=ref):
                result = runnersOf(eventName, ref, event, lane="quick")
                self.assertTrue(result["selfHosted"])
                for job in ciPlan.RUNNER_JOBS:
                    self.assertEqual(result["runners"][job], ciPlan.SELF_HOSTED_RUNNER)

    def test_aForksPullRequestNeverDoes(self):
        for event in (sameRepositoryPullRequest("someone/isoline"), sameRepositoryPullRequest(None), pullRequest()):
            with self.subTest(event=event):
                result = runnersOf("pull_request", "refs/pull/7/merge", event)
                self.assertFalse(result["selfHosted"])
                self.assertEqual(result["runners"], ciPlan.RUNNER_JOBS)
                self.assertNotIn(ciPlan.SELF_HOSTED_RUNNER, runsOnOf(result, "asan"))

    def test_untrustedEventsAndRefsNeverDo(self):
        for eventName, ref in (("push", "refs/heads/feature/x"), ("push", "refs/tags/bench-arm64/x"),
                               ("pull_request_target", "refs/heads/master"), ("issue_comment", MASTER), ("", "")):
            with self.subTest(event=eventName, ref=ref):
                self.assertFalse(runnersOf(eventName, ref, {})["selfHosted"])

    def test_theKillSwitchSendsEveryJobToHostedRunners(self):
        for switch in ("off", "", "On", "yes"):
            with self.subTest(switch=switch):
                result = runnersOf("push", MASTER, {}, switch=switch)
                self.assertFalse(result["selfHosted"])
                self.assertEqual(result["runners"], ciPlan.RUNNER_JOBS)
                for job in ciPlan.MATRICES:
                    self.assertEqual(result["matrices"][job]["include"],
                                     ciPlan.MATRICES[job][ciPlan.JOBS_LANE[result["lane"]]])
        self.assertTrue(any("ISOLINE_SELF_HOSTED" in warning for warning in runnersOf("push", MASTER, {}, "yes")
                            ["warnings"]))

    def test_ourRowsReplaceTheHostedX64RowsAndKeepTheRest(self):
        for lane in ("quick", "full"):
            with self.subTest(lane=lane):
                result = runnersOf("workflow_dispatch", "refs/heads/ci/x", {}, lane=lane)
                for job, lanes in ciPlan.MATRICES.items():
                    rows = result["matrices"][job]["include"]
                    ours = ciPlan.SELF_HOSTED_MATRICES.get(job, {}).get(lane)
                    if ours is None:
                        self.assertEqual(rows, lanes[lane])
                        continue
                    self.assertEqual(rows, ours)
                    # Every build the hosted lane tests is still tested, on our runners or on the hosted ones.
                    self.assertEqual({row["build"] for row in rows}, {row["build"] for row in lanes[lane]})

    def test_eachKindHasASwitchOfItsOwn(self):
        # A Mac that is off sends the macOS rows back to hosted runners and nothing else; the Mac alone on leaves the
        # Linux jobs and the plan's runners hosted.
        dispatch = ("workflow_dispatch", "refs/heads/ci/x", {})
        linuxOnly = runnersOf(*dispatch, lane="quick", macos="off")
        self.assertEqual(linuxOnly["matrices"]["macos"]["include"], ciPlan.MATRICES["macos"]["quick"])
        self.assertEqual(linuxOnly["matrices"]["asan"]["include"], ciPlan.SELF_HOSTED_MATRICES["asan"]["quick"])
        macOnly = runnersOf(*dispatch, switch="off", lane="quick", macos="on")
        self.assertEqual(macOnly["matrices"]["macos"]["include"], ciPlan.SELF_HOSTED_MATRICES["macos"]["quick"])
        self.assertEqual(macOnly["matrices"]["asan"]["include"], ciPlan.MATRICES["asan"]["quick"])
        self.assertEqual(macOnly["runners"], ciPlan.RUNNER_JOBS)
        self.assertFalse(macOnly["selfHosted"])
        # Never a fork's, whatever the switches say.
        fork = runnersOf("pull_request", "refs/pull/7/merge", sameRepositoryPullRequest("someone/isoline"))
        self.assertEqual(fork["matrices"]["macos"]["include"], ciPlan.MATRICES["macos"][ciPlan.JOBS_LANE[fork["lane"]]])
        # Each switch's value is checked.
        self.assertTrue(any(ciPlan.PLATFORMS["macos"].switch in warning
                            for warning in runnersOf(*dispatch, macos="yes")["warnings"]))

    def test_everyKindIsRoutedByData(self):
        self.assertEqual(set(ciPlan.MATRIX_PLATFORMS), set(ciPlan.SELF_HOSTED_MATRICES))
        self.assertEqual(len({platform.switch for platform in ciPlan.PLATFORMS.values()}), len(ciPlan.PLATFORMS))
        for job, kind in ciPlan.MATRIX_PLATFORMS.items():
            for lane, rows in ciPlan.SELF_HOSTED_MATRICES[job].items():
                with self.subTest(job=job, lane=lane):
                    self.assertIn(ciPlan.PLATFORMS[kind].labels, [row["runner"] for row in rows])
        # The plan job reads every switch.
        plan = workflowJobs("build.yml")["plan"]["text"]
        for platform in ciPlan.PLATFORMS.values():
            with self.subTest(switch=platform.switch):
                self.assertIn(f"{platform.switch}: ${{{{ vars.{platform.switch} }}}}", plan)

    def test_ourRowsAreTheirHostedBuildsWithOurRunner(self):
        # The same configuration, compiler and test selection: only the runner, the shards, ctest's parallelism and
        # where the tests run differ. A row of ours tests in its build's job, so it is that build's one shard.
        for job, lanes in ciPlan.SELF_HOSTED_MATRICES.items():
            for lane, rows in lanes.items():
                hosted = {row["build"]: row for row in ciPlan.MATRICES[job][lane]}
                for row in rows:
                    with self.subTest(job=job, lane=lane, build=row["build"]):
                        twin = hosted[row["build"]]
                        if row["runner"] == ciPlan.PLATFORMS[ciPlan.MATRIX_PLATFORMS[job]].labels:
                            self.assertIsInstance(twin["runner"], str)
                            self.assertGreater(int(row["parallel"]), 1)
                            self.assertTrue(row["testsInBuild"])
                            self.assertEqual((row["shard"], row["shards"]), (1, 1))
                        else:
                            self.assertNotIn("testsInBuild", row)
                            self.assertNotIn("cpuFeatureCap", row)
                        differ = {"runner", "parallel", "testsInBuild", "cpuFeatureCap", *ciPlan.SHARD_FIELDS}
                        self.assertEqual({k: v for k, v in row.items() if k not in differ},
                                         {k: v for k, v in twin.items() if k not in differ})
                self.assertTrue(rows)

    def test_ourRowsOfARequiredCheckTestTheHostedRunnersCpu(self):
        # Issue #178: our x86-64 machines have AVX-512 (the desktop's Zen 5) where the hosted runners have AVX2. Every
        # row of ours on Linux, a required check's or the gcc group's, caps the engine's CPU features at the hosted
        # runners' AVX2, so that it tests the AVX2 tiers a hosted run would, before the merge. The Mac is arm64, where the cap's x86
        # tiers mean nothing: its rows, like the hosted ones, stay uncapped.
        linuxCap = ciPlan.PLATFORMS["linux"].cpuFeatureCap
        self.assertEqual(linuxCap, "avx2")
        self.assertIn(linuxCap, cpuFeatureCapNames())
        self.assertIsNone(ciPlan.PLATFORMS["macos"].cpuFeatureCap)
        self.assertLessEqual({"asan", "gcc"}, set(ciPlan.SELF_HOSTED_MATRICES))
        for job, lanes in ciPlan.SELF_HOSTED_MATRICES.items():
            platform = ciPlan.PLATFORMS[ciPlan.MATRIX_PLATFORMS[job]]
            for lane, rows in lanes.items():
                for row in rows:
                    with self.subTest(job=job, lane=lane, build=row["build"]):
                        if row["runner"] == platform.labels and platform.cpuFeatureCap:
                            self.assertIn(ciPlan.BUILD_JOBS[job].group, ("", "gcc"))
                            self.assertEqual(row["cpuFeatureCap"], platform.cpuFeatureCap)
                        else:
                            self.assertNotIn("cpuFeatureCap", row)
        for job, lanes in ciPlan.MATRICES.items():
            for lane, rows in lanes.items():
                with self.subTest(job=job, lane=lane, hosted=True):
                    self.assertFalse([row for row in rows if "cpuFeatureCap" in row])
        # In a trusted run with the switch on, the plan hands the build jobs our capped rows.
        values = dict(line.split("=", 1) for line in ciPlan.outputs(
            runnersOf("workflow_dispatch", "refs/heads/ci/x", {}, lane="quick")).splitlines())
        for job in ("asan", "gcc"):
            with self.subTest(job=job, output=f"{job}_build_matrix"):
                builds = json.loads(values[f"{job}_build_matrix"])["include"]
                self.assertEqual([row["cpuFeatureCap"] for row in builds], [linuxCap])

    def test_theJobsPassTheRowsCapToTheTestsAndNoOtherJobCaps(self):
        # The build job of a row of ours runs its tests (testsInBuild), the shard job a sharded row's: each takes the
        # row's cap into its environment for every step, the build's own tools included, so that a tool and a test
        # of one job agree on the CPU. A row without one (a hosted row) sets the variable empty: uncapped.
        jobs = workflowJobs("build.yml")
        capped = set()
        for wiring in [wiring for key, wiring in ciPlan.BUILD_JOBS.items()
                       if key in ciPlan.SELF_HOSTED_MATRICES
                       and ciPlan.PLATFORMS[ciPlan.MATRIX_PLATFORMS[key]].cpuFeatureCap]:
            for job in (wiring.build, wiring.shards):
                capped.add(job)
                with self.subTest(job=job):
                    header = jobs[job]["text"].split("\n    steps:\n")[0] + "\n"
                    self.assertRegex(header, r"\n    env:\n(?:      .*\n)*      ISOLINE_CPU_FEATURE_CAP: "
                                             r"\$\{\{ matrix\.cpuFeatureCap \}\}\n")
        # Nowhere else: the AVX-512 tiers' job (linux-avx512-sde) and every other stay uncapped.
        for job, fields in jobs.items():
            if job not in capped:
                with self.subTest(job=job):
                    self.assertNotIn("ISOLINE_CPU_FEATURE_CAP", fields["text"])
        # And in no other workflow but fuzz.yml, whose dispatched campaigns force a tier (test_aFuzzCampaignCapsTheCpuByItsCapInputAlone).
        for workflow in sorted(WORKFLOWS.glob("*.yml")):
            if workflow.name not in ("build.yml", "fuzz.yml"):
                with self.subTest(workflow=workflow.name):
                    self.assertNotIn("ISOLINE_CPU_FEATURE_CAP", workflow.read_text(encoding="utf-8"))
        self.assertIn("linux-avx512-sde", jobs)

    def test_aFuzzCampaignCapsTheCpuByItsCapInputAlone(self):
        # fuzz.yml's dispatch takes a cap (P5b D21, D27: hours per x86-64 tier): none, or a row of CpuFeatureCapTable,
        # every row offered so that the choice cannot drift from the table. The job sets ISOLINE_CPU_FEATURE_CAP from
        # that input alone, empty for none and for every other trigger, and no other line of it sets the variable.
        text = (WORKFLOWS / "fuzz.yml").read_text(encoding="utf-8")
        dispatch = text.split("\n  workflow_dispatch:\n", 1)[1].split("\npermissions:", 1)[0]
        cap = re.search(r"\n      cap:\n((?:        .*\n)+)", dispatch)
        self.assertIsNotNone(cap, "fuzz.yml's dispatch has no cap input")
        options = re.search(r"\n        options: \[(.*)\]\n", "\n" + cap.group(1))
        self.assertEqual([option.strip() for option in options.group(1).split(",")], ["none", *cpuFeatureCapNames()])
        self.assertIn("\n        default: none\n", "\n" + cap.group(1))
        setters = [line.strip() for line in text.splitlines()
                   if "ISOLINE_CPU_FEATURE_CAP" in line and not line.strip().startswith("#")
                   and re.match(r"\s*ISOLINE_CPU_FEATURE_CAP\s*[:=]", line)]
        self.assertEqual(setters, ["ISOLINE_CPU_FEATURE_CAP: ${{ inputs.cap != 'none' && inputs.cap || '' }}"])
        header = workflowJobs("fuzz.yml")["fuzz"]["text"].split("\n    steps:\n")[0] + "\n"
        self.assertRegex(header, r"\n    env:\n(?:      .*\n)*      ISOLINE_CPU_FEATURE_CAP: ")
        # Before it fuzzes, the job checks the cap against the runner's CPU, and keeps what it found.
        self.assertIn("isoline-fuzz-cpu", text)
        self.assertIn("out/fuzz/cpu.txt", text)

    def test_aRunThatSavesAStoreKeepsTheShardedJobsHosted(self):
        # The stores in the Actions cache are what a hosted run (a fork's, or any with the switch off) compiles
        # from, master's runs alone refresh them, and our runners save none: those runs keep the hosted rows.
        for eventName in ("push", "schedule"):
            with self.subTest(event=eventName):
                result = runnersOf(eventName, MASTER, {}, lane="quick")
                if eventName == "push":  # The schedule's lane takes none of ours at all (HOSTED_LANES).
                    self.assertTrue(result["selfHosted"])
                    self.assertEqual(result["runners"], {job: ciPlan.SELF_HOSTED_RUNNER for job in ciPlan.RUNNER_JOBS})
                for job, lanes in ciPlan.MATRICES.items():
                    self.assertEqual(result["matrices"][job]["include"], lanes[ciPlan.JOBS_LANE[result["lane"]]])

    def test_aBuildThatTestsItselfHasNoShardJob(self):
        text = ciPlan.outputs(runnersOf("workflow_dispatch", "refs/heads/ci/x", {}, lane="quick"))
        values = dict(line.split("=", 1) for line in text.splitlines())
        self.assertEqual(json.loads(values["sharded"]), ["msvc", "coverage"])
        self.assertEqual(json.loads(values["asan_matrix"]), {"include": []})
        builds = json.loads(values["gcc_build_matrix"])["include"]
        self.assertEqual([(row["runner"], row["testsInBuild"]) for row in builds],
                         [(ciPlan.PLATFORMS["linux-gcc14"].labels, True)])
        full = dict(line.split("=", 1) for line in ciPlan.outputs(
            runnersOf("workflow_dispatch", "refs/heads/ci/x", {}, lane="full")).splitlines())
        self.assertIn("asan", json.loads(full["sharded"]))
        self.assertTrue(all(row["arch"] == "arm64" for row in json.loads(full["asan_matrix"])["include"]))
        hosted = dict(line.split("=", 1) for line in ciPlan.outputs(runnersOf("push", MASTER, {}, "off")).splitlines())
        self.assertEqual(json.loads(hosted["sharded"]), list(ciPlan.MATRICES))

    def test_theLightJobsRunHostedInEveryRun(self):
        # Issue #214: on our one desktop runner the plan and the vendor check queued for hours behind the ASan builds,
        # and every run with them. The light jobs name the hosted runner themselves, whatever the plan or the switch.
        jobs = workflowJobs("build.yml")
        self.assertEqual(ciPlan.LIGHT_RUNNER, "ubuntu-24.04")
        for job in ciPlan.HOSTED_JOBS:
            with self.subTest(job=job):
                self.assertNotIn(job, ciPlan.RUNNER_JOBS)
                self.assertIn(f"    runs-on: {ciPlan.LIGHT_RUNNER}\n", jobs[job]["text"])
        self.assertTrue(set(ciPlan.PLANLESS_JOBS) <= set(ciPlan.HOSTED_JOBS))
        result = runnersOf("push", MASTER, {})
        self.assertTrue(result["selfHosted"])
        self.assertFalse(set(result["runners"]) & set(ciPlan.HOSTED_JOBS))

    def test_theRunnersOutputIsOneJsonObject(self):
        text = ciPlan.outputs(runnersOf("push", MASTER, {}))
        values = dict(line.split("=", 1) for line in text.splitlines())
        self.assertEqual(json.loads(values["runners"]), {job: ciPlan.SELF_HOSTED_RUNNER for job in ciPlan.RUNNER_JOBS})
        self.assertEqual(values["self_hosted"], "true")

    def test_theNightlyLaneLeavesOurMachinesAlone(self):
        # The owner's decision of 2026-12-16: whoever starts it, and with every switch on, the nightly lane's jobs run
        # hosted, where the full lane of the same dispatch takes ours.
        switches = {platform.switch: ciPlan.SELF_HOSTED_ON for platform in ciPlan.PLATFORMS.values()}

        def planOf(eventName, lane, ref):
            return ciPlan.plan(eventName, ref, {}, lane, repository="contour-terminal/isoline",
                               selfHostedSwitch=ciPlan.SELF_HOSTED_ON, switches=switches)

        for eventName in ("schedule", "workflow_dispatch"):
            for ref in (ciPlan.DEFAULT_BRANCH_REF, "refs/heads/train/x"):
                with self.subTest(event=eventName, ref=ref):
                    result = planOf(eventName, "nightly", ref)
                    self.assertFalse(result["selfHosted"])
                    self.assertEqual(result["runners"], ciPlan.RUNNER_JOBS)
                    self.assertFalse([row for matrix in result["matrices"].values() for row in matrix["include"]
                                      if "self-hosted" in row["runner"]])
        self.assertTrue(planOf("workflow_dispatch", "full", "refs/heads/train/x")["selfHosted"])

    def test_everyRoutedJobTakesItsRunnerFromThePlan(self):
        jobs = workflowJobs("build.yml")
        for job in ciPlan.RUNNER_JOBS:
            with self.subTest(job=job):
                self.assertIn("plan", jobs[job]["needs"])
                self.assertIn(f"    runs-on: ${{{{ fromJSON(needs.plan.outputs.runners || '{{}}')['{job}'] || "
                              f"'{ciPlan.RUNNER_JOBS[job]}' }}}}\n", jobs[job]["text"])
        # In a trusted run with the switch on, a quick run's every Linux job but the light ones (HOSTED_JOBS) runs on
        # ours: GitHub's hosted runners have stopped starting jobs for hours at a time (2026-12-10). Windows and macOS
        # have no runner of ours.
        for job, fields in jobs.items():
            if fields["if"] == ciPlan.SCHEDULE_ONLY:
                continue
            linux = "windows" not in job and "macos" not in job
            if linux and "plan" not in fields["needs"] and job not in ciPlan.PLANLESS_JOBS:
                with self.subTest(job=job):
                    self.fail(f"{job} needs no plan, and is not in PLANLESS_JOBS")
            quick = "outputs.groups" not in fields["if"] and "lane == 'full'" not in fields["if"]
            publishing = "outputs.publish == 'true'" in fields["if"]
            if linux and quick and not publishing and job not in ciPlan.HOSTED_JOBS:
                with self.subTest(job=job):
                    self.assertTrue(job in ciPlan.RUNNER_JOBS or "matrix.runner" in fields["text"].split("\n    steps:")[0],
                                    f"{job} runs in the quick lane on a runner the plan does not choose")
        for wiring in [wiring for key, wiring in ciPlan.BUILD_JOBS.items() if key in ciPlan.SELF_HOSTED_MATRICES]:
            for job in (wiring.build, wiring.shards):
                with self.subTest(job=job):
                    self.assertIn("    runs-on: ${{ matrix.runner }}\n", jobs[job]["text"])
            self.assertIn("parallel: ${{ matrix.parallel }}", jobs[wiring.shards]["text"])
        # A job that names a runner of ours directly would bypass the trust rule and the kill switch.
        for job, fields in jobs.items():
            with self.subTest(job=job):
                self.assertNotIn("self-hosted", fields["text"])

    def test_theImagesHookTrustsWhatThePlanTrusts(self):
        # The runner image refuses an untrusted job itself (a fork's workflow could name our labels): its rule is
        # the plan's, event by event.
        hook = (RUNNER_IMAGE / "job-started.sh").read_text(encoding="utf-8")
        cases = set(re.findall(r"^    ([a-z_| ]+)\)", hook, re.M))
        events = {event.strip() for case in cases for event in case.split("|")}
        self.assertEqual(events, set(ciPlan.TRUST_RULES))
        for pattern in ciPlan.TRUSTED_PUSH_REFS:
            self.assertIn(pattern, hook)
        self.assertIn('[ "$head" = "$GITHUB_REPOSITORY" ]', hook)
        # Every runner image installs it and names it to the runner.
        for containerfile in RUNNER_IMAGE.glob("Containerfile*"):
            with self.subTest(image=containerfile.name):
                self.assertIn("ACTIONS_RUNNER_HOOK_JOB_STARTED=/usr/local/libexec/isoline-runner/job-started.sh",
                              containerfile.read_text(encoding="utf-8"))

    def test_theMacsHookIsTheImages(self):
        # The Mac's install script writes the hook itself (no image there): the same rule, line for line, but jq's
        # absolute path.
        def rule(text):
            lines = text.splitlines()
            return [line.replace("/usr/bin/jq", "jq") for line in lines[lines.index("set -euo pipefail"):]]
        image = (RUNNER_IMAGE / "job-started.sh").read_text(encoding="utf-8")
        script = (RUNNER_IMAGE.parent / "macos" / "install.sh").read_text(encoding="utf-8")
        hook = script[script.index("<<'HOOK'\n") + len("<<'HOOK'\n"):script.index("\nHOOK\n")]
        self.assertEqual(rule(hook), rule(image))

    def test_theHooksBashIsNotTheWslLauncher(self):
        # On Windows a bare "bash" is System32's WSL launcher (CreateProcess searches the system directory before
        # PATH), which without a distribution only says so: the hook runs under Git for Windows' bash, by full path.
        def launcher(program):
            return isWslLauncher(program, "nt", ntpath, r"C:\Windows")
        self.assertTrue(launcher(r"C:\Windows\System32\bash.exe"))
        self.assertTrue(launcher(r"c:\windows\system32\BASH.EXE"))
        self.assertTrue(launcher(r"C:\Users\runner\AppData\Local\Microsoft\WindowsApps\bash.exe"))
        self.assertFalse(launcher(r"C:\Program Files\Git\bin\bash.exe"))
        self.assertFalse(launcher(r"C:\Program Files\Git\usr\bin\bash.exe"))
        self.assertFalse(launcher(r"C:\WindowsTools\bash.exe"))
        self.assertFalse(isWslLauncher("/usr/bin/bash", "posix", posixpath))
        if BASH is not None:
            self.assertFalse(isWslLauncher(BASH))
            self.assertTrue(os.path.isabs(BASH))

    @unittest.skipUnless(BASH and shutil.which("jq"), "the hook needs bash (not the WSL launcher) and jq")
    def test_theImagesHookRefusesWhatThePlanRefuses(self):
        cases = [("push", MASTER, {}), ("push", "refs/heads/train/b", {}), ("push", "refs/heads/feature/x", {}),
                 ("schedule", MASTER, {}), ("workflow_dispatch", "refs/heads/x", {}), ("merge_group", MASTER, {}),
                 ("pull_request", "refs/pull/7/merge", sameRepositoryPullRequest()),
                 ("pull_request", "refs/pull/7/merge", sameRepositoryPullRequest("someone/isoline")),
                 ("pull_request", "refs/pull/7/merge", sameRepositoryPullRequest(None)),
                 ("pull_request_target", "refs/heads/master", sameRepositoryPullRequest()),
                 ("issue_comment", MASTER, {})]
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory) / "event.json"
            for eventName, ref, event in cases:
                with self.subTest(event=eventName, ref=ref, payload=event):
                    path.write_text(json.dumps(event), encoding="utf-8")
                    environment = {"PATH": os.environ.get("PATH", ""), "GITHUB_REPOSITORY": REPOSITORY,
                                   "GITHUB_EVENT_NAME": eventName, "GITHUB_REF": ref, "GITHUB_EVENT_PATH": str(path)}
                    ran = runHook(environment)
                    trusted = ciPlan.trustedRun(eventName, ref, event, REPOSITORY)
                    self.assertEqual(ran.returncode == 0, trusted, ran.stdout + ran.stderr)
                    # A refusal ends the runner: a failed hook alone would let `if: always()` steps and pre: run.
                    self.assertEqual("STOPPED" in ran.stdout, not trusted, ran.stdout + ran.stderr)
            # An event it cannot read is refused.
            ran = runHook({"PATH": os.environ.get("PATH", ""), "GITHUB_EVENT_NAME": "push"})
            self.assertNotEqual(ran.returncode, 0)
            self.assertIn("STOPPED", ran.stdout)

    def test_theImagesHookKillsTheRunnerWhenItRefuses(self):
        # The refusal's stop is SIGKILL to every process the runner's user may signal, which no step can catch; and
        # only from the installed path, so that running the repository's copy kills nothing of the one running it.
        hook = (RUNNER_IMAGE / "job-started.sh").read_text(encoding="utf-8")
        stop = hook[hook.index("stop() {"):hook.index("\n}\n", hook.index("stop() {"))]
        self.assertIn("kill -KILL -1", stop)
        self.assertIn('= "$INSTALLED" ]', stop)
        self.assertIn("readonly INSTALLED=/usr/local/libexec/isoline-runner/job-started.sh", hook)
        containerfiles = sorted(RUNNER_IMAGE.glob("Containerfile*"))
        self.assertTrue(containerfiles)
        for containerfile in containerfiles:
            with self.subTest(image=containerfile.name):
                self.assertIn('COPY --chmod=0755 job-started.sh /usr/local/libexec/isoline-runner/job-started.sh',
                              containerfile.read_text(encoding="utf-8"))
        refuse = hook[hook.index("refuse() {"):hook.index("\n}\n", hook.index("refuse() {"))]
        self.assertIn("stop", refuse)
        self.assertTrue(hook.rstrip().endswith('if [ "${BASH_SOURCE[0]}" = "$0" ]; then main; fi'))


class WorkflowsTest(unittest.TestCase):
    """The workflows gate each group's jobs on it, keep the required checks out of every group, and skip drafts."""

    def test_eachGroupsJobsAreGatedOnItAndNoOtherJobIs(self):
        owners = {(group.workflow, job): group.name for group in ciPlan.GROUPS for job in group.jobs}
        for workflow in sorted({group.workflow for group in ciPlan.GROUPS}):
            for job, fields in workflowJobs(workflow).items():
                with self.subTest(workflow=workflow, job=job):
                    named = re.findall(r"needs\.plan\.outputs\.groups\), '([^']+)'", fields["if"])
                    owner = owners.pop((workflow, job), None)
                    self.assertEqual(named, [owner] if owner else [])
                    if owner:
                        self.assertEqual(fields["if"], groupedJobCondition(workflow, job, owner))
        self.assertEqual(owners, {}, "a group names a job its workflow lacks")

    def test_everyGroupIsReachedByItsWorkflowsSchedule(self):
        # The nightly lane runs every group but the deferred ones, the nightly-tier ones, which no pull request runs
        # unless labelled, above all: each group's workflow must have a schedule, whose runs take the nightly lane.
        self.assertEqual(ciPlan.EVENT_LANES["schedule"], "nightly")
        self.assertEqual(set(ciPlan.LANE_TIERS["nightly"]), set(ciPlan.TIERS) - {ciPlan.DEFERRED_TIER})
        for workflow in sorted({group.workflow for group in ciPlan.GROUPS}):
            with self.subTest(workflow=workflow):
                self.assertTrue(scheduleCrons(workflow), f"{workflow} has no schedule: its groups never run nightly")
                # And its groups come from ci-plan.py's plan, whose schedule rule is the nightly lane.
                self.assertIn("python3 -I scripts/ci-plan.py", (WORKFLOWS / workflow).read_text(encoding="utf-8"))

    def test_noRequiredCheckIsInAGroup(self):
        jobs = workflowJobs("build.yml")
        grouped = {job for group in ciPlan.GROUPS if group.workflow == "build.yml" for job in group.jobs}
        required = [job for job, fields in jobs.items() if fields["name"] in ciPlan.REQUIRED_CHECKS]
        self.assertEqual(sorted(jobs[job]["name"] for job in required), sorted(ciPlan.REQUIRED_CHECKS))
        # A required check's job, and every job its verdict needs, transitively.
        pending, behind = list(required), set()
        while pending:
            job = pending.pop()
            if job not in behind:
                behind.add(job)
                pending += jobs[job]["needs"]
        for job in sorted(behind):
            with self.subTest(job=job):
                self.assertNotIn(job, grouped)
                self.assertNotIn("outputs.groups", jobs[job]["if"])

    def test_eachConfigurationIsBuiltOnceAndItsShardsTestThatBuild(self):
        # docs/ci.md, "Build once, test in shards": the build job takes the plan's build rows and saves the tree;
        # the shards take the plan's shard rows, restore the tree and compile nothing; a failed build fails them
        # (they run whenever the plan did, and find no tree) and the verdict, which needs both.
        jobs = workflowJobs("build.yml")
        for matrix, wiring in ciPlan.BUILD_JOBS.items():
            build, shards, verdict = jobs[wiring.build], jobs[wiring.shards], jobs[wiring.verdict]
            with self.subTest(matrix=matrix):
                self.assertIn(f"fromJSON(needs.plan.outputs.{matrix}_build_matrix)", build["text"])
                self.assertIn("uses: ./.github/actions/build-tree\n        with:\n          step: save\n",
                              build["text"])
                self.assertIn("name: build-tree-${{ matrix.build }}", build["text"])
                self.assertIn(f"fromJSON(needs.plan.outputs.{matrix}_matrix)", shards["text"])
                self.assertEqual(shards["needs"], ["plan", wiring.build])
                sharded = f"contains(fromJSON(needs.plan.outputs.sharded), '{matrix}')"
                self.assertEqual(shards["if"], shardsCondition(matrix, wiring.group))
                self.assertEqual(verdict["if"], verdictCondition(wiring.group))
                self.assertEqual(build["if"], groupCondition(wiring.group) if wiring.group
                                 else "needs.plan.outputs.docs_only != 'true'")
                # No shard job when every build tests itself (ci-plan.py, ours()): the verdict takes its skip then. A
                # plan that failed left no output: the verdict says so by failing, not by a fromJSON error.
                orEmpty = sharded.replace("outputs.sharded)", "outputs.sharded || '[]')")
                self.assertIn(f"SHARDED: ${{{{ {orEmpty} }}}}", verdict["text"])
                self.assertIn('{ test "$SHARDED" = false && test "$SHARDS" = skipped; }', verdict["text"])
                self.assertIn("uses: ./.github/actions/build-tree\n        with:\n          step: restore\n",
                              shards["text"])
                self.assertIn("name: build-tree-${{ matrix.build }}", shards["text"])
                self.assertIn("uses: ./.github/actions/ctest-shard", shards["text"])
                self.assertNotIn("cmake --build", shards["text"])
                self.assertNotIn("step: finish", shards["text"])
                # A configuration with a compile cache starts it empty in the shards, for the targets tests build;
                # one without (coverage: Pace caches no coverage build) starts none.
                if any(row.get("pace") for lanes in ciPlan.MATRICES[matrix].values() for row in lanes):
                    self.assertIn("restore: false", shards["text"])
                else:
                    self.assertNotIn("uses: ./.github/actions/pace", shards["text"])
                # A grouped configuration's verdict is no required check: a skipped one reports "skipped".
                self.assertEqual(verdict["name"] in ciPlan.REQUIRED_CHECKS, not wiring.group)
                self.assertLessEqual({wiring.build, wiring.shards}, set(verdict["needs"]))
                for job in (wiring.build, wiring.shards):
                    self.assertIn(f"${{{{ needs.{job}.result }}}}", verdict["text"])
                if matrix in ciPlan.SELF_HOSTED_MATRICES:
                    # A build that tests itself runs the shard action in its own job and uploads no tree.
                    self.assertIn("      - name: Test\n        if: matrix.testsInBuild\n"
                                  "        uses: ./.github/actions/ctest-shard\n", build["text"])
                    self.assertIn("      - name: Save the build tree\n        if: ${{ !matrix.testsInBuild }}\n",
                                  build["text"])

    def test_aFailedCoverageTestHidesNoReport(self):
        # docs/ci.md, "Build once, test in shards": the shard hands its profile on, the report is written, and the
        # verdict is red by its last step.
        def steps(job):
            return re.split(r"\n      - (?:name: )?", workflowJobs("build.yml")[job]["text"])[1:]
        shard = {step.split("\n", 1)[0]: step for step in steps("linux-clang-coverage-shard")}
        for name in ("Merge the profiles", "Upload the profile"):
            with self.subTest(step=name):
                self.assertIn("\n        if: ${{ !cancelled() }}\n", shard[name])
        report = steps("linux-clang-coverage")
        self.assertTrue(report[-1].startswith("Check that the build and every shard passed\n"
                                              "        if: ${{ !cancelled() }}\n"), report[-1])
        self.assertNotIn("continue-on-error", "".join(report))
        # The badge takes no partial report's totals.
        totals = next(step for step in report if step.startswith("Upload the coverage totals\n"))
        self.assertIn("needs.linux-clang-coverage-shard.result == 'success'", totals)

    def test_coverageLeavesOutTheScansAlone(self):
        presets = json.loads((SCRIPTS.parent / "CMakePresets.json").read_text(encoding="utf-8"))["testPresets"]
        exclude = {preset["name"]: preset.get("filter", {}).get("exclude", {}) for preset in presets}
        coverage, common = exclude["clang-coverage"], exclude["isoline-test-common"]
        self.assertEqual(coverage["label"], common["label"])
        for name, isLeftOut in (("enum-tables-current.0", True), ("enum-tables-current.merge", True),
                                ("c-api-require-reach", True), ("c-api-require-reach-selftest", False),
                                ("check-enum-tables-selftest", False), ("isoline_test.Calls", False)):
            with self.subTest(name=name):
                self.assertEqual(re.search(coverage["name"], name) is not None, isLeftOut)

    def test_clangTidyTakesAShardForEachShareOfItsSources(self):
        share, most = ciPlan.TIDY_SOURCES_PER_SHARD, ciPlan.TIDY_SHARDS
        for sources, shards in ((0, 1), (1, 1), (share, 1), (share + 1, 2), (share * most, most), (99_999, most),
                                (None, most)):
            with self.subTest(sources=sources):
                self.assertEqual(ciPlan.tidyRows(sources, False),
                                 [{"shard": shard, "shards": shards} for shard in range(1, shards + 1)])
                # Our runners take the whole in one job.
                self.assertEqual(ciPlan.tidyRows(sources, True), [{"shard": 1, "shards": 1}])
        # The full lane checks every unit, whatever the change selects; a quick run what it selects.
        for lane, rows in (("full", most), ("quick", 1)):
            result = ciPlan.plan("workflow_dispatch", "refs/heads/x", {}, lane, tidySources=3)
            self.assertEqual(len(result["tidyRows"]), rows)
            line = next(line for line in ciPlan.outputs(result).splitlines() if line.startswith("tidy_matrix="))
            self.assertEqual(json.loads(line.partition("=")[2]),
                             {"include": ciPlan.tidyRows(None if lane == "full" else 3, False)})
        # A change of the flags is every unit.
        files = ciPlan.tidySources("push", {}, lambda base, head: ["CMakePresets.json"], SCRIPTS.parent)
        self.assertIsNone(files)

    def test_clangTidysSourcesAreReadFromTheChange(self):
        diffs = []
        def diff(base, head):
            diffs.append((base, head))
            return ["src/isoline/binary/ByteReader.cpp", "docs/ci.md"]
        self.assertEqual(ciPlan.tidySources("push", {}, diff, SCRIPTS.parent), 1)
        group = {"merge_group": {"base_sha": "b", "head_sha": "h"}}
        self.assertEqual(ciPlan.tidySources("merge_group", group, diff, SCRIPTS.parent), 1)
        self.assertEqual(diffs, [("HEAD^1", "HEAD"), ("b", "h")])
        # What cannot be read, or a checkout without the sources, is every unit.
        with contextlib.redirect_stderr(io.StringIO()):
            self.assertIsNone(ciPlan.tidySources("push", {}, failing, SCRIPTS.parent))
            self.assertIsNone(ciPlan.tidySources("merge_group", {}, diff, SCRIPTS.parent))
        self.assertIsNone(ciPlan.tidySources("push", {}, diff, SCRIPTS))

    def test_clangTidysShardsLeaveNothingOut(self):
        # docs/ci.md, "What the quick lane leaves out": the job runs the plan's rows, each its share, the C headers
        # once, and the required verdict is red unless every row passed.
        jobs = workflowJobs("build.yml")
        tidy = jobs["linux-clang-tidy"]["text"]
        self.assertIn("matrix: ${{ fromJSON(needs.plan.outputs.tidy_matrix) }}\n", tidy)
        self.assertIn("fail-fast: false\n", tidy)
        self.assertIn('--built built.txt --shard "$SHARD" --shards "$SHARDS" > tidy-targets.txt\n', tidy)
        self.assertIn('ninja -C out/clang-asan -k 0 "${jobs[@]}" < out/clang-asan/tidy-targets.txt\n', tidy)
        # Three units at a time on a hosted runner, however many rows: four run it out of memory.
        self.assertIn('if [ "$RUNNER_ENVIRONMENT" = github-hosted ]; then room=(scripts/hosted-build.sh); jobs=(-j 3); '
                      'fi\n', tidy)
        self.assertIn("- name: Test the C headers under clang-tidy\n        if: matrix.shard == 1\n", tidy)
        self.assertEqual(jobs["linux-clang-asan-result"]["name"], "Linux Clang (ASan + UBSan, clang-tidy)")
        self.assertIn('test "$TIDY" = success', jobs["linux-clang-asan-result"]["text"])
        # The plan reads the sources' include graph.
        self.assertRegex(jobs["plan"]["text"], r"sparse-checkout: \|\n( +(scripts|src|tests|benchmarks)\n){4}")

    def test_thePlanJobPassesOnEveryOutput(self):
        text = ciPlan.outputs(ciPlan.plan("pull_request", "refs/pull/7/merge", pullRequest(), ""))
        plan = workflowJobs("build.yml")["plan"]["text"]
        for line in text.splitlines():
            name = line.split("=", 1)[0]
            with self.subTest(output=name):
                self.assertIn(f"      {name}: ${{{{ steps.plan.outputs.{name} }}}}\n", plan)

    def test_onlyMasterSavesACache(self):
        # docs/ci.md, "The compile cache": a pull request's or a queue entry's cache entry is read by no other run and
        # pushes master's stores out of the repository's 10 GB. So no step restores and saves in one (actions/cache),
        # and every save of a workflow is master's; the compile cache's own save is the plan's choice.
        master = "github.ref == 'refs/heads/master'"
        for path in sorted([*WORKFLOWS.glob("*.yml"), *(WORKFLOWS.parent / "actions").glob("*/action.yml")]):
            text = path.read_text(encoding="utf-8")
            with self.subTest(path=path.name):
                self.assertNotRegex(text, r"uses: actions/cache@")
                if path.parent == WORKFLOWS:
                    for step in re.split(r"\n\s*- (?=name:|uses:)", text):
                        if "uses: actions/cache/save@" in step:
                            self.assertRegex(step, rf"\n\s*if: {re.escape(master)}", step)

    def test_anUnfinishedAsanBuildSavesItsCompileCache(self):
        # docs/ci.md, "Which run writes a store": the build ends at a limit of its own, which leaves the job the time to
        # save, and the save runs in a cancelled job too. A job at its own limit is cancelled, not failed.
        job = workflowJobs("build.yml")["linux-clang-asan-build"]["text"]
        steps = {re.match(r"[^\n]*", step)[0]: step for step in re.split(r"\n      - name: ", job)[1:]}
        limit = int(re.search(r"\n    timeout-minutes: (\d+)\n", job)[1])
        build = re.search(r"\n        timeout-minutes: (\d+)\n", steps["Build"])
        self.assertIsNotNone(build, "the Build step has no limit of its own")
        self.assertLessEqual(int(build[1]), limit - 20)
        # GitHub ends a hosted job at six hours.
        self.assertLess(limit, 360)
        save = steps["Report and save the compile cache"]
        self.assertIn("\n        if: always()\n", save)
        # Whether it writes a store at all stays the plan's choice: master's runs alone (test_onlyMasterSavesACache).
        self.assertIn("\n          save: ${{ needs.plan.outputs.store_save != '' }}\n", save)

    def test_codeqlScansABuildWithoutTests(self):
        # docs/ci.md: with the tests, the build and analysis outlast any hosted job.
        analyze = workflowJobs("codeql.yml")["analyze"]["text"]
        configure = re.search(r"- name: Configure\n(.*?)\n      - name: ", analyze, re.S)[1]
        self.assertIn("-DISOLINE_TESTING=OFF", configure.split())

    def test_theWebsiteJobHasTwiceItsSlowestRun(self):
        # docs/ci.md, "Twice the slowest": the slowest completed run took 56 minutes.
        site = workflowJobs("pages.yml")["site"]["text"]
        self.assertGreaterEqual(int(re.search(r"^    timeout-minutes: (\d+)$", site, re.M)[1]), 112)

    def test_everyWholeTreeLinuxBuildHasRoomOnAHostedRunner(self):
        # docs/ci.md, "Room for a hosted build": a hosted runner out of memory or disk is shut down (exit 143) and its
        # job says nothing, so every job of build.yml whose Build step builds a whole tree does it through
        # scripts/hosted-build.sh. codeql.yml is the exception: its tool cache is among what the script deletes.
        light = {"emscripten-binary"}  # The module model alone.
        wrapped = set()
        for name, job in workflowJobs("build.yml").items():
            # The jobs' ids say their system: a matrix's runner does not.
            if not name.startswith("linux-"):
                continue
            for line in job["text"].splitlines():
                build = re.search(r"cmake --build --preset (\S+)(.*)$", line)
                if build is None or "--target" in build[2] or build[1] in light:
                    continue
                with self.subTest(job=name, line=line.strip()):
                    self.assertIn("scripts/hosted-build.sh cmake --build", line)
                    wrapped.add(name)
        self.assertLessEqual({"linux-clang-asan-build", "linux-gcc-build", "linux-clang-tsan", "linux-clang-modules",
                              "linux-gcc-modules", "linux-gcc-cxx26", "linux-clang-coverage-build"}, wrapped)

    def test_theHostedDebugGccBuildsLinkWithoutDebugInformation(self):
        # docs/ci.md, "Room for a hosted build". One definition, which linux-gcc-build leaves out on our runners.
        workflow = (WORKFLOWS / "build.yml").read_text(encoding="utf-8")
        self.assertEqual(re.findall(r"^.*--strip-debug.*$", workflow, re.M),
                         ['  HOSTED_GCC_LINK_FLAGS: "-Wl,--strip-debug"'])
        jobs = workflowJobs("build.yml")
        self.assertIn("LINK_FLAGS: ${{ runner.environment == 'github-hosted' && env.HOSTED_GCC_LINK_FLAGS || '' }}\n",
                      jobs["linux-gcc-build"]["text"])
        for name, variable in (("linux-gcc-build", "LINK_FLAGS"), ("linux-gcc-cxx26", "HOSTED_GCC_LINK_FLAGS"),
                               ("linux-gcc-modules", "HOSTED_GCC_LINK_FLAGS")):
            for kind in ("EXE", "SHARED"):
                with self.subTest(job=name, kind=kind):
                    self.assertIn(f'-DCMAKE_{kind}_LINKER_FLAGS="${variable}"\n', jobs[name]["text"])

    def test_theHostedAsanBuildsLinkWithLld(self):
        # docs/ci.md, "Room for a hosted build". Our runners keep their linker.
        jobs = workflowJobs("build.yml")
        asan = jobs["linux-clang-asan-build"]["text"]
        self.assertIn("LINKER_TYPE: ${{ runner.environment == 'github-hosted' && 'LLD' || 'DEFAULT' }}\n", asan)
        self.assertIn('-DCMAKE_LINKER_TYPE="$LINKER_TYPE"\n', asan)
        modules = jobs["linux-clang-modules"]["text"]
        self.assertIn("- row: clang-22-asan\n            preset: clang-modules\n            linkerType: LLD\n", modules)
        self.assertIn('''-DCMAKE_LINKER_TYPE="${{ matrix.linkerType || 'DEFAULT' }}" ''', modules)

    def test_theLibcxxModulesRowAloneLeavesOutTheScans(self):
        # docs/ci.md, "Build once, test in shards": the scans run no binary of the build, and other lanes run them.
        modules = workflowJobs("build.yml")["linux-clang-modules"]["text"]
        rows = {row.split("\n", 1)[0]: row for row in re.split(r"^          - row: ", modules, flags=re.M)[1:]}
        excludes = {name: found[1] for name, row in rows.items()
                    if (found := re.search(r'^            testExclude: "(.*)"$', row, re.M))}
        self.assertEqual(list(excludes), ["clang-22-libc++-install"])
        exclude = excludes["clang-22-libc++-install"]
        for name, isLeftOut in (("enum-tables-current.0", True), ("enum-tables-current.merge", True),
                                ("c-api-require-reach", True), ("c-api-require-reach-selftest", False),
                                ("check-enum-tables-selftest", False)):
            with self.subTest(name=name):
                self.assertEqual(re.search(exclude, name) is not None, isLeftOut)
        presets = json.loads((SCRIPTS.parent / "CMakePresets.json").read_text(encoding="utf-8"))["testPresets"]
        coverage = next(preset for preset in presets if preset["name"] == "clang-coverage")
        self.assertEqual(exclude, coverage["filter"]["exclude"]["name"])
        self.assertIn("          TEST_EXCLUDE: ${{ matrix.testExclude }}\n", modules)
        self.assertIn(' ${TEST_EXCLUDE:+--exclude-regex "$TEST_EXCLUDE"}\n', modules)

    def test_theHostedLldLinksCompressTheirDebugInformation(self):
        # docs/ci.md, "Room for a hosted build". One definition, for the hosted runners' lld links alone: the others'
        # linker may not know zstd.
        workflow = (WORKFLOWS / "build.yml").read_text(encoding="utf-8")
        self.assertEqual(re.findall(r"^.*--compress-debug-sections.*$", workflow, re.M),
                         ['  HOSTED_LLD_LINK_FLAGS: "-Wl,--compress-debug-sections=zstd"'])
        jobs = workflowJobs("build.yml")
        for name, condition in (("linux-clang-asan-build", "runner.environment == 'github-hosted'"),
                                ("linux-clang-modules", "matrix.linkerType == 'LLD'")):
            text = jobs[name]["text"]
            with self.subTest(job=name):
                self.assertIn(f"LINK_FLAGS: ${{{{ {condition} && env.HOSTED_LLD_LINK_FLAGS || '' }}}}\n", text)
            for kind in ("EXE", "SHARED"):
                with self.subTest(job=name, kind=kind):
                    self.assertRegex(text, rf'-DCMAKE_{kind}_LINKER_FLAGS="\$LINK_FLAGS"(?: \\)?\n')

    def test_aHostedShardMakesRoomBeforeItsTree(self):
        # docs/ci.md, "Room for a hosted build": it holds the archive and the unpacked tree at once.
        action = (WORKFLOWS.parent / "actions" / "build-tree" / "action.yml").read_text(encoding="utf-8")
        steps = re.split(r"\n    - name: ", action)[1:]
        names = [step.splitlines()[0] for step in steps]
        makeRoom = names.index("Make room for the build tree")
        self.assertLess(makeRoom, names.index("Download the build tree"))
        self.assertIn("\n      if: inputs.step == 'restore' && runner.os == 'Linux' && "
                      "runner.environment == 'github-hosted'\n", steps[makeRoom])
        self.assertIn('/scripts/hosted-build.sh" --make-room', steps[makeRoom])

    def test_theContainerLanesRunEveryShardTheyCount(self):
        # Their matrices are the workflow's own: a list shorter than its count would leave a share of the tests out.
        for name in ("linux-gcc-cxx26", "linux-gcc-modules"):
            with self.subTest(job=name):
                text = workflowJobs("build.yml")[name]["text"]
                listed = json.loads(re.search(r"^        shard: (\[[\d, ]+\])$", text, re.M)[1])
                counts = set(re.findall(r"^            shards: (\d+)$", text, re.M))
                self.assertEqual(counts, {str(len(listed))})
                self.assertEqual(listed, list(range(1, len(listed) + 1)))

    def test_everyTsanShardIsCounted(self):
        # The job counts its shards itself (strategy.job-total): the list is one to its length, without a gap.
        text = workflowJobs("build.yml")["linux-clang-tsan"]["text"]
        listed = json.loads(re.search(r"^        shard: (\[[\d, ]+\])$", text, re.M)[1])
        self.assertEqual(listed, list(range(1, len(listed) + 1)))
        self.assertIn("--shards ${{ strategy.job-total }}", text)

    def test_everyJobThatRestoresATreeMayAndHasTheTime(self):
        # docs/ci.md, "Build once, test in shards": scripts/fetch-artifact.py asks the API with the job's token, and its
        # attempts and the unpacking fit the step, and the step its job.
        restoring = {name: job["text"] for name, job in workflowJobs("build.yml").items()
                     if "          step: restore\n          name: build-tree-" in job["text"]}
        shards = {wiring.shards for wiring in ciPlan.BUILD_JOBS.values()}
        self.assertEqual(set(restoring), shards | {"linux-clang-coverage"})
        for name, text in restoring.items():
            with self.subTest(job=name):
                self.assertIn("\n    permissions:\n      contents: read\n      actions: read\n", text)
                step = re.search(r"- name: Restore the build tree\n(?: +#.*\n)* +timeout-minutes: (\d+)\n", text)
                self.assertEqual(int(step[1]), 45)
                self.assertGreater(int(re.search(r"^    timeout-minutes: (\d+)$", text, re.M)[1]), 45)
        action = (WORKFLOWS.parent / "actions" / "build-tree" / "action.yml").read_text(encoding="utf-8")
        self.assertNotIn("uses: actions/download-artifact", action)
        self.assertIn("scripts/fetch-artifact.py", action)

    def test_theContainerLanesTestsWatchTheDisk(self):
        # They test in the tree they built, beside its objects: a runner whose disk fills is lost with its log.
        for name in ("linux-gcc-cxx26", "linux-gcc-modules"):
            with self.subTest(job=name):
                self.assertRegex(workflowJobs("build.yml")[name]["text"],
                                 r"scripts/hosted-build\.sh --tests\n +ctest --preset .*--tests-from-file")

    def test_aContainerBuildMountsWhatItsRunnerCanSpare(self):
        # A container reaches the host's disk through a mount alone: the trees hosted-build.sh deletes under /host.
        script = (SCRIPTS / "hosted-build.sh").read_text(encoding="utf-8")
        spared = re.findall(r"^(?:unused=')?(/host/\w+)'?$", script, re.M)
        self.assertEqual(len(spared), 4)
        for name, job in workflowJobs("build.yml").items():
            if "\n    container:" in job["text"] and "scripts/hosted-build.sh" in job["text"]:
                for directory in spared:
                    with self.subTest(job=name, directory=directory):
                        self.assertRegex(job["text"], rf"\n        - /\S+:{directory}\n")

    def test_aDocsOnlyChangeRunsNoBuildOrTestJob(self):
        # Every job that compiles or tests asks after docs_only; the required verdicts are skipped (a skipped check
        # passes the ruleset, as a draft's do); the documentation checks run then alone.
        jobs = workflowJobs("build.yml")
        notDocsOnly = "needs.plan.outputs.docs_only != 'true'"
        building = [job for wiring in ciPlan.BUILD_JOBS.values() for job in wiring.jobs]
        grouped = {job: wiring.group for wiring in ciPlan.BUILD_JOBS.values() if wiring.group for job in wiring.jobs}
        for job in [*building, "linux-clang-tidy", "extension-guests", "benchmark-guests"]:
            with self.subTest(job=job):
                # A group's job asks after its group instead: a run that enables a group is never docs-only.
                self.assertIn(groupCondition(grouped[job]) if job in grouped else notDocsOnly, jobs[job]["if"])
        # clang-format needs no plan (PLANLESS_JOBS) and checks no build: it runs in every run but a draft's, a
        # failed plan's too, since a skipped required check counts as passed.
        self.assertEqual(jobs["clang-format"]["if"], ciPlan.DRAFT_SKIP)
        self.assertFalse(jobs["clang-format"]["needs"])
        self.assertEqual(jobs["doc-checks"]["if"], "needs.plan.outputs.docs_only == 'true'")
        # The documentation site checks the documents, the website's pages above all: it runs on a docs-only change
        # too, as clang-format does, a required check never skipped for a failed plan.
        self.assertEqual(jobs["docs"]["if"], "${{ !cancelled() && needs.plan.result != 'skipped' }}")
        self.assertIn("python3 -I scripts/ci-plan.py --run-doc-checks", jobs["doc-checks"]["text"])
        # Every other job of the plan is skipped in the quick lane without a group, which a docs-only run is.
        for job, fields in jobs.items():
            if job in (*building, "linux-clang-tidy", "extension-guests", "benchmark-guests", "doc-checks", "plan",
                       "clang-format", "docs"):
                continue
            if "plan" in fields["needs"] and job not in ("badges", "nightly-report"):
                with self.subTest(job=job):
                    self.assertTrue("outputs.groups" in fields["if"] or "lane == 'full'" in fields["if"],
                                    f"{job} runs in a docs-only run: {fields['if']}")

    def test_aDraftRunsNothing(self):
        for workflow in ("build.yml", "benchmark-arm64.yml"):
            with self.subTest(workflow=workflow):
                self.assertIn("ready_for_review", pullRequestTypes(workflow))
                for job, fields in workflowJobs(workflow).items():
                    if fields["if"] == ciPlan.SCHEDULE_ONLY:
                        continue  # No draft is a schedule's.
                    if not fields["needs"]:
                        self.assertIn(ciPlan.DRAFT_SKIP, fields["if"], job)
                    elif "!cancelled()" in fields["if"] or "always()" in fields["if"]:
                        # It would run when the plan was skipped: it must ask after the plan.
                        self.assertIn("needs.plan.", fields["if"], job)
                self.assertEqual(workflowJobs(workflow)["plan"]["if"], ciPlan.DRAFT_SKIP)
        for job, fields in workflowJobs("ci-full.yml").items():
            with self.subTest(workflow="ci-full.yml", job=job):
                self.assertIn(ciPlan.DRAFT_SKIP, fields["if"])


if __name__ == "__main__":
    unittest.main()
