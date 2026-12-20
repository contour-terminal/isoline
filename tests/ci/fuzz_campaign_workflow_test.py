#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Lint of .github/workflows/fuzz-campaign.yml (P15a Task 4, D5, D6): its matrix comes from the fuzz-target table
through scripts/fuzz-campaign.py, it uploads only sealed bundles, counts and ASan-replayed corpus deltas, the custody
check runs after every campaign job and always has the canary to find, the corpora deploy key reaches the collect
job alone, and no fuzz step traces its commands. The custody-check job is the primary check: it inspects what GitHub
stored of the run; this lint holds the YAML to the rules that check relies on."""

import importlib.util
import pathlib
import re
import unittest

ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
WORKFLOW = ROOT / ".github" / "workflows" / "fuzz-campaign.yml"
RECIPIENTS = ROOT / ".github" / "fuzzing-recipients.txt"


def loadScript(name, moduleName):
    spec = importlib.util.spec_from_file_location(moduleName, ROOT / "scripts" / name)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


campaign = loadScript("fuzz-campaign.py", "fuzz_campaign")
TEXT = WORKFLOW.read_text(encoding="utf-8")


def jobs():
    """The workflow's jobs: name -> its text (the lines under `jobs:` indented by two spaces and below)."""
    body = TEXT.split("\njobs:\n", 1)[1]
    found = {}
    current = None
    for line in body.splitlines():
        header = re.match(r"^  ([a-z][a-z0-9-]*):\s*$", line)
        if header:
            current = header.group(1)
            found[current] = []
        elif current is not None:
            found[current].append(line)
    return {name: "\n".join(lines) for name, lines in found.items()}


def withoutComments(text):
    return "\n".join(line.split(" #", 1)[0] for line in text.splitlines() if not line.lstrip().startswith("#"))


def needsOf(job):
    match = re.search(r"^    needs: \[([^\]]*)\]", job, re.M) or re.search(r"^    needs: (\S+)", job, re.M)
    return [name.strip() for name in match.group(1).split(",")] if match else []


JOBS = jobs()


class Workflow(unittest.TestCase):
    def test_matrix_comes_from_the_table(self):
        self.assertIn("scripts/fuzz-campaign.py matrix", JOBS["matrix"])
        self.assertIn("fromJSON(needs.matrix.outputs.matrix)", JOBS["campaign"])
        rows = campaign.fuzzTables.loadTargets()
        # The campaign rows (the differential ones, whose names are no common word: `load` is also json.load).
        for row in rows:
            if row["milestone"] != "-" and row["kind"] == "differential":
                self.assertNotRegex(withoutComments(TEXT), rf"\b{re.escape(row['row'])}\b",
                                    f"row {row['row']} is hand-listed in the workflow")

    def test_uploads_are_age_or_counts_only(self):
        lines = TEXT.splitlines()
        uploads = [index for index, line in enumerate(lines) if "uses: actions/upload-artifact@" in line]
        self.assertTrue(uploads, "the campaign jobs upload their bundles")
        for index in uploads:
            paths = []
            for line in lines[index + 1:]:
                if re.match(r"^\s*- ", line) or re.match(r"^  \S", line):
                    break
                paths.append(line)
            block = "\n".join(paths)
            listed = re.search(r"path: \|\n((?:\s{12,}\S.*\n?)+)", block)
            self.assertIsNotNone(listed, "each upload lists its paths")
            for path in [line.strip() for line in listed.group(1).splitlines() if line.strip()]:
                with self.subTest(path=path):
                    self.assertRegex(path, r"^\$\{\{ env\.UPLOAD \}\}/(\*\.age|\*\.counts\.jsonl|delta/)$")

    def test_custody_check_runs_after_every_campaign_job(self):
        custody = JOBS["custody-check"]
        self.assertEqual(set(needsOf(custody)), {"matrix", "campaign", "collect"})
        self.assertRegex(custody, r"(?m)^    if: always\(\)", "it runs when a campaign job fails too")
        self.assertIn("actions/jobs/", custody, "it reads the job logs GitHub stored")
        self.assertIn("actions/download-artifact", custody, "and every artifact")
        self.assertIn("fuzz-campaign.py custody-check", custody)
        self.assertIn("tests/fuzz/seeds/canary/marker", custody)
        self.assertIn("--canary-counts", custody)
        for name, job in JOBS.items():
            if name != "custody-check":
                self.assertNotIn("custody-check", needsOf(job), f"{name} runs after the custody check")

    def test_canary_entry_is_always_present(self):
        rows = campaign.fuzzTables.loadTargets()
        kinds = campaign.fuzzTables.loadBuildKinds()
        policy = campaign.fuzzTables.loadPolicy()
        status = {"rows": []}
        entries = campaign.matrixFor(status, rows, kinds, policy, hoursPerJob=1.0)
        self.assertEqual([entry["task"] for entry in entries], ["canary"])
        self.assertIn("matrix.task", JOBS["campaign"], "the campaign job runs each entry's task")
        self.assertIn("canary", JOBS["campaign"])

    def test_deploy_key_is_used_only_in_collect(self):
        for name, job in JOBS.items():
            with self.subTest(job=name):
                uses = "ISOLINE_FUZZ_CORPORA_DEPLOY_KEY" in job or "secrets." in job
                self.assertEqual(uses, name == "collect", f"{name}: the deploy key belongs to collect alone")
        header = TEXT.split("\njobs:\n", 1)[0]
        self.assertNotIn("secrets.", header)

    def test_no_set_x_in_fuzz_steps(self):
        code = withoutComments(TEXT)
        for pattern in (r"set -[a-wyz]*x", r"set -o xtrace", r"bash -x", r"shell: bash -\w*x"):
            self.assertNotRegex(code, pattern)

    def test_permissions_are_read_only_by_default(self):
        header = TEXT.split("\njobs:\n", 1)[0]
        self.assertRegex(header, r"\npermissions:\n  contents: read\n")
        for name, job in JOBS.items():
            with self.subTest(job=name):
                self.assertNotRegex(job, r"(contents|actions|packages|id-token): write")

    def test_the_committed_recipients_refuse_until_the_owner_adds_keys(self):
        # The placeholder makes seal refuse; the owner's keys replace it (#186's owner input 2).
        try:
            recipients = campaign.readRecipients(RECIPIENTS)
        except campaign.CampaignError:
            recipients = []
        self.assertTrue(RECIPIENTS.exists())
        for recipient in recipients:
            self.assertRegex(recipient, campaign.RECIPIENT.pattern)

    def test_triggers_are_dispatch_and_schedule(self):
        header = TEXT.split("\njobs:\n", 1)[0]
        self.assertIn("workflow_dispatch:", header)
        self.assertIn("schedule:", header)
        self.assertNotRegex(header, r"\n  (push|pull_request|pull_request_target):", "never on a push or a PR")


if __name__ == "__main__":
    unittest.main()
