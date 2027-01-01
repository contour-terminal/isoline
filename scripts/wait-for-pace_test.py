#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Tests wait-for-pace.sh with a pace-cc that gives prepared answers: that the wait ends only once three compiles in a
row were answered, and that it ends with a warning, and without the cache, when its time runs out."""

import os
import pathlib
import shutil
import subprocess
import sys
import tempfile
import unittest

SCRIPT = pathlib.Path(__file__).resolve().parent / "wait-for-pace.sh"
# A run is a second or two; past this one hangs, and fails.
DEADLINE = 60
HIT = "pace-cc: HIT key=1"
MISS = "pace-cc: MISS key=1"
BUSY = "pace-cc: cache unavailable (fetch exchange failed)"


# On Windows only from Git Bash, whose bash is then the first on PATH: another may be WSL's.
@unittest.skipIf(sys.platform == "win32" and "MSYSTEM" not in os.environ, "needs Git Bash's bash")
class WaitForPaceTest(unittest.TestCase):
    def run_(self, answers, wait):
        """The finished run with a pace-cc that gives @p answers, then the last again and again, and a wait of @p wait
        seconds; how often pace-cc ran; and what the run wrote to GITHUB_ENV."""
        with tempfile.TemporaryDirectory() as temporary:
            root = pathlib.Path(temporary)
            (root / "answers").write_text("".join(f"{answer}\n" for answer in answers), encoding="utf-8", newline="\n")
            fake = root / "pace-cc"
            fake.write_text('#!/bin/sh\nhere=$(dirname "$0")\necho "$PACE_TIMEOUT" >> "$here/calls"\n'
                            'line=$(sed -n "$(wc -l < "$here/calls")p" "$here/answers")\n'
                            'echo "${line:-$(tail -n 1 "$here/answers")}" >&2\n', encoding="utf-8", newline="\n")
            fake.chmod(0o755)
            (root / "env").touch()
            variables = os.environ | {"PACE_BIN": root.as_posix(), "RUNNER_TEMP": root.as_posix(), "RUNNER_OS": "Linux",
                                      "GITHUB_ENV": (root / "env").as_posix(), "STORE": "a-store",
                                      "ISOLINE_PACE_WAIT": str(wait), "ISOLINE_PACE_PAUSE": "0.05"}
            finished = subprocess.run([shutil.which("bash"), SCRIPT.as_posix()], env=variables,
                                      capture_output=True, text=True, timeout=DEADLINE)
            calls = (root / "calls").read_text(encoding="utf-8").split()
            # The configure's own exchange: a longer one would pass where the configure's fails.
            self.assertEqual(set(calls), {"2s"})
            return finished, len(calls), (root / "env").read_text(encoding="utf-8")

    def test_waitsUntilTheStoreIsServed(self):
        rows = [("warm", [HIT], 3),
                ("empty", [MISS, HIT], 3),
                ("never stored", [MISS], 3),
                # The first hit's answer comes before pace-kv reads the store.
                ("reading after a hit", [HIT, BUSY, BUSY, HIT], 6),
                ("reading after a miss", [MISS, HIT, BUSY, HIT], 6),
                ("starting", [BUSY, BUSY, HIT], 5)]
        for name, answers, expected in rows:
            with self.subTest(name):
                finished, calls, environment = self.run_(answers, wait=30)
                self.assertEqual((finished.returncode, calls, environment), (0, expected, ""), finished.stderr)
                self.assertIn(f" s ({expected} attempts)\n", finished.stdout)
                self.assertNotIn("::warning", finished.stdout)

    def test_warnsAndDropsTheCacheWhenTheTimeRunsOut(self):
        finished, _, environment = self.run_([HIT, BUSY], wait=1)
        self.assertEqual(finished.returncode, 0, finished.stderr)
        self.assertIn("::warning title=Compile cache::a-store: pace-kv did not serve its store", finished.stdout)
        self.assertIn(BUSY, finished.stdout)
        self.assertEqual(environment, "PACE_ADDR=\nPACE_UNUSED=1\n")


if __name__ == "__main__":
    unittest.main()
