#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Tests nightly-run.py: what counts as the night's run, that nothing starts twice, that a scheduled run goes on
whenever it cannot tell, and that the workflows are wired as it expects."""

import datetime
import importlib.util
import json
import pathlib
import re
import subprocess
import tempfile
import unittest

SCRIPTS = pathlib.Path(__file__).resolve().parent
WORKFLOW_DIRECTORY = SCRIPTS.parent / ".github" / "workflows"
spec = importlib.util.spec_from_file_location("nightly_run", SCRIPTS / "nightly-run.py")
nightly = importlib.util.module_from_spec(spec)
spec.loader.exec_module(nightly)

NOW = datetime.datetime(2026, 12, 17, 12, 33, tzinfo=datetime.timezone.utc)
BUILD = nightly.rowOf("build.yml")


def run(hoursAgo=14.0, **fields):
    """A workflow run as the API gives it: by default last night's, started by the timer."""
    created = NOW - datetime.timedelta(hours=hoursAgo)
    return {"event": "workflow_dispatch", "head_branch": "master", "conclusion": "success", "display_title": "Nightly run",
            "created_at": created.strftime("%Y-%m-%dT%H:%M:%SZ"), "html_url": f"https://example/{hoursAgo}", **fields}


class Gh:
    """Stands in for the gh CLI: lists @p runs, and records every other call."""

    def __init__(self, runs, failure=None):
        self.runs, self.failure, self.calls = runs, failure, []

    def __call__(self, *arguments):
        if arguments[0] == "api":
            if self.failure:
                raise self.failure
            return json.dumps({"workflow_runs": self.runs})
        self.calls.append(arguments)
        return ""


class NightTest(unittest.TestCase):
    def test_whatCountsAsTheNightsRun(self):
        for name, candidate, counts in (
                ("the timer's, last night", run(), True),
                ("one that failed: it is fixed, not repeated", run(conclusion="failure"), True),
                ("one still running", run(conclusion=None), True),
                ("the latest a schedule has come after the timer", run(hoursAgo=22.5), True),
                ("the night before's", run(hoursAgo=38), False),
                ("a cancelled one", run(conclusion="cancelled"), False),
                ("another branch's", run(head_branch="train/x"), False),
                ("a scheduled one", run(event="schedule"), False),
                ("a dispatch of another lane", run(display_title="Build"), False)):
            with self.subTest(name):
                found = nightly.runOfTheNight(BUILD, [candidate], NOW, nightly.YIELD_HOURS)
                self.assertEqual(found, candidate if counts else None)

    def test_anyDispatchCountsWhereItIsTheNightsWork(self):
        row = nightly.rowOf("differential-nightly.yml")
        candidate = run(display_title="Differential (nightly)")
        self.assertEqual(nightly.runOfTheNight(row, [candidate], NOW, nightly.YIELD_HOURS), candidate)

    def test_theTimerStartsTheRunOnce(self):
        call = Gh([run(hoursAgo=24)])
        nightly.dispatch(BUILD, NOW, call)
        self.assertEqual(call.calls, [("workflow", "run", "build.yml", "--repo", nightly.REPOSITORY, "--ref", "master",
                                       "-f", "lane=nightly")])
        call = Gh([run(hoursAgo=1.5, conclusion=None)])
        nightly.dispatch(BUILD, NOW, call)
        self.assertEqual(call.calls, [])

    def test_aScheduledRunYieldsToTheNightsRunAlone(self):
        call = Gh([run()])
        nightly.yieldTo(BUILD, 7, NOW, call)
        self.assertEqual(call.calls, [("run", "cancel", "7", "--repo", nightly.REPOSITORY)])
        call = Gh([run(hoursAgo=38)])
        nightly.yieldTo(BUILD, 7, NOW, call)
        self.assertEqual(call.calls, [])

    def test_aScheduledRunGoesOnWhenItCannotTell(self):
        for failure in (subprocess.CalledProcessError(1, "gh"), subprocess.TimeoutExpired("gh", 120),
                        FileNotFoundError("gh"), json.JSONDecodeError("not JSON", "", 0)):
            with self.subTest(type(failure).__name__):
                call = Gh([run()], failure)
                nightly.yieldTo(BUILD, 7, NOW, call)
                self.assertEqual(call.calls, [])

    def test_installAndUninstall(self):
        calls = []
        with tempfile.TemporaryDirectory() as directory:
            home = pathlib.Path(directory)
            nightly.install(nightly.NIGHT, home, lambda *command: calls.append(command))
            units = home / ".config" / "systemd" / "user"
            self.assertEqual(len(list(units.iterdir())), 2 * len(nightly.NIGHT))
            self.assertIn("OnCalendar=*-*-* 23:00:00", (units / "isoline-nightly-build.timer").read_text())
            self.assertIn("nightly-run.py dispatch build.yml", (units / "isoline-nightly-build.service").read_text())
            self.assertEqual(calls[-1][:2], ("enable", "--now"))
            self.assertEqual(len(calls[-1][2:]), len(nightly.NIGHT))
            nightly.uninstall(home, lambda *command: calls.append(command))
            self.assertEqual(list(units.iterdir()), [])
            self.assertFalse((home / ".local" / "lib" / "isoline" / "nightly-run.py").exists())


class WorkflowsTest(unittest.TestCase):
    def test_everyNightlyWorkflowKeepsItsScheduleAndYields(self):
        for row in nightly.NIGHT:
            with self.subTest(row.workflow):
                text = (WORKFLOW_DIRECTORY / row.workflow).read_text(encoding="utf-8")
                self.assertRegex(text, r"\n  schedule:\n    - cron: ")
                self.assertRegex(text, r"\n  workflow_dispatch:")
                job = re.search(r"\n  yield-to-the-night:\n(.*?)(?=\n  [\w-]+:\n|\Z)", text, re.S).group(1)
                self.assertIn("if: github.event_name == 'schedule'", job)
                self.assertIn("actions: write", job)
                self.assertIn(f'nightly-run.py yield {row.workflow} "$GITHUB_RUN_ID"', job)
                # Nothing waits for it: a job whose need was skipped is skipped with everything behind it.
                self.assertNotRegex(text, r"needs:[^\n]*yield-to-the-night")

    def test_theNightsTitleIsTheWorkflows(self):
        text = (WORKFLOW_DIRECTORY / BUILD.workflow).read_text(encoding="utf-8")
        self.assertIn(f"run-name: ${{{{ inputs.lane == 'nightly' && '{BUILD.title}' || '' }}}}\n", text)

    def test_theReportCoversTheTimersRuns(self):
        text = (WORKFLOW_DIRECTORY / BUILD.workflow).read_text(encoding="utf-8")
        report = re.search(r"\n  nightly-report:\n(.*?)\n    steps:", text, re.S).group(1)
        self.assertIn("(github.event_name == 'schedule' || inputs.lane == 'nightly')", report)


if __name__ == "__main__":
    unittest.main()
