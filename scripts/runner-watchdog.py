#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Turns a kind of self-hosted runner's switch off when none of them is online (docs/ci.md, "Self-hosted runners").

With a kind's switch on (ci-plan.py's PLATFORMS: ISOLINE_SELF_HOSTED for Linux, ISOLINE_SELF_HOSTED_MACOS for the
Mac), a trusted run's jobs of that kind wait for one of its runners: with them all off, they wait in the queue up to
GitHub's 24 hours. Run every 10 minutes from a hosted runner, this judges each kind apart. It counts the checks in a row
that found no online runner carrying every label of the kind, in <switch>_MISSES, and at MISSES_TO_TURN_OFF turns that
kind's switch off and says so in an issue: a Mac that is off sends the macOS rows back to hosted runners and nothing
else. It never turns a switch on: a person does, once the machines are back.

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

MISSES_TO_TURN_OFF = 2


def loadPlatforms():
    """The kinds of runner of ours, their labels and switches: ci-plan.py's PLATFORMS, which routes the jobs."""
    path = pathlib.Path(__file__).resolve().parent / "ci-plan.py"
    spec = importlib.util.spec_from_file_location("ci_plan", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module.PLATFORMS


PLATFORMS = loadPlatforms()


def missesOf(switch):
    """The variable counting @p switch's kind's checks in a row without a runner online."""
    return f"{switch}_MISSES"


def issueTitle(kind):
    return f"Self-hosted runners offline ({kind}): the switch was turned off"


def ours(runner, labels):
    """Whether @p runner can take a job asking for @p labels now: online, and carrying every one of them."""
    carried = {label["name"].lower() for label in runner.get("labels", [])}
    return runner.get("status") == "online" and {label.lower() for label in labels} <= carried


def watchKind(github, kind, platform, runners):
    """One check of one kind of runner (a row of PLATFORMS) against @p github, given its @p runners."""
    switch, misses = platform.switch, missesOf(platform.switch)
    if github.variable(switch) != "on":
        github.setVariable(misses, "0")
        print(f"{kind}: {switch} is not on, nothing to watch")
        return
    online = [runner["name"] for runner in runners if ours(runner, platform.labels)]
    if online:
        github.setVariable(misses, "0")
        print(f"{kind}: online: {', '.join(online)}")
        return
    try:
        count = int(github.variable(misses) or 0) + 1
    except ValueError:
        count = 1
    if count < MISSES_TO_TURN_OFF:
        github.setVariable(misses, str(count))
        print(f"{kind}: no runner online ({count} check(s) in a row); {switch} stays on for now")
        return
    github.setVariable(switch, "off")
    github.setVariable(misses, "0")
    body = (f"No runner carrying {', '.join(sorted(platform.labels))} was online for {count} checks in a row, so "
            f"the watchdog set `{switch}` to `off`: those jobs run hosted again, and the others are untouched. "
            f"Runs that waited for these runners need a re-run. Once the machines are back, "
            f"`gh variable set {switch} --body on` (docs/ci.md).")
    issues = github.openIssues(issueTitle(kind))
    if issues:
        github.comment(issues[0]["number"], body)
    else:
        github.createIssue(issueTitle(kind), body)
    print(f"::warning title=Self-hosted runners ({kind})::{body}")


def watch(github):
    """One check of every kind of runner of ours against @p github (variable, setVariable, runners, openIssues,
    comment, createIssue), each judged apart."""
    runners = github.runners()
    for kind, platform in PLATFORMS.items():
        watchKind(github, kind, platform, runners)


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
