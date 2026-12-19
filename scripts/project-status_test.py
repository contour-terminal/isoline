#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Self-test of project-status.py: its transition table, its routes, the project lookup's errors, and whole runs
against a fake GitHub that holds a project's items: offline."""

import dataclasses
import importlib.util
import os
import pathlib
import re
import subprocess
import sys
import unittest

SCRIPTS = pathlib.Path(__file__).resolve().parent
SCRIPT = SCRIPTS / "project-status.py"
WORKFLOW = SCRIPTS.parent / ".github" / "workflows" / "project-status.yml"


def loadProjectStatus():
    """Loads project-status.py by path: its name is not an importable module name."""
    sys.dont_write_bytecode = True  # leave no __pycache__ in the source tree
    spec = importlib.util.spec_from_file_location("project_status", SCRIPT)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


ps = loadProjectStatus()
TODO, BLOCKED, IN_PROGRESS, IN_REVIEW, DONE = ps.STATUSES
ALL = (None, *ps.STATUSES)


def facts(status, **fields):
    """An open issue's Facts in @p status, with @p fields overridden."""
    return ps.Facts(**dict({"status": status, "isOpen": True}, **fields))


# (transition, facts, the status it moves the issue to or None): every row of TRANSITIONS, each guard both ways.
DECISIONS = (
    ("assigned", facts(TODO, assignees=1), IN_PROGRESS),
    ("assigned", facts(BLOCKED, assignees=1, hasOpenBlocker=True), IN_PROGRESS),
    ("assigned", facts(IN_REVIEW, assignees=1), None),
    ("assigned", facts(DONE, assignees=1), None),
    ("assigned", facts(None, assignees=1), None),
    ("assigned", facts(TODO, isOpen=False), None),
    ("unassigned", facts(IN_PROGRESS), TODO),
    ("unassigned", facts(IN_PROGRESS, hasOpenBlocker=True), BLOCKED),
    ("unassigned", facts(IN_PROGRESS, assignees=1), None),  # someone else is still on it
    ("unassigned", facts(IN_PROGRESS, openPullRequests=1), None),  # a draft pull request is open
    ("unassigned", facts(IN_REVIEW, openPullRequests=1, readyPullRequests=1), None),
    ("unassigned", facts(TODO), None),
    ("unassigned", facts(IN_PROGRESS, isOpen=False), None),
    ("reopened", facts(DONE), TODO),
    ("reopened", facts(DONE, hasOpenBlocker=True), BLOCKED),
    ("reopened", facts(None), TODO),
    ("reopened", facts(IN_PROGRESS, assignees=1), TODO),
    ("reopened", facts(TODO), None),
    ("reopened", facts(DONE, isOpen=False), None),
    ("reopened", facts(None, isHeld=False, isLocal=False), None),
    ("reopened", facts(DONE, isLocal=False), TODO),
    ("pull-request-ready", facts(TODO, openPullRequests=1, readyPullRequests=1), IN_REVIEW),
    ("pull-request-ready", facts(BLOCKED, openPullRequests=1, readyPullRequests=1), IN_REVIEW),
    ("pull-request-ready", facts(IN_PROGRESS, openPullRequests=1, readyPullRequests=1), IN_REVIEW),
    ("pull-request-ready", facts(IN_PROGRESS, openPullRequests=1), None),  # a draft: not ready
    ("pull-request-ready", facts(DONE, readyPullRequests=1), None),
    ("pull-request-ready", facts(IN_REVIEW, readyPullRequests=1), None),
    ("pull-request-ready", facts(TODO, isOpen=False, readyPullRequests=1), None),
    ("pull-request-withdrawn", facts(IN_REVIEW, openPullRequests=1), IN_PROGRESS),
    ("pull-request-withdrawn", facts(IN_REVIEW), IN_PROGRESS),
    ("pull-request-withdrawn", facts(IN_REVIEW, openPullRequests=1, readyPullRequests=1), None),  # another one
    ("pull-request-withdrawn", facts(IN_REVIEW, isOpen=False), None),  # merged: Done is the project's
    ("pull-request-withdrawn", facts(TODO), None),
    ("adopt", facts(None), TODO),
    ("adopt", facts(None, hasOpenBlocker=True), BLOCKED),
    ("adopt", facts(None, assignees=1, hasOpenBlocker=True), IN_PROGRESS),
    ("adopt", facts(None, openPullRequests=1), IN_PROGRESS),  # a draft pull request closes it
    ("adopt", facts(None, assignees=1, openPullRequests=1, readyPullRequests=1), IN_REVIEW),
    ("adopt", facts(TODO, assignees=1), None),  # the project holds it with a status: another row's
    ("adopt", facts(None, isOpen=False), None),
    ("adopt", facts(None, isHeld=False, isLocal=False, readyPullRequests=1), None),  # `Closes other/repo#9`
    ("adopt", facts(None, isLocal=False, readyPullRequests=1), IN_REVIEW),  # on the board already, by hand
    ("sweep", facts(TODO, hasOpenBlocker=True), BLOCKED),
    ("sweep", facts(BLOCKED), TODO),
    ("sweep", facts(TODO), None),
    ("sweep", facts(BLOCKED, hasOpenBlocker=True), None),
    ("sweep", facts(BLOCKED, isOpen=False), None),
    ("sweep", facts(None, isHeld=False, isLocal=False), None),
    ("sweep", facts(TODO, isLocal=False, assignees=1), IN_PROGRESS),
    ("sweep", facts(None), TODO),  # outside the project, or without a status: adopted
    ("sweep", facts(TODO, assignees=1), IN_PROGRESS),  # an assignment whose event run was lost
    ("sweep", facts(BLOCKED, assignees=1, hasOpenBlocker=True), IN_PROGRESS),
    ("sweep", facts(TODO, openPullRequests=1, readyPullRequests=1), IN_REVIEW),
)


