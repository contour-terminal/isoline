# The project board

Isoline's road to release is tracked on GitHub alone, so that anyone, from any machine, can see what is open
and take it: the organization project **[Isoline](https://github.com/orgs/contour-terminal/projects/3)**.
[CONTRIBUTING.md](../CONTRIBUTING.md#picking-up-work-from-any-machine) says how to pick up a task. This page
says how the board is organized, what keeps it current, and what a maintainer sets up once.

## How the work is shaped

| What | On GitHub |
| --- | --- |
| A phase | an issue of type **Feature** |
| A task of a phase | an issue of type **Task**, a **sub-issue** of its phase |
| An order between tasks | the native **blocked by** link (an issue's *Relationships*) |
| An area | the repository's labels: `engine: compiler`, `backend: arm64`, `spec: wasi`, … |
| Triage | the labels `help wanted` and `good first issue`: on the issue only, never copied onto its pull request |
| A release | a milestone; milestones mean nothing else |
| A step only a maintainer can do | marked **Maintainer only** in the task's issue ([CONTRIBUTING.md](../CONTRIBUTING.md#picking-up-work-from-any-machine)) |
| A ruling on a phase's decisions | made on the task's issue, recorded as one file per ruling (P5b: [design/rulings/p5b/](design/rulings/p5b/README.md)) |

A task is one pull request into `master`. Unfinished work merges switched off: a feature lands as a deferred
row of its support table (for the compiler, `CompilerFeatureTable` in
`src/isoline/compiler/CompilerFeatureTable.hpp`) and is switched on by the pull request that flips its row. A
phase's gate, such as a performance bar or a fuzz campaign, is attached to that pull request.

## Views

| View | What it shows |
| --- | --- |
| **Roadmap** | every item, grouped by its phase (the *Parent issue*) |
| **Board** | a column per Status |
| **Ready to take** | `status:Todo -is:blocked no:assignee`: what nobody is on and nothing waits for |
| **By area** | every item, grouped by label |

## Statuses

| Status | Means | Set by |
| --- | --- | --- |
| **Todo** | open, and no blocked-by issue is open | the automation, which also puts every open issue on the board |
| **Blocked** | open, and a blocked-by issue is still open | the automation |
| **In Progress** | someone is assigned and working on it | the automation, on assignment |
| **In Review** | a ready (non-draft) pull request closes it | the automation |
| **Done** | closed | the project's built-in workflow |

Nobody needs to set a status by hand, nor add an issue to the board. Moving an issue by hand is allowed, under
one precedence:

- **No Status, Todo, Blocked**: the sweep corrects these to the Status the issue's state calls for, so an assigned
  issue parked in Todo by hand returns to In Progress at the next sweep.
- **In Progress, In Review, Done**: the sweep never touches these. A Status set here by hand stays until the
  next event that concerns the issue.

To keep an issue off the board, archive its item; do not delete it. The sweep adds every open issue of the
repository that is not on the board, so a deleted item comes back, while an archived one still counts as on
the board.

## The automation

[`.github/workflows/project-status.yml`](../.github/workflows/project-status.yml) runs
[`scripts/project-status.py`](../scripts/project-status.py) on these events:

| Event | Change |
| --- | --- |
| any event below on an open issue, or on a pull request that closes it | first, *adopt*: an issue of this repository not on the board, or any issue on it without a Status, gets the Status its state calls for (In Review while a ready pull request closes it, In Progress while it is assigned or any pull request closes it, else Todo, or Blocked while a blocker is open), and is added to the board first where it is not there yet. Another repository's issue a pull request closes (`Closes other-org/repo#5`) is never added; one somebody put on the board moves like this repository's own |
| an issue is opened | adopt it: Todo, or Blocked while a blocker is open |
| an issue is assigned | Todo or Blocked → In Progress |
| an issue's last assignee is removed, and no open pull request closes it | In Progress → Todo, or Blocked while a blocker is open |
| a pull request is opened, reopened or marked ready, and is not a draft | each issue it closes (`Closes #N`): Todo, Blocked or In Progress → In Review |
| a pull request is turned into a draft, or closed unmerged | each issue it closes: In Review → In Progress, unless another ready pull request closes it |
| an issue is reopened | → Todo, or Blocked while a blocker is open |
| an issue is closed; every 30 minutes; a manual run | the sweep: each open issue of the board in Todo or Blocked, or without a Status, and each open issue of the repository not on the board, gets the Status its state calls for, as *adopt* gives it. So a blocker closed elsewhere unblocks, and an assignment or a pull request whose event run was lost or delayed reaches the board at the next sweep |

The script's `TRANSITIONS` and `ROUTES` tables are the source of truth for these rows; its self-test
(`project-status-selftest`, label `lint`) checks every row, and that each trigger of the workflow has its
route. Putting issues on the board is the script's own: GitHub's API can neither set nor read back the
project's built-in *Auto-add* workflow, so the board no longer depends on it. A run that finds nothing to change
writes nothing.
Pull requests arrive through `pull_request`: GitHub blocks `pull_request_target` by default in public
repositories since 2 December 2026. A pull request from a fork, or from Dependabot, gets no secrets, so its run
passes with a notice and moves nothing; nor does GitHub run the workflow for a pull request with a merge
conflict. The job checks out the base branch's script only and never runs the pull request's code.

To see what a sweep would change, with your own token (it needs the `project` scope:
`gh auth refresh -s project`):

```sh
GH_TOKEN=$(gh auth token) python3 -I scripts/project-status.py --owner contour-terminal --number 3 \
    --repository contour-terminal/isoline --dry-run
```

## One-time setup

A maintainer does this once; until it is done the workflow passes with a notice and changes nothing.

### The project

[`scripts/project-setup.py`](../scripts/project-setup.py) creates the project, or adopts the open one titled
*Isoline*. It makes it public, links it to this repository, sets the Status options and creates the views.
It prints its plan by default and acts only with `--apply`. Running it again plans nothing:

```sh
GH_TOKEN=$(gh auth token) python3 -I scripts/project-setup.py            # the plan
GH_TOKEN=$(gh auth token) python3 -I scripts/project-setup.py --apply    # do it
```

GitHub's API cannot set a view's grouping or the built-in workflows. The script prints these steps with
their links; do them on the web:

- **Roadmap**: group by *Parent issue*. **By area**: group by *Labels*.
- **Workflows** (the project's ⋯ menu → *Workflows*):
  - *Auto-add to project*: not needed. The automation adds every open issue itself (*adopt*); turning it on
    does no harm.
  - *Auto-add sub-issues to project*: on.
  - *Item added to project*: **off**. It sets Todo on its own, after the item is added, and can overwrite the
    Status *adopt* has just set: an assigned issue added In Progress would fall back to Todo. An item that
    arrives without a Status, added by hand or by *Auto-add sub-issues*, gets one from the sweep.
  - *Item closed* and *Pull request merged*: on, Status **Done**.
  - *Auto-archive items*: on, filter `is:closed updated:<@today-14d`.
  - *Item reopened* and *Pull request linked to issue*: **off**. The automation sets those statuses itself.

### The GitHub App

`GITHUB_TOKEN` cannot write to an organization's project, so the workflow authenticates as a GitHub App.

1. Create the App in the organization: *Settings → Developer settings → GitHub Apps → New GitHub App*.
   - Name it, for example, *Isoline project status*. Any homepage URL will do.
   - Untick **Webhook → Active**: the App receives no events, the workflow runs it.
   - Permissions:
     - *Organization → Projects*: **Read and write**
     - *Repository → Issues*: **Read**
     - *Repository → Pull requests*: **Read**
     - *Repository → Metadata*: **Read**, which GitHub requires
   - Installable *Only on this account*.
2. On the App's page, note the **App ID** and **generate a private key** (a `.pem` file).
3. *Install App* → the organization → *Only select repositories* → `isoline`.
4. In the repository's *Settings → Secrets and variables → Actions*:
   - Variable `ISOLINE_PROJECT_APP_ID`: the App ID. The App's Client ID works too.
   - Secret `ISOLINE_PROJECT_APP_PRIVATE_KEY`: the whole `.pem` file.
   - Variable `ISOLINE_PROJECT_NUMBER`: `3`.
   - Variable `ISOLINE_PROJECT_OWNER`: only if the project moves away from `contour-terminal`.
5. Run the workflow once by hand (*Actions → Project status → Run workflow*). This sweep shows the App can read
   and write the board.
