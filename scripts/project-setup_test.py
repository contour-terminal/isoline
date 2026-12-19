#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Self-test of project-setup.py: the plan from a new project, an adopted one and a configured one, and a whole
--apply against a fake organization that converges and then plans nothing: offline."""

import copy
import importlib.util
import itertools
import pathlib
import sys
import unittest

SCRIPT = pathlib.Path(__file__).resolve().parent / "project-setup.py"


def loadProjectSetup():
    """Loads project-setup.py by path: its name is not an importable module name."""
    sys.dont_write_bytecode = True  # leave no __pycache__ in the source tree
    spec = importlib.util.spec_from_file_location("project_setup", SCRIPT)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


setup = loadProjectSetup()
status = setup.status

# The fields a new project has, in GitHub's order.
NEW_FIELDS = ("Title", "Assignees", "Status", "Labels", "Linked pull requests", "Milestone", "Repository",
              "Reviewers", "Parent issue", "Sub-issues progress")


class FakeOrganization:
    """A GraphQL transport over an organization with one repository and its projects, as GitHub creates and
    changes them: a new project has the Status options Todo, In Progress and Done and one table view, View 1,
    and a view lists its visible fields in the project's field order."""

    def __init__(self):
        self.projects = {}
        self.ids = itertools.count(1)
        self.mutations = []

    def newId(self, prefix):
        return f"{prefix}{next(self.ids)}"

    def createProject(self, title):
        fields = [{"id": f"F-{name}", "name": name} for name in NEW_FIELDS]
        fields[NEW_FIELDS.index("Status")]["options"] = [
            {"id": self.newId("O"), "name": name, "color": color, "description": ""}
            for name, color in (("Todo", "GREEN"), ("In Progress", "YELLOW"), ("Done", "PURPLE"))]
        project = {"id": self.newId("P"), "number": len(self.projects) + 1, "title": title, "closed": False,
                   "public": False, "shortDescription": None, "readme": None, "repositories": {"nodes": []},
                   "fields": {"nodes": fields}, "views": {"nodes": []}, "workflows": {"nodes": [
                       {"name": "Item closed", "enabled": True}]}}
        project["url"] = f"https://github.com/orgs/org/projects/{project['number']}"
        self.projects[project["id"]] = project
        self.addView(project, "View 1", "TABLE_LAYOUT", ["F-Title", "F-Assignees", "F-Status"])
        return project

    def addView(self, project, name, layout, fieldIds):
        view = {"id": self.newId("V"), "number": len(project["views"]["nodes"]) + 1, "name": name, "layout": layout,
                "filter": None, "fields": {"nodes": []}}
        project["views"]["nodes"].append(view)
        self.setVisible(project, view, fieldIds)
        return view

    @staticmethod
    def setVisible(project, view, fieldIds):
        view["fields"]["nodes"] = [{"id": field["id"], "name": field["name"]}
                                   for field in project["fields"]["nodes"] if field["id"] in fieldIds]

    def view(self, viewId):
        return next((project, view) for project in self.projects.values() for view in project["views"]["nodes"]
                    if view["id"] == viewId)

    def __call__(self, query, **variables):
        if query is setup.OWNER_QUERY:
            nodes = [{"id": project["id"], "title": project["title"], "closed": project["closed"]}
                     for project in self.projects.values()]
            return {"organization": {"id": "ORG", "projectsV2": {"nodes": nodes}}, "repository": {"id": "REPO"}}
        if query is setup.PROJECT_STATE:
            return {"node": copy.deepcopy(self.projects[variables["id"]])}
        self.mutations.append(query)
        if query is setup.CREATE_PROJECT:
            return {"createProjectV2": {"projectV2": {"id": self.createProject(variables["title"])["id"]}}}
        if query is setup.UPDATE_PROJECT:
            changes = dict(variables["input"])
            self.projects[changes.pop("projectId")].update(changes)
            return {}
        if query is setup.LINK_REPOSITORY:
            self.projects[variables["project"]]["repositories"]["nodes"].append({"id": variables["repository"]})
            return {}
        if query is setup.UPDATE_FIELD:
            field = next(field for project in self.projects.values() for field in project["fields"]["nodes"]
                         if field["id"] == variables["field"])
            field["options"] = [dict(option, id=option.get("id") or self.newId("O")) for option in variables["options"]]
            return {}
        if query is setup.CREATE_VIEW:
            changes = variables["input"]
            view = self.addView(self.projects[changes["projectId"]], changes["name"], changes["layout"],
                                changes["configuration"]["visibleFieldIds"])
            return {"createProjectV2View": {"projectV2View": {"id": view["id"]}}}
        if query is setup.UPDATE_VIEW:
            changes = dict(variables["input"])
            project, view = self.view(changes.pop("viewId"))
            if "configuration" in changes:
                self.setVisible(project, view, changes.pop("configuration")["visibleFieldIds"])
            view.update(changes)
            return {}
        raise AssertionError(f"unexpected query {query[:60]!r}")


