#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Tests check-transcript.py against stand-in tools: what it accepts, and every way a transcript or a run fails it."""

import contextlib
import importlib.util
import io
import pathlib
import stat
import sys
import tempfile
import unittest

HERE = pathlib.Path(__file__).resolve().parent
SPEC = importlib.util.spec_from_file_location("checkTranscript", HERE / "check-transcript.py")
checkTranscript = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(checkTranscript)

## A stand-in for the tool: `add A B` prints the sum on stdout, `warn` a line on each stream, `fail` exits 3, `hang`
## sleeps past any deadline a case sets, `touch PATH` writes a file, `mkdir PATH` makes a directory, `say WORD...`
## prints its words, `readlink PATH` where the symbolic link PATH points and `isdir PATH` whether PATH is a directory.
TOOL = """
import os, pathlib, sys, time
verb, *rest = sys.argv[1:]
if verb == "say":
    print(" ".join(rest))
elif verb == "isdir":
    print(pathlib.Path(rest[0]).is_dir())
elif verb == "readlink":
    print(os.readlink(rest[0]))
elif verb == "touch":
    pathlib.Path(rest[0]).write_text("x")
elif verb == "mkdir":
    pathlib.Path(rest[0]).mkdir(parents=True)
elif verb == "add":
    print(int(rest[0]) + int(rest[1]))
elif verb == "warn":
    print("out", flush=True)
    print("err", file=sys.stderr)
elif verb == "fail":
    print("it failed", file=sys.stderr)
    sys.exit(3)
elif verb == "hang":
    time.sleep(30)
"""

## A stand-in for docs_env_printer: the directories the tool's rows give, under HOME and XDG_CACHE_HOME.
ISOLATED_PRINTER = """
import os
print("key " + os.path.join(os.environ["HOME"], ".config", "isoline"))
print("cache " + os.path.join(os.environ.get("XDG_CACHE_HOME", os.path.join(os.environ["HOME"], ".cache")), "isoline"))
"""

## A printer whose cache is the user's own, as when a row leaves a variable at its inherited value.
LEAKING_PRINTER = """
print("key /home/someone/.config/isoline")
print("cache /home/someone/.cache/isoline")
"""


class Scratch:
    """Stand-in tools and transcripts in a scratch directory."""

    def __init__(self):
        self.directory = tempfile.TemporaryDirectory()
        self.root = pathlib.Path(self.directory.name)

    def program(self, name, source):
        """An executable Python program @p name running @p source."""
        path = self.root / name
        path.write_text(f"#!{sys.executable}\n{source}", encoding="utf-8")
        path.chmod(path.stat().st_mode | stat.S_IXUSR)
        return path

    def run(self, transcript, *arguments, printer=None):
        """check-transcript.py's exit status and stderr on the transcript @p transcript."""
        path = self.root / "case.console"
        path.write_text(transcript, encoding="utf-8")
        argv = ["--isoline", str(self.program("isoline", TOOL)), "--target-system", "linux", *arguments]
        if printer is not None:
            argv += ["--env-printer", str(self.program("printer", printer))]
        errors = io.StringIO()
        with contextlib.redirect_stderr(errors):
            status = checkTranscript.main([*argv, str(path)])
        return status, errors.getvalue()

    def close(self):
        """Removes the scratch directory."""
        self.directory.cleanup()


