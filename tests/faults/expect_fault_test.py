#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""expect_fault.py on fake probes: Python children that die of a signal, exit, hang or print."""

import os
import pathlib
import subprocess
import sys
import unittest

SCRIPT = pathlib.Path(__file__).with_name("expect_fault.py")


def expect(*arguments, child):
    """expect_fault.py's exit status for @p arguments, running a Python child of source @p child."""
    command = [sys.executable, "-I", str(SCRIPT), *arguments, "--", sys.executable, "-I", "-c", child]
    return subprocess.run(command, capture_output=True, text=True, check=False).returncode


DIES_OF_SEGV = "import os, signal; os.kill(os.getpid(), signal.SIGSEGV)"
DIES_OF_BUS = "import os, signal; os.kill(os.getpid(), signal.SIGBUS)"


class ExpectFaultTest(unittest.TestCase):
    @unittest.skipIf(os.name == "nt", "Windows has no signals to die of")
    def test_signal(self):
        self.assertEqual(expect("--expect", "signal:SEGV", child=DIES_OF_SEGV), 0)
        self.assertEqual(expect("--expect", "signal:BUS", child=DIES_OF_SEGV), 1)
        self.assertEqual(expect("--expect", "signal:SEGV", child=DIES_OF_BUS), 1)
        self.assertEqual(expect("--expect", "signal:SEGV", child="pass"), 1)
        # Either of several endings.
        self.assertEqual(expect("--expect", "signal:SEGV,signal:BUS", child=DIES_OF_BUS), 0)
        self.assertEqual(expect("--expect", "signal:SEGV,signal:BUS", child=DIES_OF_SEGV), 0)
        self.assertEqual(expect("--expect", "signal:SEGV,exit:3", child="pass"), 1)

    def test_exit(self):
        self.assertEqual(expect("--expect", "exit:42", child="raise SystemExit(42)"), 0)
        self.assertEqual(expect("--expect", "exit:42", child="raise SystemExit(43)"), 1)
        self.assertEqual(expect("--expect", "exit:0", child="pass"), 0)

    def test_windows(self):
        # On Windows the 32-bit code itself; on a POSIX host (wine) its low byte, which is what a child
        # exiting with the code leaves too.
        self.assertEqual(expect("--expect", "windows:0xC0000005", child="raise SystemExit(0xC0000005)"), 0)
        self.assertEqual(expect("--expect", "windows:0xC0000005", child="raise SystemExit(0xC0000409)"), 1)

    def test_timeout(self):
        # A child that loops is killed at the timeout and fails, whatever was expected.
        self.assertEqual(expect("--expect", "exit:0", "--timeout", "1", child="import time; time.sleep(30)"), 1)

    def test_output(self):
        child = "import sys; sys.stderr.write('the handler ran\\n'); raise SystemExit(3)"
        self.assertEqual(expect("--expect", "exit:3", "--output", "the handler ran", child=child), 0)
        self.assertEqual(expect("--expect", "exit:3", "--output", "another", child=child), 1)

    def test_skip_status(self):
        # The skip status passes through, whatever was expected; any other ending is judged as before.
        self.assertEqual(expect("--expect", "signal:ILL", "--skip-status", "4", child="raise SystemExit(4)"), 4)
        self.assertEqual(expect("--expect", "exit:0", "--skip-status", "4", child="pass"), 0)
        self.assertEqual(expect("--expect", "exit:0", "--skip-status", "4", child="raise SystemExit(5)"), 1)

    def test_malformed(self):
        self.assertEqual(expect("--expect", "status:3", child="pass"), 2)
        self.assertEqual(expect("--expect", "signal:NOSUCH", child="pass"), 2)
        self.assertEqual(expect("--expect", "exit:three", child="pass"), 2)
        self.assertEqual(expect("--expect", "exit:0,bogus", child="pass"), 2)


if __name__ == "__main__":
    unittest.main()
