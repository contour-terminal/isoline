#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Self-test of ci-plan.py: which lane each event runs, and the matrices each lane's jobs get."""

import importlib.util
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
