#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Starts master's nightly runs on time, and keeps GitHub's late schedules from repeating them (docs/ci.md, "The
nightly runs").

GitHub starts a scheduled run when it has room: ours came 10 to 19 hours late, in the afternoon (December 2026). So a
machine of ours starts each run of NIGHT by a timer, through a workflow_dispatch, and the schedules stay as the
fallback for a night without one: a scheduled run that finds the night's run made cancels itself.

Usage: nightly-run.py dispatch WORKFLOW      starts WORKFLOW's nightly run on master, unless the night has one
       nightly-run.py yield WORKFLOW RUN     in a scheduled run: cancels RUN, itself, if the night has one
       nightly-run.py install [WORKFLOW...]  installs and starts the systemd user timers (all of NIGHT by default)
       nightly-run.py uninstall              removes them

`dispatch` and `yield` call the gh CLI, with its login or GH_TOKEN. When `yield` cannot tell, the run goes on: work
done twice costs machine time, a night without a run costs a day.
"""

import argparse
import datetime
import json
import pathlib
import shutil
import subprocess
import sys
from typing import NamedTuple, Optional

REPOSITORY = "contour-terminal/isoline"
BRANCH = "master"


class NightlyRun(NamedTuple):
    """A row of NIGHT: a workflow's nightly run."""

    workflow: str  # Its file in .github/workflows.
    at: str  # When the timer starts it, local time. Spaced as the schedules are: each leaves the next its runners.
    inputs: tuple  # Its workflow_dispatch inputs, (name, value).
    # The title a dispatched nightly run carries (the workflow's run-name), where a dispatch may also be something
    # less than the night's work; None where every dispatch on master is it.
    title: Optional[str]


NIGHT = (
    NightlyRun("build.yml", "23:00", (("lane", "nightly"),), "Nightly run"),
    NightlyRun("differential-nightly.yml", "23:54", (), None),
    NightlyRun("benchmark-arm64.yml", "00:44", (), None),
)
WORKFLOWS = tuple(row.workflow for row in NIGHT)

# How old a dispatched run may be to count as the night's, for a scheduled run: less than a day, so that yesterday's
# never counts, and more than the latest a schedule has come after the timer (22.5 hours).
YIELD_HOURS = 23
# The same for the timer: a run a person started that evening is the night's.
DISPATCH_HOURS = 6
# A run that tested nothing, or not to its end, is no night's run.
VOID_CONCLUSIONS = ("cancelled", "skipped", "stale", "startup_failure", "action_required")


def rowOf(workflow):
    """NIGHT's row of @p workflow."""
    return next(row for row in NIGHT if row.workflow == workflow)


def runOfTheNight(row, runs, now, hours):
    """The newest of @p runs (the API's workflow runs) that is @p row's nightly run, dispatched on BRANCH within the
    last @p hours before @p now and not void; None without one."""
    def counts(run):
        age = now - datetime.datetime.fromisoformat(run["created_at"].replace("Z", "+00:00"))
        return (run["event"] == "workflow_dispatch" and run["head_branch"] == BRANCH
                and run["conclusion"] not in VOID_CONCLUSIONS
                and (row.title is None or run["display_title"] == row.title)
                and age <= datetime.timedelta(hours=hours))

    return max(filter(counts, runs), key=lambda run: run["created_at"], default=None)


def gh(*arguments):
    """The gh CLI's output for @p arguments; raises when it fails."""
    return subprocess.run(["gh", *arguments], check=True, capture_output=True, text=True, timeout=120).stdout


def dispatchedRuns(row, call=gh):
    """The newest dispatched runs of @p row's workflow on BRANCH, from the API."""
    query = f"branch={BRANCH}&event=workflow_dispatch&per_page=50"
    return json.loads(call("api", f"repos/{REPOSITORY}/actions/workflows/{row.workflow}/runs?{query}"))["workflow_runs"]


def dispatch(row, now, call=gh):
    """Starts @p row's run, unless the evening has one already."""
    made = runOfTheNight(row, dispatchedRuns(row, call), now, DISPATCH_HOURS)
    if made:
        print(f"{row.workflow}: tonight's run is made already: {made['html_url']}")
        return
    inputs = [argument for name, value in row.inputs for argument in ("-f", f"{name}={value}")]
    call("workflow", "run", row.workflow, "--repo", REPOSITORY, "--ref", BRANCH, *inputs)
    print(f"{row.workflow}: started on {BRANCH}")


