#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Tests drop-unused-apt-sources.sh: what it removes and keeps, that it leaves every machine but a GitHub-hosted runner
alone, and that each `apt-get update` of the workflows comes after it."""

import os
import pathlib
import re
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parent.parent
SCRIPT = ROOT / "scripts" / "drop-unused-apt-sources.sh"
SOURCES = {
    "microsoft-prod.list": "deb [arch=amd64 signed-by=/k.gpg] https://packages.microsoft.com/ubuntu/24.04/prod noble main\n",
    "google-chrome.sources": "Types: deb\nURIs: https://dl.google.com/linux/chrome/deb/\nSuites: stable\n",
    "ubuntu.sources": "Types: deb\nURIs: mirror+file:/etc/apt/apt-mirrors.txt\nSuites: noble noble-updates\n",
    "llvm.list": "deb https://apt.llvm.org/noble/ llvm-toolchain-noble-22 main\n",
}


@unittest.skipIf(sys.platform == "win32", "apt is Linux's")
class DropTest(unittest.TestCase):
    def leftOf(self, environment):
        """The files of SOURCES left after a run with RUNNER_ENVIRONMENT @p environment, None for unset."""
        with tempfile.TemporaryDirectory() as directory:
            for name, text in SOURCES.items():
                (pathlib.Path(directory) / name).write_text(text, encoding="utf-8")
            variables = {key: value for key, value in os.environ.items() if key != "RUNNER_ENVIRONMENT"}
            if environment is not None:
                variables["RUNNER_ENVIRONMENT"] = environment
            subprocess.run(["sh", str(SCRIPT), directory], check=True, env=variables, capture_output=True)
            return {path.name for path in pathlib.Path(directory).iterdir()}

    def test_dropsWhatNoJobUsesOnAHostedRunner(self):
        self.assertEqual(self.leftOf("github-hosted"), {"ubuntu.sources", "llvm.list"})

    def test_leavesEveryOtherMachineAlone(self):
        for environment in ("self-hosted", "", None):
            with self.subTest(environment=environment):
                self.assertEqual(self.leftOf(environment), set(SOURCES))


class WorkflowsTest(unittest.TestCase):
    def test_everyUpdateComesAfterIt(self):
        for path in sorted((ROOT / ".github").rglob("*.yml")):
            lines = path.read_text(encoding="utf-8").splitlines()
            for index, line in enumerate(lines):
                if re.search(r"\bapt-get update\b", line) and not line.lstrip().startswith("#"):
                    with self.subTest(file=str(path.relative_to(ROOT)), line=index + 1):
                        self.assertIn("scripts/drop-unused-apt-sources.sh", lines[index - 1])
        action = (ROOT / ".github" / "actions" / "install-llvm" / "action.yml").read_text(encoding="utf-8")
        self.assertLess(action.index("drop-unused-apt-sources.sh"), action.index("installLlvm() {"))


if __name__ == "__main__":
    unittest.main()