class DecisionTest(unittest.TestCase):
    def test_eachDecisionOfTheTable(self):
        for transition, issue, expected in DECISIONS:
            with self.subTest(transition=transition, facts=issue):
                self.assertEqual(ps.decide(transition, issue), expected)

    def test_everyTransitionIsCovered(self):
        self.assertEqual({transition for transition, _, _ in DECISIONS}, set(ps.TRANSITIONS))

    def test_theSweepNeverTouchesWorkInFlightOrDone(self):
        for status in (IN_PROGRESS, IN_REVIEW, DONE):
            for blocked in (False, True):
                for assignees in (0, 1):
                    with self.subTest(status=status, blocked=blocked, assignees=assignees):
                        issue = facts(status, hasOpenBlocker=blocked, assignees=assignees)
                        self.assertIsNone(ps.decide(ps.SWEEP, issue))

    def test_anIssueTheEventsMissedIsRepairedByTheSweep(self):
        """Whatever status an event's transitions and adoption would give an issue that starts outside the
        project, the sweep gives it too: a lost event run costs the board at most one sweep's delay."""
        for assignees in (0, 1):
            for blocked in (False, True):
                for pullRequests, ready in ((0, 0), (1, 0), (1, 1)):
                    issue = facts(None, assignees=assignees, hasOpenBlocker=blocked,
                                  openPullRequests=pullRequests, readyPullRequests=ready)
                    with self.subTest(facts=issue):
                        self.assertEqual(ps.decide(ps.SWEEP, issue), ps.decide("adopt", issue))

    def test_everyTransitionIsIdempotent(self):
        """Whatever a transition moves an issue to, running it again on the result moves it nowhere."""
        for transition in ps.TRANSITIONS:
            for status in ALL:
                for blocked in (False, True):
                    for ready in (0, 1):
                        for assignees in (0, 1):
                            issue = facts(status, hasOpenBlocker=blocked, assignees=assignees,
                                          openPullRequests=ready, readyPullRequests=ready)
                            target = ps.decide(transition, issue)
                            if target is None:
                                continue
                            with self.subTest(transition=transition, facts=issue):
                                self.assertIn(target, ps.STATUSES)
                                self.assertNotEqual(target, status)
                                moved = dataclasses.replace(issue, status=target)
                                self.assertIsNone(ps.decide(transition, moved))

    def test_noTransitionAddsAnotherRepositorysIssue(self):
        for transition in ps.TRANSITIONS:
            for assignees in (0, 1):
                for ready in (0, 1):
                    issue = facts(None, isHeld=False, isLocal=False, assignees=assignees, openPullRequests=ready,
                                  readyPullRequests=ready)
                    with self.subTest(transition=transition, facts=issue):
                        self.assertIsNone(ps.decide(transition, issue))

    def test_aClosedIssueNeverMoves(self):
        for transition in ps.TRANSITIONS:
            for status in ALL:
                with self.subTest(transition=transition, status=status):
                    self.assertIsNone(ps.decide(transition, facts(status, isOpen=False, readyPullRequests=1)))


