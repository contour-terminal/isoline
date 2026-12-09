#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Creates or adopts the organization's project "Isoline" and configures it (docs/project-board.md).

What the project should be is data: PROJECT_SETTINGS, STATUS_OPTIONS (the Status field's options, in board
order) and VIEWS. The script reads the project as it is, plans the mutations that close the difference, and
prints them; with --apply it runs them, reads the project again, and fails unless nothing is left to do. A
second run therefore plans nothing. A project of the title that exists, and is open, is adopted rather than
created again.

What GitHub's API cannot do (a view's grouping, the built-in workflows) is printed at the end as steps for the
web UI, with the workflows' current state.

Usage: python3 -I scripts/project-setup.py [--owner contour-terminal] [--repository isoline] [--apply]
       with a token of the `project` scope in GH_TOKEN (`GH_TOKEN=$(gh auth token)`).
"""

import argparse
import dataclasses
import importlib.util
import os
import pathlib
import sys

SCRIPTS = pathlib.Path(__file__).resolve().parent


def loadProjectStatus():
    """Loads project-status.py by path, for its statuses and its GraphQL client: its name is no module name."""
    sys.dont_write_bytecode = True  # leave no __pycache__ in the source tree
    spec = importlib.util.spec_from_file_location("project_status", SCRIPTS / "project-status.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


status = loadProjectStatus()

TITLE = "Isoline"

PROJECT_SETTINGS = {
    "public": True,
    "shortDescription": "Isoline's road to release: phases, their tasks, and who is on what.",
    "readme": (
        "Each phase is a Feature issue; its tasks are Task sub-issues, ordered by native blocked-by links.\n\n"
        "To pick up work, take an issue from the **Ready to take** view and assign yourself: the Status "
        "follows. How it works, and the automation that keeps the Status true: "
        "[docs/project-board.md](https://github.com/contour-terminal/isoline/blob/master/docs/project-board.md). "
        "How a change gets in: "
        "[CONTRIBUTING.md](https://github.com/contour-terminal/isoline/blob/master/CONTRIBUTING.md)."
    ),
}

# The Status field's options in board order: (name, color, description).
STATUS_OPTIONS = (
    (status.TODO, "GRAY", "Open and unblocked: ready to take"),
    (status.BLOCKED, "RED", "Waits on an open blocked-by issue"),
    (status.IN_PROGRESS, "YELLOW", "Assigned: someone is on it"),
    (status.IN_REVIEW, "BLUE", "A ready pull request closes it"),
    (status.DONE, "GREEN", "Closed"),
)
OPTION_NAMES = tuple(name for name, _, _ in STATUS_OPTIONS)


@dataclasses.dataclass(frozen=True)
class View:
    """A view of the project: its name, layout, filter, and visible fields by name."""

    name: str
    layout: str
    filter: str
    fields: tuple


VIEWS = (
    View("Roadmap", "TABLE_LAYOUT", "",
         ("Title", "Status", "Assignees", "Labels", "Sub-issues progress", "Linked pull requests")),
    View("Board", "BOARD_LAYOUT", "", ("Title", "Assignees", "Labels", "Parent issue")),
    View("Ready to take", "TABLE_LAYOUT", "status:Todo -is:blocked no:assignee", ("Title", "Labels", "Parent issue")),
    View("By area", "TABLE_LAYOUT", "", ("Title", "Status", "Assignees", "Labels")),
)

# The view a new project starts with, adopted as the first view of VIEWS of its layout that is missing.
DEFAULT_VIEW = "View 1"

# What only the web UI can do: (the view it concerns, or None for the project's workflows page; the step).
UI_STEPS = (
    ("Roadmap", "Group by: Parent issue (each phase's tasks under it); sort by Status."),
    ("By area", "Group by: Labels."),
    (None, "Auto-add to project: on, repository contour-terminal/isoline, filter `is:issue`."),
    (None, "Auto-add sub-issues to project: on (a phase's new tasks join it)."),
    (None, "Item added to project: off (it can overwrite the Status the automation sets on adding an issue; "
           "the sweep gives an item without one its Status)."),
    (None, "Item closed: on, set Status Done."),
    (None, "Pull request merged: on, set Status Done."),
    (None, "Item reopened: off (the automation sets Todo or Blocked instead)."),
    (None, "Pull request linked to issue: off (the automation sets In Review once the pull request is ready)."),
    (None, "Auto-archive items: on, filter `is:closed updated:<@today-14d`."),
)

# --- The plan (pure): the steps that make the project as configured, from what it is.


@dataclasses.dataclass(frozen=True)
class Step:
    """One change: what it does, in words, and the mutations that do it."""

    description: str
    perform: object  # GraphQL -> None


def statusOptionsInput(options):
    """The singleSelectOptions that make @p options (the field's, as read) STATUS_OPTIONS, keeping the id of each
    option whose name survives so that its items keep their status; None when they already are."""
    current = [(option["name"], option["color"], option["description"]) for option in options]
    if current == list(STATUS_OPTIONS):
        return None
    ids = {option["name"]: option["id"] for option in options}
    return [dict({"id": ids[name]} if name in ids else {}, name=name, color=color, description=description)
            for name, color, description in STATUS_OPTIONS]


def visibleFields(view, fieldIds):
    """The view configuration that shows @p view's fields."""
    return {"visibleFieldIds": [fieldIds[name] for name in view.fields]}


def viewDifference(view, current, fieldIds):
    """The updateProjectV2View arguments that make @p current (a view as read) @p view, or {} if it is."""
    difference = {}
    if current["layout"] != view.layout:
        difference["layout"] = view.layout
    if (current["filter"] or "") != view.filter:
        difference["filter"] = view.filter
    # GitHub lists a view's visible fields in the project's field order, whatever order they were set in.
    if {field["name"] for field in current["fields"]["nodes"]} != set(view.fields):
        difference["configuration"] = visibleFields(view, fieldIds)
    return difference


def settingsSteps(project, repositoryId):
    """The Steps that set the project's PROJECT_SETTINGS and link it to the repository."""
    steps = []
    projectId = project["id"]
    settings = {key: value for key, value in PROJECT_SETTINGS.items() if project[key] != value}
    if settings:
        steps.append(Step(f"set the project's {', '.join(settings)}",
                          lambda graphql: graphql(UPDATE_PROJECT, input=dict(settings, projectId=projectId))))
    if repositoryId not in {repository["id"] for repository in project["repositories"]["nodes"]}:
        steps.append(Step("link the project to the repository",
                          lambda graphql: graphql(LINK_REPOSITORY, project=projectId, repository=repositoryId)))
    return steps


def statusSteps(fields):
    """The Step that makes the Status field's options STATUS_OPTIONS, if they are not."""
    field = fields.get(status.STATUS_FIELD)
    if field is None or "options" not in field:
        raise status.ProjectError(f"the project has no single-select field {status.STATUS_FIELD!r}")
    options = statusOptionsInput(field["options"])
    if options is None:
        return []
    removed = sorted({option["name"] for option in field["options"]} - set(OPTION_NAMES))
    return [Step(f"set the {status.STATUS_FIELD} options to {', '.join(OPTION_NAMES)}"
                 + (f", removing {', '.join(removed)} (their items lose their status)" if removed else ""),
                 lambda graphql: graphql(UPDATE_FIELD, field=field["id"], options=options))]


def viewSteps(project, fields):
    """The Steps that make the project's views VIEWS: a missing one created (the new project's DEFAULT_VIEW
    renamed, where its layout fits), a differing one updated."""
    fieldIds = {name: field["id"] for name, field in fields.items()}
    missingFields = sorted({name for view in VIEWS for name in view.fields} - set(fieldIds))
    if missingFields:
        raise status.ProjectError(f"the project lacks the fields {', '.join(missingFields)}")
    steps = []
    views = {view["name"]: view for view in project["views"]["nodes"]}
    spareDefault = views.get(DEFAULT_VIEW)
    for view in VIEWS:
        current = views.get(view.name)
        if current is None and spareDefault is not None and spareDefault["layout"] == view.layout:
            current, spareDefault = spareDefault, None
            steps.append(Step(f"rename the view {DEFAULT_VIEW!r} to {view.name!r}",
                              lambda graphql, viewId=current["id"], name=view.name:
                              graphql(UPDATE_VIEW, input={"viewId": viewId, "name": name})))
        if current is None:
            steps.append(Step(f"create the view {view.name!r} ({view.layout}, filter {view.filter!r}, "
                              f"fields {', '.join(view.fields)})",
                              lambda graphql, view=view: createView(graphql, project["id"], view, fieldIds)))
            continue
        difference = viewDifference(view, current, fieldIds)
        if difference:
            steps.append(Step(f"update the view {view.name!r}: {', '.join(difference)}",
                              lambda graphql, viewId=current["id"], difference=difference:
                              graphql(UPDATE_VIEW, input=dict(difference, viewId=viewId))))
    return steps


def plan(project, repositoryId):
    """The Steps that make @p project (a PROJECT_STATE node) as configured, in order; [] when it is."""
    fields = {field["name"]: field for field in project["fields"]["nodes"] if field}
    return settingsSteps(project, repositoryId) + statusSteps(fields) + viewSteps(project, fields)


def uiSteps(project):
    """The UI_STEPS, each with the page it is done on, and the project's built-in workflows as they are now."""
    views = {view["name"]: view["number"] for view in project["views"]["nodes"]}
    lines = []
    for viewName, step in UI_STEPS:
        page = (f"{project['url']}/workflows" if viewName is None
                else f"{project['url']}/views/{views[viewName]}" if viewName in views else project["url"])
        lines.append(f"  - {viewName or 'Workflows'}: {step}\n    {page}")
    workflows = ", ".join(f"{workflow['name']} ({'on' if workflow['enabled'] else 'off'})"
                          for workflow in project["workflows"]["nodes"])
    lines.append(f"  The built-in workflows now: {workflows or 'none'}")
    return lines


# --- GraphQL.

OWNER_QUERY = """
query($owner: String!, $repository: String!, $title: String!) {
  organization(login: $owner) {
    id
    projectsV2(first: 50, query: $title) { nodes { id title closed } }
  }
  repository(owner: $owner, name: $repository) { id }
}"""

FIELD_NAME = "... on ProjectV2FieldCommon { id name }"

PROJECT_STATE = f"""
query($id: ID!) {{
  node(id: $id) {{
    ... on ProjectV2 {{
      id number url title public shortDescription readme
      repositories(first: 50) {{ nodes {{ id }} }}
      fields(first: 50) {{
        nodes {{ {FIELD_NAME} ... on ProjectV2SingleSelectField {{ options {{ id name color description }} }} }}
      }}
      views(first: 50) {{ nodes {{ id number name layout filter fields(first: 50) {{ nodes {{ {FIELD_NAME} }} }} }} }}
      workflows(first: 50) {{ nodes {{ name enabled }} }}
    }}
  }}
}}"""

CREATE_PROJECT = """
mutation($owner: ID!, $title: String!) {
  createProjectV2(input: { ownerId: $owner, title: $title }) { projectV2 { id } }
}"""

UPDATE_PROJECT = """
mutation($input: UpdateProjectV2Input!) { updateProjectV2(input: $input) { projectV2 { id } } }"""

LINK_REPOSITORY = """
mutation($project: ID!, $repository: ID!) {
  linkProjectV2ToRepository(input: { projectId: $project, repositoryId: $repository }) { repository { id } }
}"""

UPDATE_FIELD = """
mutation($field: ID!, $options: [ProjectV2SingleSelectFieldOptionInput!]) {
  updateProjectV2Field(input: { fieldId: $field, singleSelectOptions: $options }) { clientMutationId }
}"""

CREATE_VIEW = """
mutation($input: CreateProjectV2ViewInput!) { createProjectV2View(input: $input) { projectV2View { id } } }"""

UPDATE_VIEW = """
mutation($input: UpdateProjectV2ViewInput!) { updateProjectV2View(input: $input) { projectV2View { id } } }"""


def createView(graphql, projectId, view, fieldIds):
    """Creates @p view; its filter, which creation does not take, by an update."""
    created = graphql(CREATE_VIEW, input={"projectId": projectId, "name": view.name, "layout": view.layout,
                                          "configuration": visibleFields(view, fieldIds)})
    if view.filter:
        graphql(UPDATE_VIEW, input={"viewId": created["createProjectV2View"]["projectV2View"]["id"],
                                    "filter": view.filter})


def adopt(projects):
    """The id of the one open project titled TITLE among @p projects, None if there is none."""
    matches = [project["id"] for project in projects if project["title"] == TITLE and not project["closed"]]
    if len(matches) > 1:
        raise status.ProjectError(f"{len(matches)} open projects are titled {TITLE!r}: close the spare ones")
    return matches[0] if matches else None


def setup(graphql, owner, repository, apply, out=print):
    """Plans the project's configuration, and with @p apply performs it; returns the project, or None when a
    dry run found none to configure."""
    ids = graphql(OWNER_QUERY, owner=owner, repository=repository, title=TITLE)
    if ids["organization"] is None or ids["repository"] is None:
        raise status.ProjectError(f"no organization {owner} with a repository {repository}")
    projectId = adopt(ids["organization"]["projectsV2"]["nodes"])
    if projectId is None:
        out(f"create the project {TITLE!r} in {owner}" + ("" if apply else " [dry run]"))
        if not apply:
            out(f"then: {', '.join(PROJECT_SETTINGS)}, link {owner}/{repository}, the {status.STATUS_FIELD} options "
                f"{', '.join(OPTION_NAMES)}, the views {', '.join(view.name for view in VIEWS)}")
            return None
        projectId = graphql(CREATE_PROJECT, owner=ids["organization"]["id"], title=TITLE)[
            "createProjectV2"]["projectV2"]["id"]
    project = graphql(PROJECT_STATE, id=projectId)["node"]
    steps = plan(project, ids["repository"]["id"])
    for step in steps:
        out(step.description + ("" if apply else " [dry run]"))
        if apply:
            step.perform(graphql)
    if apply and steps:
        project = graphql(PROJECT_STATE, id=projectId)["node"]
        left = plan(project, ids["repository"]["id"])
        if left:
            raise status.ProjectError(f"still to do after applying: {'; '.join(step.description for step in left)}")
    if not steps:
        out("the project is configured; nothing to do")
    return project


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--owner", default="contour-terminal", help="the organization")
    parser.add_argument("--repository", default="isoline", help="the repository to link, in the organization")
    parser.add_argument("--apply", action="store_true", help="perform the plan (the default prints it)")
    arguments = parser.parse_args()
    token = os.environ.get("GH_TOKEN")
    if not token:
        print("error: GH_TOKEN is not set (GH_TOKEN=$(gh auth token))", file=sys.stderr)
        return 2
    try:
        project = setup(status.GraphQL(token), arguments.owner, arguments.repository, arguments.apply)
    except status.ProjectError as error:
        print(f"error: {error}", file=sys.stderr)
        return 1
    if project is not None:
        print(f"\nProject #{project['number']}: {project['url']}")
        print("Set the repository variable ISOLINE_PROJECT_NUMBER to " + str(project["number"]) + ".")
        print("\nOnly the web UI can do these (docs/project-board.md):")
        print("\n".join(uiSteps(project)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
