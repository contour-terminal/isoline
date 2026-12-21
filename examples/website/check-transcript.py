#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Runs the commands of a terminal transcript and holds it to what they print.

A transcript (cli/*.console) is what the website shows of the `isoline` tool: lines that start with "$ " are commands,
the lines after each are what it prints, its standard output first and then its standard error, each compared in its
place, so that a line printed to the wrong stream fails the check. The commands run without a shell, in a fresh
directory that holds a copy of the fixtures beside the transcript (FIXTURES: files, and directories with their
symbolic links kept as links). Two commands are known: `isoline ...`, and `echo $?`, the last exit status; a command
that fails must be followed by `echo $?`, so that no failure goes unshown.

`~` is the user's home directory, as a shell and a reader read it: a word of a command that is `~` or starts with
`~/` names the scratch home (HOME_DIRECTORY), and that directory is shown as `~` wherever a command prints it.

No command may read or write a user's own key or cache. The commands run in the process's environment, with every
variable of the target system's row of TRANSCRIPT_ENVIRONMENT pointing into the scratch directory. The row is not
trusted: --env-printer names a program built for the target (docs_env_printer) that prints where the tool would put its
key and cache in that environment, run as the tool is (under --emulator in a cross tree), and every directory it
prints must lie inside the scratch directory. The same program, run in the process's own environment, names the
user's own key and cache directories, and each must be as it was after the commands as before them: the names, sizes
and modification times of everything in it, or its absence. (Under wine, the printer names the prefix's directories
as Windows paths, which the host cannot read: there the scratch directory's check stands alone.)

Usage: check-transcript.py --isoline <executable> [--env-printer <executable>] [--emulator <command>]
                           [--target-system <system>] [--deadline <seconds>] [--update] <transcript>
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

## The command that shows the last exit status.
SHOW_STATUS = ["echo", "$?"]

## What beside a transcript its commands find in their directory: the guests, objects made elsewhere, the files a
## guest is shown, and `data`, a directory a guest is granted (its symbolic links copied as links).
FIXTURES = ("*.wat", "*.isoline", "*.txt", "data")

## The home directory of every row of TRANSCRIPT_ENVIRONMENT, relative to the scratch directory, which `~` names.
HOME_DIRECTORY = "home"

## How a transcript writes the home directory.
HOME = "~"

## Per target system (as sys.platform begins), the variables a user's directories are read from, each pointing to a
## directory relative to the scratch directory. A row names every variable the tool reads a user directory from
## (src/isoline/cli/UserDirectories.hpp), so that none keeps the user's own value.
TRANSCRIPT_ENVIRONMENT = {
    "linux": {"HOME": "home", "XDG_CONFIG_HOME": "home/.config", "XDG_CACHE_HOME": "home/.cache"},
    "freebsd": {"HOME": "home", "XDG_CONFIG_HOME": "home/.config", "XDG_CACHE_HOME": "home/.cache"},
    "darwin": {"HOME": "home", "XDG_CONFIG_HOME": "home/.config", "XDG_CACHE_HOME": "home/Library/Caches"},
    "win32": {"USERPROFILE": "home", "LOCALAPPDATA": "home/AppData/Local"},
}


class TranscriptError(Exception):
    """A transcript that cannot be run: exit status 2."""


class Refused(Exception):
    """A run that breaks a rule before its output is compared: exit status 1."""


def systemOf(platform):
    """The row of TRANSCRIPT_ENVIRONMENT for the system sys.platform calls @p platform."""
    for system in TRANSCRIPT_ENVIRONMENT:
        if platform.startswith(system):
            return system
    raise TranscriptError(f"TRANSCRIPT_ENVIRONMENT has no row for the system {platform}")


def environmentIn(scratch, system, inherited=None):
    """The commands' environment: @p inherited (by default the process's), @p system's row pointing into @p scratch."""
    environment = dict(os.environ if inherited is None else inherited)
    for name, relative in TRANSCRIPT_ENVIRONMENT[system].items():
        directory = pathlib.Path(scratch, relative)
        directory.mkdir(mode=0o700, parents=True, exist_ok=True)
        environment[name] = str(directory)
    return environment


def isolationFindings(printer, emulator, environment, scratch, deadline):
    """Each directory @p printer reports outside @p scratch; it prints one `<role> <directory>` line per directory."""
    root = pathlib.Path(scratch).resolve()
    return [f"the {role} directory {directory} lies outside the scratch directory {root}"
            for role, directory in printedDirectories(printer, emulator, environment, deadline)
            if not pathlib.Path(directory).resolve().is_relative_to(root)]


def printedDirectories(printer, emulator, environment, deadline):
    """The `<role> <directory>` lines @p printer prints in @p environment, as (role, directory) pairs."""
    try:
        ran = subprocess.run([*emulator, str(printer)], env=environment, check=False, timeout=deadline,
                             stdin=subprocess.DEVNULL, capture_output=True)
    except subprocess.TimeoutExpired as error:
        raise TranscriptError(f"the environment printer ran past {deadline} s") from error
    if ran.returncode != 0:
        raise TranscriptError(f"the environment printer failed ({ran.returncode}): {ran.stderr.decode()}")
    rows = [line.split(" ", 1) for line in ran.stdout.decode("utf-8").splitlines() if line.strip()]
    if not rows or any(len(row) != 2 for row in rows):
        raise TranscriptError(f"the environment printer printed no `<role> <directory>` lines: {ran.stdout!r}")
    return [(role, directory) for role, directory in rows]


def snapshotOf(directory):
    """What @p directory holds: each file's path below it -> (size, modification time), or None when it is absent."""
    root = pathlib.Path(directory)
    if not root.is_dir():
        return None
    return {path.relative_to(root).as_posix(): (path.lstat().st_size, path.lstat().st_mtime_ns)
            for path in sorted(root.rglob("*"))}


def userDirectories(printer, emulator, inherited, deadline):
    """The user's own key and cache directories, which @p printer names in the @p inherited environment, and what
    each holds now (snapshotOf())."""
    return [(role, directory, snapshotOf(directory))
            for role, directory in printedDirectories(printer, emulator, inherited, deadline)]


def touchedFindings(before):
    """Each of the user's own directories, as @p before (userDirectories()) holds them, that is not as it was."""
    return [f"the commands changed the user's own {role} directory {directory}"
            for role, directory, snapshot in before if snapshotOf(directory) != snapshot]


def transcriptOf(commands, isoline, guests, system, envPrinter=None, emulator=(), deadline=60, inherited=None):
    """What a terminal shows of @p commands, as lines, run with @p system's row over @p inherited (by default the
    process's environment)."""
    with tempfile.TemporaryDirectory() as scratch:
        environment = environmentIn(scratch, system, inherited)
        if envPrinter is None:
            return runCommands(commands, isoline, guests, emulator, deadline, scratch, environment)
        findings = isolationFindings(envPrinter, emulator, environment, scratch, deadline)
        if findings:
            raise Refused("\n".join(findings))
        own = userDirectories(envPrinter, emulator, dict(os.environ if inherited is None else inherited), deadline)
        shown = runCommands(commands, isoline, guests, emulator, deadline, scratch, environment)
        findings = touchedFindings(own)
        if findings:
            raise Refused("\n".join(findings))
        return shown


def copyFixture(fixture, work):
    """Copies @p fixture into @p work: a file as it is, a directory with its symbolic links kept as links."""
    fixture = pathlib.Path(fixture)
    if fixture.is_dir() and not fixture.is_symlink():
        shutil.copytree(fixture, work / fixture.name, symlinks=True)
    else:
        shutil.copy(fixture, work, follow_symlinks=False)


def expandHome(word, home):
    """@p word with a leading `~` naming @p home, as a shell expands it."""
    if word == HOME or word.startswith(HOME + "/"):
        return str(home) + word[len(HOME):]
    return word


def foldHome(text, home):
    """@p text with @p home, as given and as resolved, shown as `~`."""
    for spelling in dict.fromkeys((str(home.resolve()), str(home))):
        text = text.replace(spelling, HOME)
    return text


def runCommands(commands, isoline, guests, emulator, deadline, scratch, environment):
    """What a terminal shows of @p commands, run in @p scratch's work directory with @p environment."""
    shown, status = [], 0
    work = pathlib.Path(scratch, "work")
    work.mkdir()
    home = pathlib.Path(scratch, HOME_DIRECTORY)
    for guest in guests:
        copyFixture(guest, work)
    for index, command in enumerate(commands):
        shown.append(PROMPT + command)
        words = [expandHome(word, home) for word in shlex.split(command)]
        if words == SHOW_STATUS:
            shown.append(str(status))
            status = 0
            continue
        if words[:1] != ["isoline"]:
            raise TranscriptError(f"unknown command: {command}")
        try:
            ran = subprocess.run([*emulator, str(isoline), *words[1:]], cwd=work, env=environment, check=False,
                                 timeout=deadline, stdin=subprocess.DEVNULL, capture_output=True)
        except subprocess.TimeoutExpired as error:
            raise Refused(f"{command}: ran past the deadline of {deadline:g} s") from error
        status = ran.returncode
        shown += (foldHome(ran.stdout.decode("utf-8"), home).splitlines()
                  + foldHome(ran.stderr.decode("utf-8"), home).splitlines())
        following = shlex.split(commands[index + 1]) if index + 1 < len(commands) else []
        if status != 0 and following != SHOW_STATUS:
            raise Refused(f"{command}: exited with {status}, which the transcript does not show (echo $?)")
    return shown


def main(arguments=None):
    """Checks or updates one transcript."""
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--isoline", required=True, type=pathlib.Path)
    parser.add_argument("--env-printer", type=pathlib.Path)
    parser.add_argument("--emulator", default="", help="the command a cross tree's programs run under")
    parser.add_argument("--target-system", default=sys.platform)
    parser.add_argument("--deadline", type=float, default=60, help="the seconds a command may take")
    parser.add_argument("--update", action="store_true")
    parser.add_argument("transcript", type=pathlib.Path)
    options = parser.parse_args(arguments)

    told = options.transcript.read_text(encoding="utf-8").splitlines()
    commands = [line.removeprefix(PROMPT) for line in told if line.startswith(PROMPT)]
    if not commands:
        print(f"{options.transcript}: no command to run", file=sys.stderr)
        return 2
    try:
        shown = transcriptOf(commands, options.isoline.resolve(), sorted(path for pattern in FIXTURES for path in options.transcript.parent.glob(pattern)),
                             systemOf(options.target_system), options.env_printer, shlex.split(options.emulator),
                             options.deadline)
    except Refused as error:
        print(f"{options.transcript}: {error}", file=sys.stderr)
        return 1
    except (OSError, TranscriptError) as error:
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
