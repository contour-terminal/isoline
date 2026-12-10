#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Self-test of ci-plan.py: which lane each event runs, a merge group's from its pull requests' labels, and the
matrices each lane's jobs get."""

import contextlib
import importlib.util
import io
import json
import pathlib
import unittest

SCRIPTS = pathlib.Path(__file__).resolve().parent
SCRIPT = SCRIPTS / "ci-plan.py"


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

    def test_theNightlyRunIsTheFullLaneAndPublishes(self):
        result = ciPlan.plan("schedule", MASTER, {}, "")
        self.assertEqual((result["lane"], result["publish"]), ("full", True))

    def test_aDispatchChoosesItsLaneAndPublishesOnlyMastersFullRun(self):
        self.assertEqual(ciPlan.plan("workflow_dispatch", MASTER, {}, "")["publish"], True)
        self.assertEqual(ciPlan.plan("workflow_dispatch", MASTER, {}, "quick")["publish"], False)
        self.assertEqual(ciPlan.plan("workflow_dispatch", "refs/heads/topic", {}, "full")["publish"], False)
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
            for lane in ciPlan.LANES:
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

    def test_theOutputsAreOneLineEach(self):
        text = ciPlan.outputs(ciPlan.plan("pull_request", "refs/pull/7/merge", pullRequest(), ""))
        lines = text.splitlines()
        self.assertEqual(lines[:2], ["lane=quick", "publish=false"])
        for line in lines[2:]:
            name, value = line.split("=", 1)
            self.assertTrue(name.endswith("_matrix"))
            self.assertIn("include", json.loads(value))


if __name__ == "__main__":
    unittest.main()
