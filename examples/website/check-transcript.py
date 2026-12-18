#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Runs the commands of a terminal transcript and holds it to what they print.

A transcript (cli/*.console) is what the website shows of the `isoline` tool: lines that start with "$ " are commands,
the lines after each are what it prints, standard output and standard error together. The commands run without a shell,
in a fresh directory that holds a copy of the guests beside the transcript, with a home of their own, so that no
user's cache or key is read or written. Two commands are known: `isoline ...`, and `echo $?`, the last exit status.

Usage: check-transcript.py --isoline <executable> [--update] <transcript>
  --update   writes what the commands print into the transcript instead of checking it
Exit 0: the transcript is true. 1: it is not. 2: it cannot be run.
"""

import argparse
import difflib
import os
import pathlib
import shlex
import shutil
import subprocess
import sys
import tempfile

PROMPT = "$ "


def environmentIn(home):
    """The environment of a user whose home is @p home: the tool's cache and key live below it."""
    environment = {name: value for name, value in os.environ.items() if not name.startswith("XDG_")}
    environment["HOME"] = str(home)
    return environment


def transcriptOf(commands, isoline, guests):
    """What a terminal shows of @p commands, as lines; ValueError for a command that is neither known one."""
    shown, status = [], 0
    with tempfile.TemporaryDirectory() as scratch:
        home, work = pathlib.Path(scratch, "home"), pathlib.Path(scratch, "work")
        home.mkdir(mode=0o700)
        work.mkdir()
        for guest in guests:
            shutil.copy(guest, work)
        for command in commands:
            shown.append(PROMPT + command)
            words = shlex.split(command)
            if words == ["echo", "$?"]:
                shown.append(str(status))
                status = 0
            elif words[:1] == ["isoline"]:
                ran = subprocess.run([isoline, *words[1:]], cwd=work, env=environmentIn(home), check=False, timeout=120,
                                     stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
                status = ran.returncode
                shown += ran.stdout.decode("utf-8").splitlines()
            else:
                raise ValueError(f"unknown command: {command}")
    return shown


def main():
    """Checks or updates one transcript."""
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--isoline", required=True, type=pathlib.Path)
    parser.add_argument("--update", action="store_true")
    parser.add_argument("transcript", type=pathlib.Path)
    options = parser.parse_args()

    told = options.transcript.read_text(encoding="utf-8").splitlines()
    commands = [line.removeprefix(PROMPT) for line in told if line.startswith(PROMPT)]
    if not commands:
        print(f"{options.transcript}: no command to run", file=sys.stderr)
        return 2
    try:
        shown = transcriptOf(commands, options.isoline.resolve(), sorted(options.transcript.parent.glob("*.wat")))
    except (OSError, ValueError, subprocess.TimeoutExpired) as error:
        print(f"{options.transcript}: {error}", file=sys.stderr)
        return 2
    if options.update:
        options.transcript.write_text("\n".join(shown) + "\n", encoding="utf-8")
        return 0
    if shown == told:
        return 0
    print(f"{options.transcript} is not what the commands print:", file=sys.stderr)
    print("\n".join(difflib.unified_diff(told, shown, "the transcript", "the terminal", lineterm="")), file=sys.stderr)
    return 1


if __name__ == "__main__":
    sys.exit(main())