class RouteTest(unittest.TestCase):
    def test_everyRouteRunsKnownTransitions(self):
        for key, transitions in ps.ROUTES.items():
            with self.subTest(key=key):
                self.assertTrue(set(transitions) <= set(ps.TRANSITIONS))

    def test_aMergedPullRequestRunsNothing(self):
        merged = {"action": "closed", "pull_request": {"merged": True}}
        self.assertEqual(ps.route("pull_request", merged), ())
        unmerged = {"action": "closed", "pull_request": {"merged": False}}
        self.assertEqual(ps.route("pull_request", unmerged), ("adopt", "pull-request-withdrawn"))

    def test_aReopenedIssueSweepsAfterwards(self):
        self.assertEqual(ps.route("issues", {"action": "reopened"}), ("reopened", ps.SWEEP))

    def test_everyEventOnAnOpenIssueAdoptsItFirst(self):
        """An issue or pull request event first puts its open issues on the board; only a closing one cannot."""
        for key, transitions in ps.ROUTES.items():
            with self.subTest(key=key):
                if key in {("issues", "closed"), ("pull_request", "merged"), ("issues", "reopened")} \
                        or key[0] in {"schedule", "workflow_dispatch"}:
                    self.assertNotIn("adopt", transitions)
                else:
                    self.assertEqual(transitions[0], "adopt")

    def test_anOpenedIssueIsAdopted(self):
        self.assertEqual(ps.route("issues", {"action": "opened"}), ("adopt",))

    def test_theScheduleAndADispatchSweep(self):
        self.assertEqual(ps.route("schedule", {}), (ps.SWEEP,))
        self.assertEqual(ps.route("workflow_dispatch", {}), (ps.SWEEP,))

    def test_anEventWithoutARouteIsAnError(self):
        with self.assertRaisesRegex(ps.ProjectError, "no route for the event issues, action labeled"):
            ps.route("issues", {"action": "labeled"})

    def test_everyTriggerOfTheWorkflowHasARoute(self):
        """The workflow's `types: [...]` of each event, and its schedule and dispatch, are exactly ROUTES' keys."""
        text = WORKFLOW.read_text(encoding="utf-8")
        triggers = set()
        for event, types in re.findall(r"^  (\w+):\n    types: \[([^\]]*)\]", text, re.MULTILINE):
            triggers |= {(event, action.strip()) for action in types.split(",")}
        for event in ("schedule", "workflow_dispatch"):
            self.assertRegex(text, rf"(?m)^  {event}:")
            triggers.add((event, None))
        self.assertEqual(triggers, set(ps.ROUTES) - {("pull_request", "merged")})


def projectResponse(options=ps.STATUSES, field=True, project=True, owner=True):
    """A PROJECT_QUERY response, its parts present as asked."""
    if not owner:
        return {"repositoryOwner": None}
    if not project:
        return {"repositoryOwner": {"projectV2": None}}
    fieldNode = {"id": "FIELD", "options": [{"id": f"OPT-{name}", "name": name} for name in options]} if field else {}
    return {"repositoryOwner": {"projectV2": {"id": "PROJECT", "field": fieldNode}}}


