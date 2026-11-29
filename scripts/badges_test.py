#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Self-test of badges.py: the endpoint JSON it writes from fixture CI results, and the README check."""

import json
import pathlib
import shutil
import subprocess
import sys
import tempfile
import unittest

SCRIPT = pathlib.Path(__file__).resolve().parent / "badges.py"
ROOT = SCRIPT.parent.parent

# The shields.io endpoint schema's keys, and the endpoint badges of the table.
SCHEMA_KEYS = {"schemaVersion", "label", "message", "color"}
ENDPOINTS = ("spec-tests", "coverage", "sanitizers")


def junit(*cases):
    """A ctest --output-junit report of (name, labels, status) test cases."""
    rows = "".join(f'<testcase name="{name}" status="{status}"><properties>'
                   f'<property name="cmake_labels" value="{labels}"/></properties></testcase>'
                   for name, labels, status in cases)
    return f'<?xml version="1.0" encoding="UTF-8"?><testsuite tests="{len(cases)}">{rows}</testsuite>'


class BadgesJsonTest(unittest.TestCase):
    def setUp(self):
        self.directory = pathlib.Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.directory)
        self.out = self.directory / "badges"

    def write(self, name, text):
        path = self.directory / name
        path.write_text(text, encoding="utf-8")
        return path

    def run_(self, *options):
        result = subprocess.run([sys.executable, "-I", str(SCRIPT), "json", str(self.out), *options],
                                capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        documents = {path.stem: json.loads(path.read_text(encoding="utf-8")) for path in self.out.glob("*.json")}
        self.assertEqual(set(documents), set(ENDPOINTS))
        for name, document in documents.items():
            self.assertEqual(set(document), SCHEMA_KEYS, name)
            self.assertEqual(document["schemaVersion"], 1, name)
            for key in ("label", "message", "color"):
                self.assertIsInstance(document[key], str, name)
                self.assertTrue(document[key], name)
        return documents

    def assertUnknown(self, document):
        self.assertEqual((document["message"], document["color"]), ("unknown", "lightgrey"))

    def test_noInputIsUnknownEverywhere(self):
        for document in self.run_().values():
            self.assertUnknown(document)

    def test_measuredResults(self):
        report = self.write("junit.xml", junit(("spec.a", "spec", "run"), ("spec.b", "spec", "run"),
                                               ("unit", "unit", "fail")))
        totals = self.write("totals.json", json.dumps({"lines": {"covered": 912, "count": 1000},
                                                       "branches": {"covered": 3, "count": 4}}))
        documents = self.run_("--spec-junit", str(report), "--coverage-totals", str(totals),
                              "--job", "coverage=success", "--job", "asan=success", "--job", "tsan=success")
        self.assertEqual((documents["spec-tests"]["message"], documents["spec-tests"]["color"]),
                         ("2/2 passed", "brightgreen"))
        self.assertEqual(documents["coverage"]["message"], "lines 91.2% | branches 75.0%")
        self.assertEqual(documents["coverage"]["color"], "brightgreen")
        self.assertEqual(documents["sanitizers"]["message"], "ASan + UBSan | TSan passing")

    def test_failingSpecTestsAreCounted(self):
        report = self.write("junit.xml", junit(("spec.a", "spec", "run"), ("spec.b", "lint;spec", "fail"),
                                               ("spec.c", "spec", "notrun")))
        documents = self.run_("--spec-junit", str(report))
        self.assertEqual((documents["spec-tests"]["message"], documents["spec-tests"]["color"]), ("1/3 passed", "red"))

    def test_reportWithoutSpecTestsOrMalformedIsUnknown(self):
        unitOnly = self.write("a.xml", junit(("u", "unit", "run")))
        self.assertUnknown(self.run_("--spec-junit", str(unitOnly))["spec-tests"])
        self.assertUnknown(self.run_("--spec-junit", str(self.write("b.xml", "<testsuite")))["spec-tests"])
        self.assertUnknown(self.run_("--spec-junit", str(self.directory / "missing.xml"))["spec-tests"])

    def test_coverageOfAFailedJobIsUnknown(self):
        # The totals exist, but a failed job's tests may have stopped early: no number is better than a wrong one.
        totals = self.write("totals.json", json.dumps({"lines": {"covered": 1, "count": 2},
                                                       "branches": {"covered": 1, "count": 2}}))
        self.assertUnknown(self.run_("--coverage-totals", str(totals), "--job", "coverage=failure")["coverage"])
        self.assertUnknown(self.run_("--coverage-totals", str(totals))["coverage"])
        malformed = self.write("malformed.json", "{}")
        self.assertUnknown(self.run_("--coverage-totals", str(malformed), "--job", "coverage=success")["coverage"])

    def test_sanitizers(self):
        failing = self.run_("--job", "asan=success", "--job", "tsan=failure")["sanitizers"]
        self.assertEqual((failing["message"], failing["color"]), ("TSan failing", "red"))
        self.assertUnknown(self.run_("--job", "asan=success", "--job", "tsan=cancelled")["sanitizers"])
        self.assertUnknown(self.run_("--job", "asan=failure", "--job", "tsan=skipped")["sanitizers"])
        self.assertUnknown(self.run_("--job", "asan=success")["sanitizers"])


class BadgesReadmeTest(unittest.TestCase):
    def setUp(self):
        self.directory = pathlib.Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.directory)
        # A copy of every file the static badges' evidence reads, and the README.
        for path in ("README.md", "LICENSE", "CMakeLists.txt", "AGENT.md", "scripts/tools.lock",
                     ".github/workflows/build.yml"):
            (self.directory / path).parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(ROOT / path, self.directory / path)

    def run_(self, *options):
        return subprocess.run([sys.executable, "-I", str(SCRIPT), "readme", "--root", str(self.directory), *options],
                              capture_output=True, text=True)

    def test_repositoryIsCurrent(self):
        result = self.run_()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_editedBlockFailsAndUpdateRestoresIt(self):
        readme = self.directory / "README.md"
        current = readme.read_text(encoding="utf-8")
        readme.write_text(current.replace("x86--64", "x86--64%20%7C%20s390x"), encoding="utf-8")
        result = self.run_()
        self.assertEqual(result.returncode, 1)
        self.assertIn("run it with --update", result.stderr)
        self.assertEqual(self.run_("--update").returncode, 0)
        self.assertEqual(readme.read_text(encoding="utf-8"), current)

    def test_staleEvidenceFails(self):
        # A CI lane the badge claims, gone from the workflow.
        workflow = self.directory / ".github/workflows/build.yml"
        workflow.write_text(workflow.read_text(encoding="utf-8").replace("runs-on: macos-15", "runs-on: ubuntu-24.04"),
                            encoding="utf-8")
        result = self.run_()
        self.assertEqual(result.returncode, 1)
        self.assertIn("the evidence of the 'architectures: x86-64 | arm64' badge", result.stderr)

    def test_missingBlockFails(self):
        readme = self.directory / "README.md"
        readme.write_text("# Isoline\n", encoding="utf-8")
        result = self.run_()
        self.assertEqual(result.returncode, 1)
        self.assertIn("no <!-- badges:begin -->", result.stderr)


if __name__ == "__main__":
    unittest.main()
