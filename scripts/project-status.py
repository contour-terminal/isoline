#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Keeps the Status of the Isoline project's issues in step with the work on them (docs/project-board.md).

Run by .github/workflows/project-status.yml on an issue's or a pull request's event, every 30 minutes, and by
hand. What an event does to an issue is a row of TRANSITIONS: the statuses it moves an issue from, the facts
that must hold, and the status it moves the issue to. Which transitions an event runs is a row of ROUTES.

  adopt             an open issue of the repository that the project does not hold, or an open issue the project
                    holds without a status, is given the status its state calls for (CURRENT), added to the
                    project first where it is not there yet: In Review while a ready pull request closes it, In
                    Progress while it is assigned or any pull request closes it, else Todo (Blocked while a
                    blocker is open). Every event on an open issue, or on a pull request, adopts its issues first.
                    Another repository's issue, which a pull request may close, is never added; one somebody put
                    on the board moves like the repository's own.
  assigned          Todo, Blocked -> In Progress.
  unassigned        In Progress -> Todo (Blocked while a blocker is open), once nobody is assigned and no open
                    pull request closes the issue.
  reopened          any -> Todo or Blocked; then a sweep, since a reopened issue blocks its dependents again.
  pull-request-ready
                    a pull request opened, reopened or marked ready, not a draft: each issue it closes goes from
                    Todo, Blocked or In Progress -> In Review.
  pull-request-withdrawn
                    a pull request turned draft, or closed unmerged: each issue it closes goes from In Review ->
                    In Progress, once no ready pull request closes it.
  sweep             a closed issue, the schedule, a dispatch: every open issue of the project in Todo or Blocked,
                    or without a status, and every open issue of the repository the project does not hold yet ->
                    the status its state calls for (CURRENT). So an assignment or a pull request whose event run
                    was lost reaches the board at the next sweep. In Progress, In Review and Done are never
                    touched.

A closed issue's Done and a merged pull request's are the project's built-in workflows, never this script's.
Putting issues on the board is this script's (adopt), not a built-in workflow's, which GitHub's API can neither
set nor read back. A transition that finds the issue at its target writes nothing, so every run is idempotent.
The project's Status field and its options are looked up by name.

Usage: python3 -I scripts/project-status.py --owner <login> --number <project> [--repository <owner>/<name>]
                                            [--dry-run]
       reading the event as GitHub Actions passes it (GITHUB_EVENT_NAME, GITHUB_EVENT_PATH; without them it
       sweeps), the repository whose issues it adopts from --repository or GITHUB_REPOSITORY, and the
       token from GH_TOKEN: a GitHub App's installation token in CI, `gh auth token` by hand.