class ProjectLookupTest(unittest.TestCase):
    def test_theOptionsAreFoundByName(self):
        project = ps.parseProject("org", 3, projectResponse(options=reversed(ps.STATUSES + ("Backlog",))))
        self.assertEqual((project.id, project.statusFieldId), ("PROJECT", "FIELD"))
        self.assertEqual(project.optionIds[IN_REVIEW], "OPT-In Review")

    def test_aMissingOwner(self):
        with self.assertRaisesRegex(ps.ProjectError, "no user or organization org"):
            ps.parseProject("org", 3, projectResponse(owner=False))

    def test_aMissingProject(self):
        with self.assertRaisesRegex(ps.ProjectError, "org has no project number 3"):
            ps.parseProject("org", 3, projectResponse(project=False))

    def test_aMissingField(self):
        with self.assertRaisesRegex(ps.ProjectError, "no single-select field 'Status'"):
            ps.parseProject("org", 3, projectResponse(field=False))

    def test_missingOptionsAreNamed(self):
        with self.assertRaisesRegex(ps.ProjectError, r"lacks the options 'Blocked', 'In Review' \(scripts/"):
            ps.parseProject("org", 3, projectResponse(options=(TODO, "In progress", IN_PROGRESS, DONE)))


class FakeGitHub:
    """A GraphQL transport over one project: issues by number, each with its project status (absent: not in the
    project) and its facts, and pull requests by node id with the issues they close. It answers the script's
    queries from that state and applies its mutations to it."""

    def __init__(self, issues, pullRequests=None, pageSize=100):
        # number -> dict(status=..., inProject=..., state=..., assignees=..., blockers=[...], prs=[...],
        #                repository=... (default org/repo, the run's own))
        self.issues = issues
        self.pullRequests = pullRequests or {}
        self.pageSize = pageSize
        self.writes = []

    def issueNode(self, number):
        issue = self.issues[number]
        items = [{"id": f"ITEM-{number}", "project": {"id": "PROJECT"},
                  "status": {"name": issue["status"]} if issue.get("status") else None}] if issue["inProject"] else []
        return {"id": f"ISSUE-{number}", "number": number, "state": issue.get("state", "OPEN"),
                "repository": {"nameWithOwner": issue.get("repository", "org/repo")},
                "assignees": {"totalCount": issue.get("assignees", 0)},
                "blockedBy": {"nodes": [{"state": state} for state in issue.get("blockers", ())]},
                "closedByPullRequestsReferences": {"nodes": [{"state": "OPEN", "isDraft": draft}
                                                             for draft in issue.get("prs", ())]},
                "projectItems": {"nodes": items}}

    def __call__(self, query, **variables):
        if query is ps.PROJECT_QUERY:
            return projectResponse()
        if query is ps.ISSUE_QUERY:
            return {"node": self.issueNode(int(variables["id"].removeprefix("ISSUE-")))}
        if query is ps.PULL_REQUEST_QUERY:
            closes = self.pullRequests[variables["id"]]
            return {"node": {"closingIssuesReferences": {"nodes": [self.issueNode(number) for number in closes]}}}
        if query is ps.ITEMS_QUERY:
            held = [number for number, issue in sorted(self.issues.items()) if issue["inProject"]]
            start = int(variables["after"] or 0)
            page = held[start:start + self.pageSize]
            nodes = [{"id": f"ITEM-{number}", "status": self.issueNode(number)["projectItems"]["nodes"][0]["status"],
                      "content": self.issueNode(number)} for number in page]
            nodes.append({"id": "ITEM-draft", "status": None, "content": {}})  # a draft issue: no subject
            end = start + len(page)
            return {"node": {"items": {"nodes": nodes,
                                       "pageInfo": {"hasNextPage": end < len(held), "endCursor": str(end)}}}}
        if query is ps.REPOSITORY_ISSUES_QUERY:
            assert (variables["owner"], variables["name"]) == ("org", "repo"), variables
            open_ = [number for number, issue in sorted(self.issues.items())
                     if issue.get("state", "OPEN") == "OPEN" and issue.get("repository", "org/repo") == "org/repo"]
            start = int(variables["after"] or 0)
            page = open_[start:start + self.pageSize]
            end = start + len(page)
            return {"repository": {"issues": {"nodes": [self.issueNode(number) for number in page],
                                              "pageInfo": {"hasNextPage": end < len(open_), "endCursor": str(end)}}}}
        if query is ps.ADD_ITEM:
            assert variables["project"] == "PROJECT", variables
            number = int(variables["content"].removeprefix("ISSUE-"))
            assert not self.issues[number]["inProject"], f"#{number} is in the project already"
            self.issues[number]["inProject"] = True
            self.issues[number]["status"] = None
            self.writes.append((number, "added"))
            return {"addProjectV2ItemById": {"item": {"id": f"ITEM-{number}"}}}
        if query is ps.SET_STATUS:
            self.assertSetStatus(variables)
            number = int(variables["item"].removeprefix("ITEM-"))
            self.issues[number]["status"] = variables["option"].removeprefix("OPT-")
            self.writes.append((number, self.issues[number]["status"]))
            return {}
        raise AssertionError(f"unexpected query {query[:60]!r}")

    @staticmethod
    def assertSetStatus(variables):
        assert (variables["project"], variables["field"]) == ("PROJECT", "FIELD"), variables


