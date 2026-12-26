#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Tests hosted-build.sh: that it returns its command's status, what it removes and keeps, that it logs the room left
while the command runs and after it, and that it only runs the command on every machine but a GitHub-hosted runner. That
the workflows' builds go through it is ci-plan_test.py's."""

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
    def run_(self, environment, command, root):
        """The finished run of the script on shell @p command, with RUNNER_ENVIRONMENT @p environment, None for unset,
        and @p root for the runner's root directory."""
        variables = {key: value for key, value in os.environ.items() if key != "RUNNER_ENVIRONMENT"}
        variables |= {"ISOLINE_HOSTED_ROOT": root, "ISOLINE_HOSTED_INTERVAL": "0.2"}
        if environment is not None:
            variables["RUNNER_ENVIRONMENT"] = environment
        return subprocess.run([str(SCRIPT), "sh", "-c", command], env=variables, capture_output=True, text=True,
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


if __name__ == "__main__":
    unittest.main()