"""

import argparse
import dataclasses
import json
import os
import pathlib
import sys
import urllib.error
import urllib.request

API_URL = "https://api.github.com/graphql"

# The project's single-select field, and its options in board order.
STATUS_FIELD = "Status"
TODO = "Todo"
BLOCKED = "Blocked"
IN_PROGRESS = "In Progress"
IN_REVIEW = "In Review"
DONE = "Done"
STATUSES = (TODO, BLOCKED, IN_PROGRESS, IN_REVIEW, DONE)

# A transition's target that depends on the issue's blockers: Blocked while one is open, else Todo.
READY = "Todo, or Blocked while a blocker is open"

# A transition's target that depends on the work on the issue: what an issue whose every event was seen holds.
CURRENT = "In Review, In Progress, or else Todo or Blocked, by the issue's pull requests and assignees"

# Every status an item can hold, None (no status yet) included.
ANY_STATUS = frozenset({None, *STATUSES})

# How many of an issue's blockers, closing pull requests and project items a query reads. GitHub caps an
# issue's dependencies at 50, and the other two are far below their caps in practice.
PAGE = 50

ADOPT = "adopt"
SWEEP = "sweep"


class ProjectError(Exception):
    """The project, its Status field or an option is missing, or GitHub refused a request."""


@dataclasses.dataclass(frozen=True)
class Facts:
    """What a transition reads of one issue: its project status and the state around it."""

    status: str | None
    isOpen: bool
    hasOpenBlocker: bool = False
    assignees: int = 0
    openPullRequests: int = 0  # open pull requests that close it, drafts included
    readyPullRequests: int = 0  # the open ones that are not drafts
    isHeld: bool = True  # the project holds it, with a status or without one
    isLocal: bool = True  # an issue of the repository the run adopts for (--repository)


@dataclasses.dataclass(frozen=True)
class Transition:
    """A row of TRANSITIONS: an issue in one of @p fromStatuses for which @p guard holds moves to @p target."""

    fromStatuses: frozenset
    guard: object  # Facts -> bool
    target: str  # a status, READY or CURRENT


def isOpen(facts):
    return facts.isOpen


def isAdoptable(facts):
    """Open, and on the board already or the repository's own: no transition adds another repository's issue."""
    return facts.isOpen and (facts.isHeld or facts.isLocal)


def isUnclaimed(facts):
    """Nobody is on it any more: open, nobody assigned, and no open pull request (draft or not) closes it."""
    return facts.isOpen and facts.assignees == 0 and facts.openPullRequests == 0


def isInReview(facts):
    return facts.isOpen and facts.readyPullRequests > 0


def isBackInProgress(facts):
    return facts.isOpen and facts.readyPullRequests == 0


TRANSITIONS = {
    ADOPT: Transition(frozenset({None}), isAdoptable, CURRENT),
    "assigned": Transition(frozenset({TODO, BLOCKED}), isOpen, IN_PROGRESS),
    "unassigned": Transition(frozenset({IN_PROGRESS}), isUnclaimed, READY),
    "reopened": Transition(ANY_STATUS, isAdoptable, READY),
    "pull-request-ready": Transition(frozenset({TODO, BLOCKED, IN_PROGRESS}), isInReview, IN_REVIEW),
    "pull-request-withdrawn": Transition(frozenset({IN_REVIEW}), isBackInProgress, IN_PROGRESS),
    SWEEP: Transition(frozenset({None, TODO, BLOCKED}), isAdoptable, CURRENT),
}

# (event name, action) -> the transitions it runs, in order. An issue's transition applies to the event's issue,
# a pull request's to every issue it closes, the sweep to every issue of the project and every open one of the
# repository. A merged pull request's issues are closed, and the project's built-in workflow marks them Done. A
# reopened issue needs no adoption: its own transition takes an issue from any status, none included.
ROUTES = {
    ("issues", "opened"): (ADOPT,),
    ("issues", "assigned"): (ADOPT, "assigned"),
    ("issues", "unassigned"): (ADOPT, "unassigned"),
    ("issues", "reopened"): ("reopened", SWEEP),
    ("issues", "closed"): (SWEEP,),
    ("pull_request", "opened"): (ADOPT, "pull-request-ready"),
    ("pull_request", "reopened"): (ADOPT, "pull-request-ready"),
    ("pull_request", "ready_for_review"): (ADOPT, "pull-request-ready"),
    ("pull_request", "converted_to_draft"): (ADOPT, "pull-request-withdrawn"),
    ("pull_request", "closed"): (ADOPT, "pull-request-withdrawn"),
    ("pull_request", "merged"): (),
    ("schedule", None): (SWEEP,),
    ("workflow_dispatch", None): (SWEEP,),
}


def readyStatus(facts):
    """READY's status for an issue of @p facts."""
    return BLOCKED if facts.hasOpenBlocker else TODO


def currentStatus(facts):
    """CURRENT's status for an issue of @p facts: the one its assignees and pull requests call for."""
    if facts.readyPullRequests > 0:
        return IN_REVIEW
    if facts.assignees > 0 or facts.openPullRequests > 0:
        return IN_PROGRESS
    return readyStatus(facts)


# A target that depends on the issue -> the function that names its status.
DERIVED_TARGETS = {READY: readyStatus, CURRENT: currentStatus}


def decide(transition, facts):
    """The status @p transition moves an issue of @p facts to, or None when it stays where it is."""
    row = TRANSITIONS[transition]
    if facts.status not in row.fromStatuses or not row.guard(facts):
        return None
    target = DERIVED_TARGETS[row.target](facts) if row.target in DERIVED_TARGETS else row.target
    return None if target == facts.status else target