def issueEvent(action, number):
    return {"action": action, "issue": {"node_id": f"ISSUE-{number}"}}


def pullRequestEvent(action, nodeId, merged=False):
    return {"action": action, "pull_request": {"node_id": nodeId, "merged": merged}}


class RunTest(unittest.TestCase):
    def run_(self, github, eventName, event, dryRun=False):
        lines = []
        changed = ps.run(github, "org", 3, eventName, event, dryRun, out=lines.append, repository="org/repo")
        return changed, lines

    def test_assigningAnIssueStartsIt(self):
        github = FakeGitHub({7: {"status": TODO, "inProject": True, "assignees": 1}})
        changed, lines = self.run_(github, "issues", issueEvent("assigned", 7))
        self.assertEqual((changed, github.writes), (1, [(7, IN_PROGRESS)]))
        self.assertEqual(lines, ["#7: Todo -> In Progress (assigned)"])

    def test_aSecondRunWritesNothing(self):
        github = FakeGitHub({7: {"status": TODO, "inProject": True, "assignees": 1}})
        self.run_(github, "issues", issueEvent("assigned", 7))
        self.assertEqual(self.run_(github, "issues", issueEvent("assigned", 7)), (0, []))
        self.assertEqual(github.writes, [(7, IN_PROGRESS)])

    def test_anAssignedIssueOutsideTheProjectIsAddedInProgress(self):
        github = FakeGitHub({7: {"status": None, "inProject": False, "assignees": 1}})
        changed, lines = self.run_(github, "issues", issueEvent("assigned", 7))
        self.assertEqual((changed, github.writes), (1, [(7, "added"), (7, IN_PROGRESS)]))
        self.assertEqual(lines, ["#7: not in the project -> In Progress (adopt)"])
        self.assertEqual(self.run_(github, "issues", issueEvent("assigned", 7)), (0, []))

    def test_anOpenedIssueIsAddedReadyToTake(self):
        github = FakeGitHub({7: {"status": None, "inProject": False}, 8: {"inProject": False, "blockers": ["OPEN"]}})
        self.run_(github, "issues", issueEvent("opened", 7))
        self.run_(github, "issues", issueEvent("opened", 8))
        self.assertEqual(github.writes, [(7, "added"), (7, TODO), (8, "added"), (8, BLOCKED)])

    def test_anItemWithoutAStatusGetsOneWithoutBeingAddedAgain(self):
        github = FakeGitHub({7: {"status": None, "inProject": True, "assignees": 1}})
        changed, lines = self.run_(github, "issues", issueEvent("assigned", 7))
        self.assertEqual((changed, github.writes), (1, [(7, IN_PROGRESS)]))
        self.assertEqual(lines, ["#7: no status -> In Progress (adopt)"])

    def test_aDryRunAddsNothing(self):
        github = FakeGitHub({7: {"status": None, "inProject": False, "assignees": 1}})
        changed, lines = self.run_(github, "issues", issueEvent("assigned", 7), dryRun=True)
        self.assertEqual((changed, github.writes), (1, []))
        self.assertEqual(lines, ["#7: not in the project -> In Progress (adopt) [dry run]"])

    def test_aDryRunWritesNothing(self):
        github = FakeGitHub({7: {"status": TODO, "inProject": True, "assignees": 1}})
        changed, lines = self.run_(github, "issues", issueEvent("assigned", 7), dryRun=True)
        self.assertEqual((changed, github.writes), (1, []))
        self.assertEqual(lines, ["#7: Todo -> In Progress (assigned) [dry run]"])

    def test_unassigningReturnsAnIssueToBlockedWhileABlockerIsOpen(self):
        github = FakeGitHub({7: {"status": IN_PROGRESS, "inProject": True, "blockers": ["CLOSED", "OPEN"]}})
        self.run_(github, "issues", issueEvent("unassigned", 7))
        self.assertEqual(github.writes, [(7, BLOCKED)])

    def test_aReadyPullRequestPutsEachIssueItClosesInReview(self):
        github = FakeGitHub({7: {"status": IN_PROGRESS, "inProject": True, "prs": [False]},
                             8: {"status": BLOCKED, "inProject": True, "prs": [False]},
                             9: {"status": TODO, "inProject": False, "prs": [False]},
                             10: {"status": DONE, "inProject": True, "state": "CLOSED", "prs": [False]}},
                            pullRequests={"PR-1": [7, 8, 9, 10]})
        self.run_(github, "pull_request", pullRequestEvent("opened", "PR-1"))
        self.assertEqual(github.writes, [(9, "added"), (9, IN_REVIEW), (7, IN_REVIEW), (8, IN_REVIEW)])

    def test_aPullRequestClosingAnotherRepositorysIssueAddsNothing(self):
        """`Closes other/repo#9` is among a pull request's closing issues: the board takes only org/repo's."""
        github = FakeGitHub({7: {"inProject": False, "prs": [False]},
                             9: {"inProject": False, "prs": [False], "repository": "other/repo"}},
                            pullRequests={"PR-1": [7, 9]})
        changed, lines = self.run_(github, "pull_request", pullRequestEvent("opened", "PR-1"))
        self.assertEqual((changed, github.writes), (1, [(7, "added"), (7, IN_REVIEW)]))
        self.assertEqual(lines, ["#7: not in the project -> In Review (adopt)"])

    def test_anotherRepositorysIssueOnTheBoardMovesAsBefore(self):
        """Another repository's issue someone put on the board moves like the repository's own: only adding one
        is the repository's alone."""
        github = FakeGitHub({8: {"status": TODO, "inProject": True, "prs": [False], "repository": "other/repo"},
                             9: {"status": None, "inProject": True, "prs": [True], "repository": "Other/Repo"}},
                            pullRequests={"PR-1": [8, 9]})
        self.run_(github, "pull_request", pullRequestEvent("opened", "PR-1"))
        self.assertEqual(github.writes, [(9, IN_PROGRESS), (8, IN_REVIEW)])

    def test_aDraftPullRequestLeavesTheIssueInProgress(self):
        github = FakeGitHub({7: {"status": IN_PROGRESS, "inProject": True, "prs": [True]}},
                            pullRequests={"PR-1": [7]})
        self.assertEqual(self.run_(github, "pull_request", pullRequestEvent("opened", "PR-1")), (0, []))

    def test_aPullRequestClosedUnmergedReturnsTheIssueToInProgress(self):
        github = FakeGitHub({7: {"status": IN_REVIEW, "inProject": True, "prs": []}}, pullRequests={"PR-1": [7]})
        self.run_(github, "pull_request", pullRequestEvent("closed", "PR-1"))
        self.assertEqual(github.writes, [(7, IN_PROGRESS)])

    def test_aMergedPullRequestQueriesNothingBeyondTheProject(self):
        github = FakeGitHub({7: {"status": IN_REVIEW, "inProject": True, "prs": []}}, pullRequests={})
        self.assertEqual(self.run_(github, "pull_request", pullRequestEvent("closed", "PR-1", merged=True)),
                         (0, []))

    def test_theSweepBlocksAndUnblocksAcrossPages(self):
        github = FakeGitHub({1: {"status": TODO, "inProject": True, "blockers": ["OPEN"]},
                             2: {"status": BLOCKED, "inProject": True, "blockers": ["CLOSED"]},
                             3: {"status": IN_PROGRESS, "inProject": True, "blockers": ["OPEN"]},
                             4: {"status": IN_REVIEW, "inProject": True},
                             5: {"status": DONE, "inProject": True, "state": "CLOSED"},
                             6: {"status": BLOCKED, "inProject": True, "blockers": ["OPEN"]},
                             7: {"status": None, "inProject": False},
                             8: {"status": TODO, "inProject": True, "assignees": 1, "repository": "other/repo"}},
                            pageSize=2)
        changed, _ = self.run_(github, "schedule", {})
        self.assertEqual((changed, github.writes), (4, [(1, BLOCKED), (2, TODO), (8, IN_PROGRESS), (7, "added"),
                                                        (7, TODO)]))
        self.assertEqual(self.run_(github, "schedule", {}), (0, []))

    def test_theSweepAdoptsTheRepositorysOpenIssuesAcrossPages(self):
        github = FakeGitHub({1: {"inProject": False},
                             2: {"inProject": False, "assignees": 1},
                             3: {"inProject": False, "prs": [False]},
                             4: {"inProject": False, "state": "CLOSED"},
                             5: {"status": TODO, "inProject": True},
                             6: {"inProject": False, "blockers": ["OPEN"]}},
                            pageSize=2)
        changed, lines = self.run_(github, "schedule", {})
        self.assertEqual(github.writes, [(1, "added"), (1, TODO), (2, "added"), (2, IN_PROGRESS),
                                         (3, "added"), (3, IN_REVIEW), (6, "added"), (6, BLOCKED)])
        self.assertEqual((changed, len(lines)), (4, 4))
        self.assertEqual(self.run_(github, "schedule", {}), (0, []))

    def test_theSweepStartsAnAssignedIssueWhoseEventWasLost(self):
        github = FakeGitHub({7: {"status": TODO, "inProject": True, "assignees": 1},
                             8: {"status": BLOCKED, "inProject": True, "prs": [False], "blockers": ["OPEN"]}})
        self.run_(github, "schedule", {})
        self.assertEqual(github.writes, [(7, IN_PROGRESS), (8, IN_REVIEW)])

    def test_aRunWithoutARepositoryIsAnError(self):
        """Without the repository a run cannot tell which issues it may add: it stops before any request."""
        for eventName, event in (("schedule", {}), ("issues", issueEvent("assigned", 7))):
            github = FakeGitHub({7: {"status": TODO, "inProject": True, "assignees": 1}})
            with self.subTest(eventName=eventName), self.assertRaisesRegex(ps.ProjectError, "--repository"):
                ps.run(github, "org", 3, eventName, event, out=lambda line: None)
            self.assertEqual(github.writes, [])

    def test_aReopenedIssueIsReadyAndBlocksItsDependents(self):
        github = FakeGitHub({1: {"status": DONE, "inProject": True},
                             2: {"status": TODO, "inProject": True, "blockers": ["OPEN"]}})
        self.run_(github, "issues", issueEvent("reopened", 1))
        self.assertEqual(github.writes, [(1, TODO), (2, BLOCKED)])

    def test_aClosedIssueUnblocksItsDependents(self):
        github = FakeGitHub({1: {"status": DONE, "inProject": True, "state": "CLOSED"},
                             2: {"status": BLOCKED, "inProject": True, "blockers": ["CLOSED"]}})
        self.run_(github, "issues", issueEvent("closed", 1))
        self.assertEqual(github.writes, [(2, TODO)])


class RepositoryTest(unittest.TestCase):
    def test_aRepositoryIsOwnerSlashName(self):
        self.assertEqual(ps.splitRepository("contour-terminal/isoline"), ("contour-terminal", "isoline"))

    def test_anythingElseIsAnError(self):
        for text in ("isoline", "a/b/c", "/isoline", "contour-terminal/"):
            with self.subTest(text=text), self.assertRaisesRegex(ps.ProjectError, "owner/name"):
                ps.splitRepository(text)


class MainTest(unittest.TestCase):
    def test_withoutATokenItFailsBeforeAnyRequest(self):
        environment = {key: value for key, value in os.environ.items() if key != "GH_TOKEN"}
        result = subprocess.run([sys.executable, "-I", str(SCRIPT), "--owner", "org", "--number", "3"],
                                capture_output=True, text=True, env=environment)
        self.assertEqual(result.returncode, 2)
        self.assertIn("GH_TOKEN is not set", result.stderr)


if __name__ == "__main__":
    unittest.main()