def run(organization, apply):
    lines = []
    project = setup.setup(organization, "org", "repo", apply, out=lines.append)
    return project, lines


class SetupTest(unittest.TestCase):
    def test_theStatusOptionsAreTheAutomations(self):
        self.assertEqual(setup.OPTION_NAMES, status.STATUSES)

    def test_aDryRunWithoutAProjectCreatesNothing(self):
        organization = FakeOrganization()
        project, lines = run(organization, apply=False)
        self.assertIsNone(project)
        self.assertEqual(lines[0], "create the project 'Isoline' in org [dry run]")
        self.assertEqual(organization.mutations, [])

    def test_applyCreatesAndConfiguresAProjectThatThenPlansNothing(self):
        organization = FakeOrganization()
        project, lines = run(organization, apply=True)
        self.assertEqual(lines[:2], ["create the project 'Isoline' in org",
                                     "set the project's public, shortDescription, readme"])
        self.assertIn("rename the view 'View 1' to 'Roadmap'", lines)
        self.assertEqual([view["name"] for view in project["views"]["nodes"]], [view.name for view in setup.VIEWS])
        ready = next(view for view in project["views"]["nodes"] if view["name"] == "Ready to take")
        self.assertEqual(ready["filter"], "status:Todo -is:blocked no:assignee")
        self.assertEqual(project["repositories"]["nodes"], [{"id": "REPO"}])
        self.assertTrue(project["public"])
        mutations = len(organization.mutations)
        self.assertEqual(run(organization, apply=True)[1], ["the project is configured; nothing to do"])
        self.assertEqual(len(organization.mutations), mutations)

    def test_theStatusOptionsKeepTheIdsOfTheNamesTheyKeep(self):
        options = [{"id": "A", "name": "Todo", "color": "GREEN", "description": ""},
                   {"id": "B", "name": "Backlog", "color": "GRAY", "description": ""},
                   {"id": "C", "name": "Done", "color": "PURPLE", "description": ""}]
        result = setup.statusOptionsInput(options)
        self.assertEqual([option["name"] for option in result], list(status.STATUSES))
        self.assertEqual([option.get("id") for option in result], ["A", None, None, None, "C"])

    def test_configuredStatusOptionsNeedNothing(self):
        options = [{"id": name, "name": name, "color": color, "description": description}
                   for name, color, description in setup.STATUS_OPTIONS]
        self.assertIsNone(setup.statusOptionsInput(options))

    def test_anAdoptedProjectLosesItsSpareOptionsByName(self):
        organization = FakeOrganization()
        project = organization.createProject("Isoline")
        project["fields"]["nodes"][NEW_FIELDS.index("Status")]["options"].append(
            {"id": "X", "name": "Backlog", "color": "GRAY", "description": ""})
        _, lines = run(organization, apply=False)
        self.assertIn("set the Status options to Todo, Blocked, In Progress, In Review, Done, removing Backlog "
                      "(their items lose their status) [dry run]", lines)
        self.assertEqual(organization.mutations, [])

    def test_aClosedProjectIsNotAdoptedAndTwoOpenOnesAreAnError(self):
        self.assertIsNone(setup.adopt([{"id": "P1", "title": "Isoline", "closed": True}]))
        self.assertEqual(setup.adopt([{"id": "P1", "title": "Isoline 2", "closed": False},
                                      {"id": "P2", "title": "Isoline", "closed": False}]), "P2")
        with self.assertRaisesRegex(status.ProjectError, "2 open projects are titled 'Isoline'"):
            setup.adopt([{"id": "P1", "title": "Isoline", "closed": False},
                         {"id": "P2", "title": "Isoline", "closed": False}])

    def test_aMissingFieldIsAnError(self):
        organization = FakeOrganization()
        project = organization.createProject("Isoline")
        project["fields"]["nodes"] = [field for field in project["fields"]["nodes"] if field["name"] != "Parent issue"]
        with self.assertRaisesRegex(status.ProjectError, "the project lacks the fields Parent issue"):
            run(organization, apply=False)

    def test_theUiStepsLinkTheirPages(self):
        project, _ = run(FakeOrganization(), apply=True)
        lines = setup.uiSteps(project)
        self.assertIn("  - By area: Group by: Labels.\n    https://github.com/orgs/org/projects/1/views/4", lines)
        self.assertEqual(lines[-1], "  The built-in workflows now: Item closed (on)")


if __name__ == "__main__":
    unittest.main()