def routeKey(eventName, event):
    """The ROUTES key of an event: its name and action, a closed pull request's action `merged` if it was."""
    action = event.get("action")
    if eventName == "pull_request" and action == "closed" and event["pull_request"].get("merged"):
        action = "merged"
    return (eventName, action)


def route(eventName, event):
    """The transitions an event runs; a ProjectError for an event no row names (a trigger without its row)."""
    key = routeKey(eventName, event)
    if key not in ROUTES:
        raise ProjectError(f"no route for the event {key[0]}, action {key[1]}: add a row to ROUTES")
    return ROUTES[key]


# --- The project, its items and the facts of an issue, from GraphQL responses (pure).


@dataclasses.dataclass(frozen=True)
class Project:
    """The project's node id, its Status field's id, and each status's option id."""

    id: str
    statusFieldId: str
    optionIds: dict


def parseProject(owner, number, data):
    """The Project of a PROJECT_QUERY response; a ProjectError naming what is missing."""
    holder = data.get("repositoryOwner")
    if holder is None:
        raise ProjectError(f"no user or organization {owner}")
    project = holder.get("projectV2")
    if project is None:
        raise ProjectError(f"{owner} has no project number {number}")
    field = project.get("field")
    if not field or "options" not in field:
        raise ProjectError(f"project {owner}/{number} has no single-select field {STATUS_FIELD!r}")
    optionIds = {option["name"]: option["id"] for option in field["options"]}
    missing = [status for status in STATUSES if status not in optionIds]
    if missing:
        raise ProjectError(f"project {owner}/{number}'s {STATUS_FIELD} field lacks the options "
                           f"{', '.join(map(repr, missing))} (scripts/project-setup.py adds them)")
    return Project(project["id"], field["id"], optionIds)


def itemStatus(item):
    """The status an item holds, None when it holds none."""
    value = item.get("status")
    return value.get("name") if value else None


def issueFacts(issue, item, repository):
    """The Facts of an ISSUE_FIELDS node whose project item is @p item (None: the project does not hold it), on a
    run that adopts for the owner/name @p repository (GitHub's names ignore case)."""
    pullRequests = issue["closedByPullRequestsReferences"]["nodes"]
    return Facts(status=itemStatus(item) if item else None, isOpen=issue["state"] == "OPEN",
                 hasOpenBlocker=any(blocker["state"] == "OPEN" for blocker in issue["blockedBy"]["nodes"]),
                 assignees=issue["assignees"]["totalCount"],
                 openPullRequests=sum(1 for pr in pullRequests if pr["state"] == "OPEN"),
                 readyPullRequests=sum(1 for pr in pullRequests if pr["state"] == "OPEN" and not pr["isDraft"]),
                 isHeld=item is not None,
                 isLocal=issue["repository"]["nameWithOwner"].casefold() == repository.casefold())


@dataclasses.dataclass(frozen=True)
class Subject:
    """An issue a transition may move: its number, its node id, its item in the project (None while the project
    does not hold it), and its facts."""

    number: int
    issueId: str
    itemId: str | None
    facts: Facts


def issueSubject(issue, projectId, repository):
    """The Subject of an ISSUE_FIELDS node on a run that adopts for @p repository; its itemId is None, and its
    status None, where the project does not hold the issue."""
    item = next((item for item in issue["projectItems"]["nodes"] if item["project"]["id"] == projectId), None)
    return Subject(issue["number"], issue["id"], item["id"] if item else None, issueFacts(issue, item, repository))


def splitRepository(text):
    """The owner and the name of an `owner/name` repository; a ProjectError for anything else."""
    owner, slash, name = text.partition("/")
    if not owner or not slash or not name or "/" in name:
        raise ProjectError(f"{text!r} is no repository: give it as owner/name")
    return owner, name


# --- GraphQL.

STATUS_VALUE = "status: fieldValueByName(name: $statusField) { ... on ProjectV2ItemFieldSingleSelectValue { name } }"

ISSUE_FIELDS = f"""
fragment IssueFields on Issue {{
  id
  number
  state
  repository {{ nameWithOwner }}
  assignees {{ totalCount }}
  blockedBy(first: {PAGE}) {{ nodes {{ state }} }}
  closedByPullRequestsReferences(first: {PAGE}, includeClosedPrs: false) {{ nodes {{ state isDraft }} }}
  projectItems(first: {PAGE}) {{ nodes {{ id project {{ id }} {STATUS_VALUE} }} }}
}}"""