class Transcripts(unittest.TestCase):
    """One case per rule of the checker."""

    def setUp(self):
        self.scratch = Scratch()

    def tearDown(self):
        self.scratch.close()

    def test_pass(self):
        self.assertEqual(self.scratch.run("$ isoline add 2 3\n5\n")[0], 0)

    def test_stdout_mismatch(self):
        status, errors = self.scratch.run("$ isoline add 2 3\n6\n")
        self.assertEqual(status, 1)
        self.assertIn("-6\n+5", errors)

    def test_stderr_mismatch(self):
        self.assertEqual(self.scratch.run("$ isoline fail\nit broke\n$ echo $?\n3\n")[0], 1)

    def test_streams_in_their_order(self):
        self.assertEqual(self.scratch.run("$ isoline warn\nout\nerr\n")[0], 0)
        self.assertEqual(self.scratch.run("$ isoline warn\nerr\nout\n")[0], 1)

    def test_wrong_exit(self):
        self.assertEqual(self.scratch.run("$ isoline fail\nit failed\n$ echo $?\n4\n")[0], 1)

    def test_unshown_failure(self):
        status, errors = self.scratch.run("$ isoline fail\nit failed\n")
        self.assertEqual(status, 1)
        self.assertIn("exited with 3", errors)

    def test_non_isoline_command_refused(self):
        self.assertEqual(self.scratch.run("$ rm -rf work\n")[0], 2)

    def test_deadline_kills(self):
        status, errors = self.scratch.run("$ isoline hang\n", "--deadline", "0.5")
        self.assertEqual(status, 1)
        self.assertIn("deadline", errors)

    def test_env_isolated(self):
        self.assertEqual(self.scratch.run("$ isoline add 1 1\n2\n", printer=ISOLATED_PRINTER)[0], 0)

    def test_env_leak_refused(self):
        status, errors = self.scratch.run("$ isoline add 1 1\n2\n", printer=LEAKING_PRINTER)
        self.assertEqual(status, 1)
        self.assertIn("outside the scratch directory", errors)

    def test_users_own_directories_untouched(self):
        home = self.ownHome()
        shown = self.runIn(home, ["isoline add 1 1", "echo $?"])
        self.assertEqual(shown[1], "2")

    def test_users_own_directory_changed_refused(self):
        home = self.ownHome()
        with self.assertRaises(checkTranscript.Refused) as refused:
            self.runIn(home, [f"isoline touch {home / '.cache' / 'isoline' / 'entry'}"])
        self.assertIn("changed the user's own cache directory", str(refused.exception))

    def test_users_own_directory_created_refused(self):
        home = self.ownHome(cache=False)
        with self.assertRaises(checkTranscript.Refused):
            self.runIn(home, [f"isoline mkdir {home / '.cache' / 'isoline'}"])

    def ownHome(self, cache=True):
        """A stand-in for the user's own home, with a key and, if @p cache, a cache entry."""
        home = self.scratch.root / "own"
        (home / ".config" / "isoline").mkdir(parents=True)
        (home / ".config" / "isoline" / "cache.key").write_text("k")
        if cache:
            (home / ".cache" / "isoline").mkdir(parents=True)
            (home / ".cache" / "isoline" / "old").write_text("o")
        return home

    def runIn(self, home, commands):
        """What transcriptOf() shows of @p commands, run over an inherited environment whose home is @p home."""
        inherited = {"HOME": str(home), "XDG_CONFIG_HOME": str(home / ".config"),
                     "XDG_CACHE_HOME": str(home / ".cache"), "PATH": "/usr/bin:/bin"}
        return checkTranscript.transcriptOf(commands, self.scratch.program("isoline", TOOL), [], "linux",
                                            self.scratch.program("printer", ISOLATED_PRINTER), (), 10, inherited)

    def test_home_is_tilde_both_ways(self):
        # `~/x` reaches the tool as the scratch home's x, which it prints, and the transcript shows as ~/x again.
        self.assertEqual(self.scratch.run("$ isoline say ~/x ~ a~\n~/x ~ a~\n$ isoline isdir ~/.config\nTrue\n")[0], 0)
        status, errors = self.scratch.run("$ isoline say ~/x\n/home/x\n")
        self.assertEqual(status, 1)
        self.assertIn("+~/x", errors)

    def test_fixture_directory_keeps_its_links(self):
        (self.scratch.root / "data").mkdir()
        (self.scratch.root / "data" / "escape").symlink_to("../secret.txt")
        (self.scratch.root / "secret.txt").write_text("s")
        self.assertEqual(self.scratch.run("$ isoline readlink data/escape\n../secret.txt\n")[0], 0)

    def test_system_without_row_refused(self):
        self.assertEqual(self.scratch.run("$ isoline add 1 1\n2\n", "--target-system", "plan9")[0], 2)


class Environment(unittest.TestCase):
    """TRANSCRIPT_ENVIRONMENT: each row puts its variables into the scratch directory, over the user's own."""

    def test_rows_override_the_users_directories(self):
        with tempfile.TemporaryDirectory() as scratch:
            for system, row in checkTranscript.TRANSCRIPT_ENVIRONMENT.items():
                inherited = {name: "/home/someone" for name in row}
                environment = checkTranscript.environmentIn(scratch, system, inherited)
                for name in row:
                    self.assertTrue(pathlib.Path(environment[name]).is_relative_to(scratch), (system, name))

    def test_every_rows_home_is_the_one_tilde_names(self):
        for system, row in checkTranscript.TRANSCRIPT_ENVIRONMENT.items():
            homes = [relative for name, relative in row.items() if name in ("HOME", "USERPROFILE")]
            self.assertEqual(homes, [checkTranscript.HOME_DIRECTORY], system)

    def test_this_host_has_a_row(self):
        self.assertIn(checkTranscript.systemOf(sys.platform), checkTranscript.TRANSCRIPT_ENVIRONMENT)


if __name__ == "__main__":
    unittest.main()
