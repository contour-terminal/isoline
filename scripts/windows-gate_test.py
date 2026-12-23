#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Runs scripts/windows-gate.sh over a repository of its own, with a fake cmake and a fake ctest on PATH, and checks
that it passes only when ctest's report says every selected entry ran. Needs Linux: sh, git, flock, /proc/meminfo."""

import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

SCRIPTS = Path(__file__).resolve().parent
ENTRIES = ["alpha", "beta", "isoline_cli_test"]

FAKE_CMAKE = """#!/bin/sh
mkdir -p out/msvc-wine-debug && touch out/msvc-wine-debug/build.ninja
"""

# FAKE_FIRST and FAKE_RERUN describe the two runs: "<exit status> <name>=<kind>...", a report being written only when
# entries are named.
FAKE_CTEST = """#!/usr/bin/env python3
import os, sys
if any(a.startswith("--show-only") for a in sys.argv):
    print("{}")
    sys.exit(0)
words = os.environ["FAKE_RERUN" if "--rerun-failed" in sys.argv else "FAKE_FIRST"].split()
kinds = {"pass": ("run", ""), "fail": ("fail", '<failure message="Failed"/>'),
         "skip": ("notrun", '<skipped message="SKIP_RETURN_CODE=77"/>'),
         "disabled": ("disabled", ""), "notrun": ("notrun", '<skipped message="Unable to find executable"/>')}
if words[1:]:
    cases = "".join('<testcase name="%s" status="%s">%s</testcase>' % ((name,) + kinds[kind])
                    for name, kind in (word.split("=") for word in words[1:]))
    path = "out/msvc-wine-debug/" + sys.argv[sys.argv.index("--output-junit") + 1]
    with open(path, "w") as report:
        report.write("<testsuite>%s</testsuite>" % cases)
sys.exit(int(words[0]))
"""


def run_line(status, **kinds):
    """A fake run's description: every entry passes but those given, and None leaves an entry out of the report."""
    entries = {name: "pass" for name in ENTRIES} | kinds
    return " ".join([str(status)] + [f"{name}={kind}" for name, kind in entries.items() if kind])


class WindowsGate(unittest.TestCase):
    def setUp(self):
        self.scratch = Path(tempfile.mkdtemp(prefix="windows-gate-test-"))
        self.addCleanup(shutil.rmtree, self.scratch, ignore_errors=True)
        repository = self.scratch / "repository"
        (repository / "scripts").mkdir(parents=True)
        (repository / "cmake" / "toolchains").mkdir(parents=True)
        for name in ("windows-gate.sh", "windows-gate-report.py"):
            shutil.copy(SCRIPTS / name, repository / "scripts" / name)
        (repository / "scripts" / "ctest-shards.py").write_text(f"print({chr(10).join(ENTRIES)!r})\n")
        (repository / "CMakePresets.json").write_text("{}\n")
        (repository / "cmake" / "toolchains" / "windows-msvc-wine-cross.cmake").write_text("\n")
        fakes = self.scratch / "bin"
        fakes.mkdir()
        for name, text in (("cmake", FAKE_CMAKE), ("ctest", FAKE_CTEST)):
            (fakes / name).write_text(text)
            (fakes / name).chmod(0o755)
        self.environment = {key: value for key, value in os.environ.items()
                            if not key.startswith(("GIT_", "ISOLINE_"))}
        self.environment |= {
            "PATH": f"{fakes}{os.pathsep}{os.environ['PATH']}", "HOME": str(self.scratch),
            "ISOLINE_GATE_HOME": str(self.scratch / "home"), "ISOLINE_GATE_MIN_GB": "0",
            "ISOLINE_GATE_CACHE": "off", "MSVC_WINE_ROOT": str(self.scratch),
            "GIT_CONFIG_GLOBAL": os.devnull, "GIT_AUTHOR_NAME": "t", "GIT_AUTHOR_EMAIL": "t@invalid",
            "GIT_COMMITTER_NAME": "t", "GIT_COMMITTER_EMAIL": "t@invalid",
        }
        for command in (["init", "-q"], ["add", "."], ["commit", "-qm", "t"]):
            subprocess.run(["git", "-C", str(repository), *command], check=True, env=self.environment)
        self.gate_script = repository / "scripts" / "windows-gate.sh"

    def gate(self, first, rerun="0"):
        return subprocess.run(["sh", str(self.gate_script), "--force"], capture_output=True, text=True, timeout=60,
                              env=self.environment | {"FAKE_FIRST": first, "FAKE_RERUN": rerun})

    def assert_passes(self, result, count):
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn(f"{count} of {len(ENTRIES)} entries passed", result.stdout)
        self.assertTrue(result.stdout.endswith("windows-gate: passed\n"), result.stdout)

    def assert_fails(self, result, message):
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertNotIn("windows-gate: passed", result.stdout)
        self.assertIn(message, result.stderr)

    def test_all_pass(self):
        self.assert_passes(self.gate(run_line(0)), 3)

    def test_known_failure(self):
        line = run_line(8, isoline_cli_test="fail")
        result = self.gate(line, "8 isoline_cli_test=fail")
        self.assert_passes(result, 2)
        self.assertIn("failing under wine", result.stdout)

    def test_unknown_failure(self):
        self.assert_fails(self.gate(run_line(8, beta="fail"), "8 beta=fail"), "windows-gate: FAILED: beta")

    def test_failure_that_passes_alone(self):
        self.assert_passes(self.gate(run_line(8, beta="fail"), "0 beta=pass"), 3)

    def test_no_report(self):
        self.assert_fails(self.gate("8"), "ctest wrote no report")

    def test_report_of_an_earlier_run(self):
        self.assert_passes(self.gate(run_line(0)), 3)
        self.assert_fails(self.gate("8"), "ctest wrote no report")

    def test_fewer_entries_than_asked(self):
        self.assert_fails(self.gate(run_line(0, beta=None)), "lacks 1 of 3 entries, the first beta")

    def test_interrupted(self):
        self.assert_fails(self.gate(run_line(130)), "ctest ended with status 130")

    def test_rerun_without_a_report(self):
        self.assert_fails(self.gate(run_line(8, beta="fail"), "8"), "ctest wrote no report")

    def test_not_run(self):
        line = run_line(8, isoline_cli_test="notrun")
        self.assert_fails(self.gate(line, "8 isoline_cli_test=notrun"), "windows-gate: FAILED: isoline_cli_test")

    def test_skipped_and_disabled(self):
        self.assert_passes(self.gate(run_line(0, alpha="skip", beta="disabled")), 3)


if __name__ == "__main__":
    if sys.platform != "linux":
        sys.exit("windows-gate_test: the gate runs on Linux only")
    unittest.main()
