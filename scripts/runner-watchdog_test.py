#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Self-test of runner-watchdog.py: when it counts a miss, when it turns the switch off, and that it never turns the
switch on, against a fake GitHub."""

import importlib.util
import pathlib
import unittest

SCRIPTS = pathlib.Path(__file__).resolve().parent


def load(name):
    spec = importlib.util.spec_from_file_location(name.replace("-", "_"), SCRIPTS / f"{name}.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


watchdog = load("runner-watchdog")
ciPlan = load("ci-plan")


LINUX = watchdog.PLATFORMS["linux"]
MACOS = watchdog.PLATFORMS["macos"]
SWITCH, MISSES = LINUX.switch, watchdog.missesOf(LINUX.switch)
MAC_SWITCH, MAC_MISSES = MACOS.switch, watchdog.missesOf(MACOS.switch)
MAC_LABELS = ("self-hosted", "macOS", "ARM64", "isoline")


def runner(status="online", labels=("self-hosted", "Linux", "X64", "isoline", "fedora"), name="desktop-1"):
    return {"name": name, "status": status, "busy": False, "labels": [{"name": label} for label in labels]}


class FakeGitHub:
    """The calls the watchdog makes, recorded: variables, runners, issues."""

    def __init__(self, switch="on", misses=None, runners=(), issues=(), macSwitch=None, macMisses=None):
        self.variables = {SWITCH: switch, MAC_SWITCH: macSwitch}
        if misses is not None:
            self.variables[MISSES] = str(misses)
        if macMisses is not None:
            self.variables[MAC_MISSES] = str(macMisses)
        self.runnerList, self.issues, self.comments, self.created = list(runners), list(issues), [], []

    def variable(self, name):
        return self.variables.get(name)

    def setVariable(self, name, value):
        self.variables[name] = value

    def runners(self):
        return self.runnerList

    def openIssues(self, title):
        return [issue for issue in self.issues if issue["title"] == title]

    def comment(self, number, body):
        self.comments.append((number, body))

    def createIssue(self, title, body):
        self.created.append((title, body))


class WatchdogTest(unittest.TestCase):
    def test_anOnlineRunnerOfOursResetsTheMisses(self):
        github = FakeGitHub(misses=1, runners=[runner()])
        watchdog.watch(github)
        self.assertEqual(github.variables[MISSES], "0")
        self.assertEqual(github.variables[SWITCH], "on")

    def test_oneMissIsCountedAndChangesNothingElse(self):
        github = FakeGitHub(runners=[runner(status="offline")])
        watchdog.watch(github)
        self.assertEqual(github.variables[MISSES], "1")
        self.assertEqual(github.variables[SWITCH], "on")
        self.assertEqual(github.created, [])

    def test_twoMissesInARowTurnTheSwitchOffAndSaySo(self):
        github = FakeGitHub(misses=1, runners=[runner(status="offline")])
        watchdog.watch(github)
        self.assertEqual(github.variables[SWITCH], "off")
        self.assertEqual(github.variables[MISSES], "0")
        self.assertEqual([title for title, _ in github.created], [watchdog.issueTitle("linux")])

    def test_anOpenIssueGetsAComment(self):
        github = FakeGitHub(misses=1, issues=[{"number": 7, "title": watchdog.issueTitle("linux")}])
        watchdog.watch(github)
        self.assertEqual(github.created, [])
        self.assertEqual([number for number, _ in github.comments], [7])

    def test_onlyARunnerWithEveryLabelTheJobsAskForCounts(self):
        # The Mac's, or a runner of another repository's labels, runs no Linux job of ours.
        for labels in (("self-hosted", "macos", "arm64", "isoline"), ("self-hosted", "linux", "x64")):
            with self.subTest(labels=labels):
                github = FakeGitHub(runners=[runner(labels=labels)])
                watchdog.watch(github)
                self.assertEqual(github.variables[MISSES], "1")
        self.assertEqual(LINUX.labels, ciPlan.SELF_HOSTED_RUNNER)
        self.assertEqual(watchdog.PLATFORMS, ciPlan.PLATFORMS)

    def test_itNeverTurnsTheSwitchOn(self):
        for switch in ("off", "", None):
            with self.subTest(switch=switch):
                github = FakeGitHub(switch=switch, misses=1, runners=[runner()])
                watchdog.watch(github)
                self.assertEqual(github.variables[SWITCH], switch)
                self.assertEqual(github.variables[MISSES], "0")

    def test_eachKindIsJudgedApart(self):
        # The Mac off and the Linux machines on: the Mac's switch alone goes off, after two misses of its own.
        github = FakeGitHub(runners=[runner()], macSwitch="on", macMisses=1)
        watchdog.watch(github)
        self.assertEqual(github.variables[MAC_SWITCH], "off")
        self.assertEqual(github.variables[SWITCH], "on")
        self.assertEqual([title for title, _ in github.created], [watchdog.issueTitle("macos")])
        # And the other way round: an online Mac keeps no Linux switch on.
        github = FakeGitHub(misses=1, runners=[runner(labels=MAC_LABELS, name="macbook-1")], macSwitch="on")
        watchdog.watch(github)
        self.assertEqual(github.variables[SWITCH], "off")
        self.assertEqual(github.variables[MAC_SWITCH], "on")
        self.assertEqual(github.variables[MAC_MISSES], "0")

    def test_anUnreadableCounterCountsFromZero(self):
        github = FakeGitHub(misses="x", runners=[])
        watchdog.watch(github)
        self.assertEqual(github.variables[MISSES], "1")


if __name__ == "__main__":
    unittest.main()
