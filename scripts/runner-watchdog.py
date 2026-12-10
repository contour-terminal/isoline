#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Turns the self-hosted runners' switch off when none of them is online (docs/ci.md, "Self-hosted runners").

With ISOLINE_SELF_HOSTED on, a trusted run's plan, and every required check behind it, waits for one of our runners:
with every machine of ours off, they wait in the queue up to GitHub's 24 hours. Run every 10 minutes from a hosted
runner, this counts the checks in a row that found no online runner carrying every label our Linux jobs ask for
(ci-plan.py's SELF_HOSTED_RUNNER), in the variable ISOLINE_SELF_HOSTED_MISSES; at MISSES_TO_TURN_OFF it turns the
switch off and says so in an issue. It never turns the switch on: a person does, once the machines are back.

Usage: python3 -I scripts/runner-watchdog.py, reading GITHUB_REPOSITORY, GITHUB_API_URL, ADMIN_TOKEN (Administration:
read and Variables: read and write, the project App's) and ISSUES_TOKEN (the run's, with issues: write).
"""

import importlib.util
import json
import os
import pathlib
import sys
import urllib.error
import urllib.parse
import urllib.request

SWITCH = "ISOLINE_SELF_HOSTED"
MISSES = "ISOLINE_SELF_HOSTED_MISSES"
MISSES_TO_TURN_OFF = 2
ISSUE_TITLE = "Self-hosted runners offline: the switch was turned off"


def selfHostedLabels():
    """The labels every Linux job of ours asks for: ci-plan.py's, which routes them."""
    path = pathlib.Path(__file__).resolve().parent / "ci-plan.py"
    spec = importlib.util.spec_from_file_location("ci_plan", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return {label.lower() for label in module.SELF_HOSTED_RUNNER}


REQUIRED_LABELS = selfHostedLabels()


def ours(runner):
    """Whether @p runner can take our Linux jobs now: online, and carrying every label they ask for."""
    labels = {label["name"].lower() for label in runner.get("labels", [])}
    return runner.get("status") == "online" and REQUIRED_LABELS <= labels


def watch(github):
    """One check against @p github (variable, setVariable, runners, openIssues, comment, createIssue)."""
    if github.variable(SWITCH) != "on":
        github.setVariable(MISSES, "0")
        print(f"{SWITCH} is not on: nothing to watch")
        return
    online = [runner["name"] for runner in github.runners() if ours(runner)]
    if online:
        github.setVariable(MISSES, "0")
        print(f"online: {', '.join(online)}")
        return
    try:
        misses = int(github.variable(MISSES) or 0) + 1
    except ValueError:
        misses = 1
    if misses < MISSES_TO_TURN_OFF:
        github.setVariable(MISSES, str(misses))
        print(f"no runner of ours online ({misses} check(s) in a row); the switch stays on for now")
        return
    github.setVariable(SWITCH, "off")
    github.setVariable(MISSES, "0")
    body = (f"No runner carrying {', '.join(sorted(REQUIRED_LABELS))} was online for {misses} checks in a row, so "
            f"the watchdog set `{SWITCH}` to `off`: every job runs hosted again. Runs that waited for our runners "
            f"need a re-run. Once the machines are back, `gh variable set {SWITCH} --body on` (docs/ci.md).")
    issues = github.openIssues(ISSUE_TITLE)
    if issues:
        github.comment(issues[0]["number"], body)
    else:
        github.createIssue(ISSUE_TITLE, body)
    print(f"::warning title=Self-hosted runners::{body}")


class GitHub:
    """The API calls watch makes: the admin token for runners and variables, the run's for issues."""

    def __init__(self, api, repository, adminToken, issuesToken):
        self.api, self.repository = api, repository
        self.base, self.adminToken, self.issuesToken = f"{api}/repos/{repository}", adminToken, issuesToken

    def call(self, method, path, token, payload=None, base=None):
        data = None if payload is None else json.dumps(payload).encode()
        request = urllib.request.Request(f"{base or self.base}{path}", data=data, method=method, headers={
            "Accept": "application/vnd.github+json", "Authorization": f"Bearer {token}",
            "X-GitHub-Api-Version": "2022-11-28"})
        with urllib.request.urlopen(request, timeout=30) as response:
            text = response.read()
            return json.loads(text) if text else None

    def variable(self, name):
        try:
            return self.call("GET", f"/actions/variables/{name}", self.adminToken)["value"]
        except urllib.error.HTTPError as error:
            if error.code == 404:
                return None
            raise

    def setVariable(self, name, value):
        try:
            self.call("PATCH", f"/actions/variables/{name}", self.adminToken, {"name": name, "value": value})
        except urllib.error.HTTPError as error:
            if error.code != 404:
                raise
            self.call("POST", "/actions/variables", self.adminToken, {"name": name, "value": value})

    def runners(self):
        return self.call("GET", "/actions/runners?per_page=100", self.adminToken)["runners"]

    def openIssues(self, title):
        # Searched by its title, not listed: the repository holds more open issues than a page.
        query = urllib.parse.quote(f'repo:{self.repository} is:issue is:open in:title "{title}"')
        found = self.call("GET", f"/search/issues?q={query}", self.issuesToken, base=self.api)["items"]
        return [issue for issue in found if issue["title"] == title]

    def comment(self, number, body):
        self.call("POST", f"/issues/{number}/comments", self.issuesToken, {"body": body})

    def createIssue(self, title, body):
        self.call("POST", "/issues", self.issuesToken, {"title": title, "body": body})


def main():
    watch(GitHub(os.environ.get("GITHUB_API_URL", "https://api.github.com"), os.environ["GITHUB_REPOSITORY"],
                 os.environ["ADMIN_TOKEN"], os.environ["ISSUES_TOKEN"]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