PROJECT_QUERY = """
query($owner: String!, $number: Int!, $statusField: String!) {
  repositoryOwner(login: $owner) {
    ... on ProjectV2Owner {
      projectV2(number: $number) {
        id
        field(name: $statusField) { ... on ProjectV2SingleSelectField { id options { id name } } }
      }
    }
  }
}"""

ISSUE_QUERY = ISSUE_FIELDS + """
query($id: ID!, $statusField: String!) { node(id: $id) { ... on Issue { ...IssueFields } } }"""

PULL_REQUEST_QUERY = ISSUE_FIELDS + f"""
query($id: ID!, $statusField: String!) {{
  node(id: $id) {{ ... on PullRequest {{ closingIssuesReferences(first: {PAGE}) {{ nodes {{ ...IssueFields }} }} }} }}
}}"""

ITEMS_QUERY = ISSUE_FIELDS + f"""
query($id: ID!, $after: String, $statusField: String!) {{
  node(id: $id) {{
    ... on ProjectV2 {{
      items(first: 100, after: $after) {{
        pageInfo {{ hasNextPage endCursor }}
        nodes {{ id {STATUS_VALUE} content {{ ... on Issue {{ ...IssueFields }} }} }}
      }}
    }}
  }}
}}"""

REPOSITORY_ISSUES_QUERY = ISSUE_FIELDS + """
query($owner: String!, $name: String!, $after: String, $statusField: String!) {
  repository(owner: $owner, name: $name) {
    issues(states: OPEN, first: 100, after: $after) {
      pageInfo { hasNextPage endCursor }
      nodes { ...IssueFields }
    }
  }
}"""

ADD_ITEM = """
mutation($project: ID!, $content: ID!) {
  addProjectV2ItemById(input: { projectId: $project, contentId: $content }) { item { id } }
}"""

SET_STATUS = """
mutation($project: ID!, $item: ID!, $field: ID!, $option: String!) {
  updateProjectV2ItemFieldValue(
    input: { projectId: $project, itemId: $item, fieldId: $field, value: { singleSelectOptionId: $option } }
  ) { projectV2Item { id } }
}"""


class GraphQL:
    """GitHub's GraphQL API with one token: call it with a query and its variables for the response's data."""

    def __init__(self, token, url=API_URL):
        self._token = token
        self._url = url

    def __call__(self, query, **variables):
        body = json.dumps({"query": query, "variables": variables}).encode("utf-8")
        request = urllib.request.Request(self._url, data=body, method="POST", headers={
            "Authorization": f"bearer {self._token}",
            "Content-Type": "application/json",
            "User-Agent": "isoline-project-status",
        })
        try:
            with urllib.request.urlopen(request, timeout=60) as response:
                document = json.load(response)
        except urllib.error.HTTPError as error:
            raise ProjectError(f"GitHub answered {error.code}: {error.read().decode('utf-8', 'replace')}") from error
        except urllib.error.URLError as error:
            raise ProjectError(f"GitHub is unreachable: {error.reason}") from error
        if document.get("errors"):
            raise ProjectError("; ".join(error.get("message", str(error)) for error in document["errors"]))
        return document["data"]


def loadProject(graphql, owner, number):
    return parseProject(owner, number, graphql(PROJECT_QUERY, owner=owner, number=number, statusField=STATUS_FIELD))


def issueSubjects(graphql, project, event, repository):
    """The event's issue."""
    data = graphql(ISSUE_QUERY, id=event["issue"]["node_id"], statusField=STATUS_FIELD)
    return [issueSubject(data["node"], project.id, repository)]


def pullRequestSubjects(graphql, project, event, repository):
    """The issues the event's pull request closes."""
    data = graphql(PULL_REQUEST_QUERY, id=event["pull_request"]["node_id"], statusField=STATUS_FIELD)
    return [issueSubject(issue, project.id, repository)
            for issue in data["node"]["closingIssuesReferences"]["nodes"]]


