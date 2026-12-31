#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Tests hosted-build.sh: that it returns its command's status, what it removes and keeps, that it logs the room left
while the command runs and after it, that the build yields to the runner's own processes, and that it only runs the
command on every machine but a GitHub-hosted runner. With --tests, that it watches the disk and does nothing else; with
--make-room, that it removes the unused trees and nothing else. That the workflows' builds go through it is
ci-plan_test.py's."""

import os
import pathlib
import re
import subprocess
import sys
import tempfile
import time
import unittest

ROOT = pathlib.Path(__file__).resolve().parent.parent
SCRIPT = ROOT / "scripts" / "hosted-build.sh"
UNUSED = ["usr/share/dotnet/sdk/9/dotnet.dll", "host/android/ndk/clang"]
USED = ["usr/share/doc/README", "opt/hostedtoolcache/Python/python3"]
# A run is a second or two; past this one hangs, and fails.
DEADLINE = 60


@unittest.skipUnless(sys.platform == "linux", "GitHub's Linux runners' script")
class HostedBuildTest(unittest.TestCase):
    def run_(self, environment, command, root, path=None):
        """The finished run of the script on @p command, a shell's text or an argument list, with RUNNER_ENVIRONMENT
        @p environment, None for unset, @p root for the runner's root directory and @p path first on PATH."""
        arguments = ["sh", "-c", command] if isinstance(command, str) else command
        variables = {key: value for key, value in os.environ.items() if key != "RUNNER_ENVIRONMENT"}
        variables |= {"ISOLINE_HOSTED_ROOT": root, "ISOLINE_HOSTED_INTERVAL": "0.2"}
        if environment is not None:
            variables["RUNNER_ENVIRONMENT"] = environment
        if path is not None:
            variables["PATH"] = f"{path}{os.pathsep}{variables['PATH']}"
        return subprocess.run([str(SCRIPT), *arguments], env=variables, capture_output=True, text=True,
                              timeout=DEADLINE)

    def leftOf(self, environment, command="true", output=r"[\s\S]*"):
        """The files left of UNUSED and USED after a run of @p command, whose whole output matches @p output."""
        with tempfile.TemporaryDirectory() as root:
            for name in UNUSED + USED:
                path = pathlib.Path(root) / name
                path.parent.mkdir(parents=True)
                path.touch()
            finished = self.run_(environment, command, root)
            self.assertEqual(finished.returncode, 0)
            self.assertRegex(finished.stdout, rf"\A{output}\Z")
            # The trees' own directories stay: in a container they are mount points.
            self.assertTrue((pathlib.Path(root) / "host" / "android").is_dir())
            return [name for name in UNUSED + USED if (pathlib.Path(root) / name).exists()]

    def test_removesTheUnusedTreesOnAHostedRunner(self):
        self.assertEqual(self.leftOf("github-hosted"), USED)

    def test_leavesEveryOtherMachineAlone(self):
        for environment in ("self-hosted", "", None):
            with self.subTest(environment=environment):
                self.assertEqual(self.leftOf(environment), UNUSED + USED)

    def test_makesRoomWithoutACommand(self):
        # The room before and after, and none of a build's settings: no cgroup, no warning.
        self.assertEqual(self.leftOf("github-hosted", ["--make-room"], r"(?:\[room\] memory available .*\n){2}"), USED)

    def test_makesNoRoomOnAnyOtherMachine(self):
        for environment in ("self-hosted", "", None):
            with self.subTest(environment=environment):
                self.assertEqual(self.leftOf(environment, ["--make-room"], ""), UNUSED + USED)

    def test_refusesACommandItWouldNotRun(self):
        with tempfile.TemporaryDirectory() as root:
            for environment in ("github-hosted", "self-hosted"):
                for arguments in (["--make-room", "true"], ["--tests"], []):
                    with self.subTest(environment=environment, arguments=arguments):
                        finished = self.run_(environment, arguments, root)
                        self.assertEqual((finished.returncode, finished.stdout), (2, ""))
                        self.assertIn("usage: ", finished.stderr)

    def test_returnsTheCommandsStatus(self):
        with tempfile.TemporaryDirectory() as root:
            for environment in ("github-hosted", "self-hosted"):
                for status in (0, 7):
                    with self.subTest(environment=environment, status=status):
                        self.assertEqual(self.run_(environment, f"exit {status}", root).returncode, status)

    def test_aHostedBuildReportsEveryError(self):
        build = ["cmake", "--build", "--preset", "p"]
        rows = [("github-hosted", build, "--build --preset p -- -k 0"),
                ("github-hosted", build + ["--", "-j", "2"], "--build --preset p -- -j 2"),
                ("github-hosted", ["cmake", "--preset", "p"], "--preset p"),
                ("self-hosted", build, "--build --preset p")]
        with tempfile.TemporaryDirectory() as root:
            # A cmake that says what it was given.
            fake = pathlib.Path(root) / "cmake"
            fake.write_text('#!/bin/sh\necho "given: $*"\n')
            fake.chmod(0o755)
            for environment, command, given in rows:
                with self.subTest(environment=environment, command=command):
                    output = self.run_(environment, command, root, path=root).stdout
                    self.assertIn(f"given: {given}\n", output)

    def test_logsTheRoomWhileTheBuildRunsAndAfterIt(self):
        line = (r"\[room\] memory available [\d.]+ of [\d.]+ GiB, swap used [\d.]+ of [\d.]+ GiB, "
                r"disk free [\d.]+ GiB\n")
        with tempfile.TemporaryDirectory() as root:
            output = self.run_("github-hosted", "echo started; sleep 2; echo ended; exit 3", root).stdout
        during, after = re.fullmatch(r".*started\n(.*)ended\n(.*)", output, re.S).groups()
        self.assertRegex(during, rf"\A(?:{line}){{2,}}\Z")
        self.assertIn("[room] after the build, which ended with exit 3:\n", after)
        self.assertRegex(after, r"\nMem: ")
        self.assertRegex(after, r"\nFilesystem ")

    # What a command run by the script says of itself: its process, its priority and its place among the kernel's
    # choices to kill.
    ITSELF = "echo pid=$$ nice=$(nice) oom=$(cat /proc/$$/oom_score_adj)"

    def test_aHostedBuildYieldsToTheRunner(self):
        with tempfile.TemporaryDirectory() as root:
            output = self.run_("github-hosted", self.ITSELF, root).stdout
            pid, nice, oom = re.search(r"pid=(\d+) nice=(\d+) oom=(-?\d+)\n", output).groups()
            self.assertEqual(int(nice), min(os.nice(0) + 10, 19))
            self.assertEqual(oom, "1000")
            # The command itself is in the cgroup.
            cgroup = pathlib.Path(root) / "sys" / "fs" / "cgroup" / "isoline-build"
            self.assertEqual((cgroup / "cgroup.procs").read_text(encoding="utf-8"), f"{pid}\n")
        self.assertNotIn("::", output)

    def test_theBuildsLimitIsWhatIsAvailableButNeverTooLittle(self):
        gib = 1024 * 1024
        for available, limit in ((14 * gib, 12 * gib), (6 * gib + 1, 4 * gib + 1), (gib, 4 * gib)):
            with self.subTest(available=available), tempfile.TemporaryDirectory() as root:
                meminfo = pathlib.Path(root) / "proc" / "meminfo"
                meminfo.parent.mkdir()
                meminfo.write_text(f"MemTotal: {16 * gib} kB\nMemAvailable: {available} kB\n", encoding="utf-8")
                self.assertEqual(self.run_("github-hosted", "true", root).returncode, 0)
                written = pathlib.Path(root) / "sys" / "fs" / "cgroup" / "isoline-build" / "memory.max"
                self.assertEqual(written.read_text(encoding="utf-8"), f"{limit}K\n")

    def test_everyOtherBuildKeepsItsPriority(self):
        own = pathlib.Path("/proc/self/oom_score_adj").read_text(encoding="utf-8").strip()
        with tempfile.TemporaryDirectory() as root:
            output = self.run_("self-hosted", self.ITSELF, root).stdout
            self.assertRegex(output, rf"\Apid=\d+ nice={os.nice(0)} oom={own}\n\Z")
            self.assertEqual(list(pathlib.Path(root).iterdir()), [])

    def test_aBuildWithoutACgroupRunsAndSaysSo(self):
        with tempfile.TemporaryDirectory() as root:
            # No directory can be made below a file.
            (pathlib.Path(root) / "sys").touch()
            finished = self.run_("github-hosted", "echo built; exit 3", root)
        self.assertEqual(finished.returncode, 3)
        self.assertIn("built\n", finished.stdout)
        self.assertIn("::warning title=Hosted build::no cgroup could be made", finished.stdout)

    def test_namesTheProcessesTheKernelKilled(self):
        error = "::error title=Hosted build::out of memory: the kernel killed 2 of the build's processes\n"
        for kills, expected in ((0, False), (2, True)):
            with self.subTest(kills=kills), tempfile.TemporaryDirectory() as root:
                events = f"{root}/sys/fs/cgroup/isoline-build/memory.events"
                command = f"printf 'max 9\\noom 1\\noom_kill {kills}\\noom_group_kill 0\\n' > '{events}'; exit 1"
                finished = self.run_("github-hosted", command, root)
                self.assertEqual(finished.returncode, 1)
                self.assertEqual(error in finished.stdout, expected)

    # A df that says @p kib are left, after @p before calls that say plenty is.
    @staticmethod
    def fakeDf(root, kib, before=0):
        fake = pathlib.Path(root) / "df"
        fake.write_text(f"""#!/bin/sh
echo call >> '{root}/calls'
left={kib}
[ "$(wc -l < '{root}/calls')" -gt {before} ] || left=99999999
echo 'Filesystem 1024-blocks Used Available Capacity Mounted on'
echo "disk 100000000 1 $left 1% /"
""")
        fake.chmod(0o755)

    def test_aTestRunIsLoggedAndGetsNoneOfTheBuildsSettings(self):
        own = pathlib.Path("/proc/self/oom_score_adj").read_text(encoding="utf-8").strip()
        with tempfile.TemporaryDirectory() as root:
            unused = pathlib.Path(root) / UNUSED[0]
            unused.parent.mkdir(parents=True)
            unused.touch()
            finished = self.run_("github-hosted", ["--tests", "sh", "-c", f"{self.ITSELF}; sleep 2; exit 8"], root)
            self.assertTrue(unused.exists())
            self.assertFalse((pathlib.Path(root) / "sys").exists())
        self.assertEqual(finished.returncode, 8)
        self.assertRegex(finished.stdout, rf"pid=\d+ nice={os.nice(0)} oom={own}\n(?:\[room\] memory .*\n){{2,}}"
                                          r"\[room\] after the tests, which ended with exit 8:\n\[room\] memory ")

    def test_aTestRunElsewhereIsOnlyRun(self):
        with tempfile.TemporaryDirectory() as root:
            finished = self.run_("self-hosted", ["--tests", "sh", "-c", "echo tested; exit 8"], root)
        self.assertEqual((finished.returncode, finished.stdout), (8, "tested\n"))

    def test_aTestRunIsStoppedBeforeTheDiskIsFull(self):
        with tempfile.TemporaryDirectory() as root:
            self.fakeDf(root, kib=2 * 1024 * 1024 - 1, before=3)
            # The command's own child is stopped too: it would say so in a file.
            command = f"(sleep 3; touch '{root}/survived') & wait; echo finished"
            finished = self.run_("github-hosted", ["--tests", "sh", "-c", command], root, path=root)
            time.sleep(3)
            self.assertFalse((pathlib.Path(root) / "survived").exists())
        self.assertNotEqual(finished.returncode, 0)
        self.assertNotIn("finished", finished.stdout)
        self.assertIn("::error title=Hosted build::the disk is nearly full: the tests are stopped\n", finished.stdout)
        self.assertIn("[room] after the tests, which ended with exit 143:\n", finished.stdout)

    def test_anInterruptedTestRunStopsItsCommand(self):
        with tempfile.TemporaryDirectory() as root:
            # The command signals the script, its parent, once its own child runs.
            for signal, status in (("INT", 130), ("TERM", 143)):
                with self.subTest(signal=signal):
                    survived = pathlib.Path(root) / f"survived-{signal}"
                    command = f"(sleep 3; touch '{root}/{survived.name}') & sleep 1; kill -{signal} $PPID; wait"
                    finished = self.run_("github-hosted", ["--tests", "sh", "-c", command], root)
                    self.assertEqual(finished.returncode, status)
                    time.sleep(3)
                    self.assertFalse(survived.exists())


if __name__ == "__main__":
    unittest.main()
