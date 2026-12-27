#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Tests hosted-build.sh: that it returns its command's status, what it removes and keeps, that it logs the room left
while the command runs and after it, that the build yields to the runner's own processes, and that it only runs the
command on every machine but a GitHub-hosted runner. That the workflows' builds go through it is ci-plan_test.py's."""

import os
import pathlib
import re
import subprocess
import sys
import tempfile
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

    def leftOf(self, environment):
        """The files left of UNUSED and USED after a run."""
        with tempfile.TemporaryDirectory() as root:
            for name in UNUSED + USED:
                path = pathlib.Path(root) / name
                path.parent.mkdir(parents=True)
                path.touch()
            self.assertEqual(self.run_(environment, "true", root).returncode, 0)
            # The trees' own directories stay: in a container they are mount points.
            self.assertTrue((pathlib.Path(root) / "host" / "android").is_dir())
            return [name for name in UNUSED + USED if (pathlib.Path(root) / name).exists()]

    def test_removesTheUnusedTreesOnAHostedRunner(self):
        self.assertEqual(self.leftOf("github-hosted"), USED)

    def test_leavesEveryOtherMachineAlone(self):
        for environment in ("self-hosted", "", None):
            with self.subTest(environment=environment):
                self.assertEqual(self.leftOf(environment), UNUSED + USED)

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
            # The command itself is in the cgroup, whose limit leaves the runner 2 GiB.
            cgroup = pathlib.Path(root) / "sys" / "fs" / "cgroup" / "isoline-build"
            self.assertEqual((cgroup / "cgroup.procs").read_text(encoding="utf-8"), f"{pid}\n")
            meminfo = pathlib.Path("/proc/meminfo").read_text(encoding="utf-8")
            total = int(re.search(r"^MemTotal:\s+(\d+) kB$", meminfo, re.M)[1])
            self.assertEqual((cgroup / "memory.max").read_text(encoding="utf-8"), f"{total - 2 * 1024 * 1024}K\n")
        self.assertNotIn("::", output)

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


if __name__ == "__main__":
    unittest.main()