def projectSubjects(graphql, project, repository):
    """Every issue the project holds (its pull requests and draft issues are no subjects)."""
    subjects = []
    after = None
    while True:
        items = graphql(ITEMS_QUERY, id=project.id, after=after, statusField=STATUS_FIELD)["node"]["items"]
        for item in items["nodes"]:
            issue = item.get("content") or {}
            if "number" in issue:
                subjects.append(Subject(issue["number"], issue["id"], item["id"], issueFacts(issue, item, repository)))
        if not items["pageInfo"]["hasNextPage"]:
            return subjects
        after = items["pageInfo"]["endCursor"]


def repositorySubjects(graphql, project, repository):
    """Every open issue of @p repository that the project does not hold."""
    owner, name = splitRepository(repository)
    subjects = []
    after = None
    while True:
        issues = graphql(REPOSITORY_ISSUES_QUERY, owner=owner, name=name, after=after,
                         statusField=STATUS_FIELD)["repository"]["issues"]
        subjects += [subject for subject in (issueSubject(issue, project.id, repository) for issue in issues["nodes"])
                     if subject.itemId is None]
        if not issues["pageInfo"]["hasNextPage"]:
            return subjects
        after = issues["pageInfo"]["endCursor"]


def sweepSubjects(graphql, project, event, repository):
    """The sweep's issues: the project's, then the repository's open ones the project does not hold."""
    return projectSubjects(graphql, project, repository) + repositorySubjects(graphql, project, repository)


# Whose issues an event's transitions move, by event name; the sweep's are always sweepSubjects().
EVENT_SUBJECTS = {"issues": issueSubjects, "pull_request": pullRequestSubjects}


def subjectsOf(transition, eventName):
    """The function that finds the issues @p transition moves on an event named @p eventName."""
    return sweepSubjects if transition == SWEEP else EVENT_SUBJECTS[eventName]


def run(graphql, owner, number, eventName, event, dryRun=False, out=print, repository=None):
    """Runs the event's transitions on the project, adding an issue it holds not yet before its first status;
    returns the number of issues whose status changed. @p repository (owner/name) is the one whose issues it adds."""
    if repository is None:
        raise ProjectError("the board adopts only the repository's issues: give --repository or GITHUB_REPOSITORY")
    project = loadProject(graphql, owner, number)
    changed = 0
    for transition in route(eventName, event):
        for subject in subjectsOf(transition, eventName)(graphql, project, event, repository):
            target = decide(transition, subject.facts)
            if target is None:
                continue
            origin = "not in the project" if subject.itemId is None else subject.facts.status or "no status"
            out(f"#{subject.number}: {origin} -> {target} ({transition})" + (" [dry run]" if dryRun else ""))
            if not dryRun:
                itemId = subject.itemId
                if itemId is None:
                    itemId = graphql(ADD_ITEM, project=project.id, content=subject.issueId)["addProjectV2ItemById"][
                        "item"]["id"]
                graphql(SET_STATUS, project=project.id, item=itemId, field=project.statusFieldId,
                        option=project.optionIds[target])
            changed += 1
    return changed


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--owner", required=True, help="the project's owner: an organization or a user")
    parser.add_argument("--number", required=True, type=int, help="the project's number")
    parser.add_argument("--repository", default=os.environ.get("GITHUB_REPOSITORY"),
                        help="the owner/name repository whose issues it adopts "
                             "(default: GITHUB_REPOSITORY)")
    parser.add_argument("--dry-run", action="store_true", help="print the changes, write none")
    arguments = parser.parse_args()
    token = os.environ.get("GH_TOKEN")
    if not token:
        print("::error::GH_TOKEN is not set", file=sys.stderr)
        return 2
    eventName = os.environ.get("GITHUB_EVENT_NAME", "workflow_dispatch")
    eventPath = os.environ.get("GITHUB_EVENT_PATH", "")
    event = json.loads(pathlib.Path(eventPath).read_text(encoding="utf-8")) if eventPath else {}
    try:
        changed = run(GraphQL(token), arguments.owner, arguments.number, eventName, event, arguments.dry_run,
                      repository=arguments.repository)
    except ProjectError as error:
        print(f"::error::{error}", file=sys.stderr)
        return 1
    print(f"{changed} issue(s) {'would change' if arguments.dry_run else 'changed'} status")
    return 0


if __name__ == "__main__":
    sys.exit(main())