def yieldTo(row, runId, now, call=gh):
    """Cancels the scheduled run @p runId when the night has @p row's run; whatever goes wrong, it goes on."""
    try:
        made = runOfTheNight(row, dispatchedRuns(row, call), now, YIELD_HOURS)
        if not made:
            print(f"::notice::No timer started {row.workflow} last night: this scheduled run stands in for it.")
            return
        print(f"::notice::The night's run is made, {made['html_url']}: this late scheduled run is cancelled.")
        call("run", "cancel", str(runId), "--repo", REPOSITORY)
    except (subprocess.SubprocessError, OSError, ValueError, KeyError) as error:
        print(f"::warning::Could not look for the night's run, so this one goes on: {error}")


UNIT = "isoline-nightly-{stem}"
SERVICE = """[Unit]
Description=Start Isoline's nightly {workflow} on GitHub
StartLimitIntervalSec=1h
StartLimitBurst=6

[Service]
Type=oneshot
ExecStart={python} -I {script} dispatch {workflow}
Restart=on-failure
RestartSec=5min
"""
# Persistent=false: a machine that slept through the hour must not start the night's run in the morning. The
# schedule stands in for it.
TIMER = """[Unit]
Description=Start Isoline's nightly {workflow} on GitHub at {at}

[Timer]
OnCalendar=*-*-* {at}:00
AccuracySec=1min
Persistent=false

[Install]
WantedBy=timers.target
"""


def unitsOf(row, script):
    """The systemd user units of @p row, by file name; @p script is the installed copy they run."""
    stem = UNIT.format(stem=pathlib.Path(row.workflow).stem)
    fields = {"workflow": row.workflow, "at": row.at, "python": sys.executable, "script": script}
    return {f"{stem}.service": SERVICE.format(**fields), f"{stem}.timer": TIMER.format(**fields)}


def install(rows, home, systemctl):
    """Installs a copy of this script and the units of @p rows under @p home, and starts the timers."""
    script = home / ".local" / "lib" / "isoline" / "nightly-run.py"
    units = home / ".config" / "systemd" / "user"
    for directory in (script.parent, units):
        directory.mkdir(parents=True, exist_ok=True)
    if script != pathlib.Path(__file__).resolve():
        shutil.copyfile(pathlib.Path(__file__).resolve(), script)
    timers = []
    for row in rows:
        for name, text in unitsOf(row, script).items():
            (units / name).write_text(text, encoding="utf-8")
            timers += [name] if name.endswith(".timer") else []
    systemctl("daemon-reload")
    systemctl("enable", "--now", *timers)


def uninstall(home, systemctl):
    """Stops the timers and removes what install() wrote."""
    script = home / ".local" / "lib" / "isoline" / "nightly-run.py"
    names = [name for row in NIGHT for name in unitsOf(row, script)]
    units = home / ".config" / "systemd" / "user"
    installed = [name for name in names if (units / name).exists()]
    timers = [name for name in installed if name.endswith(".timer")]
    if timers:
        systemctl("disable", "--now", *timers)
    for name in installed:
        (units / name).unlink()
    script.unlink(missing_ok=True)
    systemctl("daemon-reload")


def main(arguments):
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n", 1)[0])
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("dispatch").add_argument("workflow", choices=WORKFLOWS)
    yielding = commands.add_parser("yield")
    yielding.add_argument("workflow", choices=WORKFLOWS)
    yielding.add_argument("run", type=int)
    commands.add_parser("install").add_argument("workflows", nargs="*", metavar="WORKFLOW")
    commands.add_parser("uninstall")
    options = parser.parse_args(arguments)
    now = datetime.datetime.now(datetime.timezone.utc)

    def systemctl(*command):
        subprocess.run(["systemctl", "--user", *command], check=True)

    if options.command == "dispatch":
        dispatch(rowOf(options.workflow), now)
    elif options.command == "yield":
        yieldTo(rowOf(options.workflow), options.run, now)
    elif options.command == "install":
        unknown = sorted(set(options.workflows) - set(WORKFLOWS))
        if unknown:
            parser.error(f"no nightly run of {', '.join(unknown)}: {', '.join(WORKFLOWS)}")
        install([row for row in NIGHT if not options.workflows or row.workflow in options.workflows],
                pathlib.Path.home(), systemctl)
    else:
        uninstall(pathlib.Path.home(), systemctl)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
