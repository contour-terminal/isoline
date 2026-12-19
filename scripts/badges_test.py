#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Self-test of badges.py: the endpoint JSON it writes from fixture CI results, and the README check."""

import importlib.util
import json
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

SCRIPT = pathlib.Path(__file__).resolve().parent / "badges.py"
ROOT = SCRIPT.parent.parent


def loadBadges():
    """badges.py, by path, for its table: its file name is a module name, but the scripts are no package."""
    sys.dont_write_bytecode = True  # leave no __pycache__ in the source tree
    spec = importlib.util.spec_from_file_location("badges", SCRIPT)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


BADGES = loadBadges()

# Each claim of a static badge, and the build.yml job that alone vouches for it.
LANES = (("platforms", "Linux", "linux-clang-asan-build"), ("platforms", "macOS", "macos-clang-build"),
         ("platforms", "Windows", "windows-msvc-build"), ("architectures", "x86-64", "linux-clang-asan-build"),
         ("architectures", "arm64", "macos-clang-build"), ("compilers", "GCC 14", "linux-gcc-build"),
         ("compilers", "GCC 15", "linux-gcc-modules"), ("compilers", "GCC 16", "linux-gcc-cxx26"),
         ("compilers", "Clang 19", "linux-clang-modules"), ("compilers", "Clang 22", "linux-clang-asan-build"),
         ("compilers", "Apple Clang", "macos-clang-build"), ("compilers", "MSVC", "windows-msvc-build"))


def withoutJob(workflow, job):
    """The workflow's text with the job's block, from `  <job>:` to the next job, deleted."""
    lines = workflow.splitlines(True)
    start = lines.index(f"  {job}:\n")
    end = next((index for index in range(start + 1, len(lines)) if re.match(r"^  \S", lines[index])), len(lines))
    return "".join(lines[:start] + lines[end:])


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

    def test_shardsAreSummedAndAMissingOneIsUnknown(self):
        first = self.write("1.xml", junit(("spec.a", "spec", "run"), ("unit", "unit", "run")))
        second = self.write("2.xml", junit(("spec.b", "spec", "fail")))
        documents = self.run_("--spec-junit", str(first), "--spec-junit", str(second))
        self.assertEqual((documents["spec-tests"]["message"], documents["spec-tests"]["color"]), ("1/2 passed", "red"))
        missing = self.run_("--spec-junit", str(first), "--spec-junit", str(self.directory / "missing.xml"))
        self.assertUnknown(missing["spec-tests"])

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
        paths = {item.path for badge in BADGES.BADGES for item in badge.evidence} | {"README.md"}
        for pattern in paths:
            for source in ROOT.glob(pattern):
                target = self.directory / source.relative_to(ROOT)
                target.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(source, target)
        self.workflow = self.directory / ".github/workflows/build.yml"
        self.plan = self.directory / "scripts/ci-plan.py"

    def assertClaimFails(self, label, claim):
        result = self.run_()
        self.assertEqual(result.returncode, 1, f"{label}: {claim}")
        self.assertIn(f"the evidence of '{label}: {claim}'", result.stderr)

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
        # Each lane a badge claims, gone from the workflow: the claim fails, whatever other job remains.
        original = self.workflow.read_text(encoding="utf-8")
        for label, claim, job in LANES:
            with self.subTest(claim=claim, job=job):
                self.workflow.write_text(withoutJob(original, job), encoding="utf-8")
                self.assertClaimFails(label, claim)

    def test_lookalikeRunnersFail(self):
        # An anchored runner: macos-15-intel is no arm64 lane, ubuntu-24.04-arm no x86-64 one (the ASan and macOS
        # rows are the plan's, scripts/ci-plan.py).
        for path, old, new, label, claim in (
                (self.plan, '"runner": "macos-15", ', '"runner": "macos-15-intel", ', "architectures", "arm64"),
                (self.plan, '"arch": "x64", "runner": "ubuntu-24.04", ',
                 '"arch": "x64", "runner": "ubuntu-24.04-arm", ', "architectures", "x86-64")):
            original = path.read_text(encoding="utf-8")
            with self.subTest(new=new):
                path.write_text(original.replace(old, new), encoding="utf-8")
                self.assertClaimFails(label, claim)
                path.write_text(original, encoding="utf-8")

    def test_compilerVersionWithoutItsLaneFails(self):
        # The top-level version env stays, but no job builds with it any more.
        original = self.workflow.read_text(encoding="utf-8")
        for old, label, claim in (('-DCMAKE_CXX_COMPILER="g++-$GCC_VERSION"', "compilers", "GCC 14"),
                                  ('-DCMAKE_CXX_COMPILER="clang++-$LLVM_VERSION"', "compilers", "Clang 22")):
            with self.subTest(claim=claim):
                self.workflow.write_text(original.replace(old, '-DCMAKE_CXX_COMPILER="c++"'), encoding="utf-8")
                self.assertClaimFails(label, claim)

    def test_thirdPartyRuntimeDependencyFails(self):
        # Catch2 too, outside the tests: there it would be a runtime dependency.
        for path, line in (("cmake/IsolineDependencies.cmake", "find_package(fmt REQUIRED)\n"),
                           ("cmake/IsolineDependencies.cmake", "find_package(Catch2 3 REQUIRED)\n"),
                           ("src/isoline/CMakeLists.txt", "    CPMAddPackage(NAME zlib VERSION 1.3)\n"),
                           ("CMakeLists.txt", 'add_subdirectory("${PROJECT_SOURCE_DIR}/vendor/zstd")\n'),
                           ("tests/CMakeLists.txt", "find_package(GTest REQUIRED)\n")):
            with self.subTest(path=path, line=line):
                target = self.directory / path
                original = target.read_text(encoding="utf-8")
                target.write_text(original + line, encoding="utf-8")
                self.assertClaimFails("third-party runtime dependencies", "none")
                target.write_text(original, encoding="utf-8")

    def test_testOnlyCatch2Passes(self):
        for path, line in (("cmake/IsolineDependencies.cmake",
                            "if(ISOLINE_TESTING)\n    find_package(Catch2 3 REQUIRED)\nendif()\n"),
                           ("tests/CMakeLists.txt", "find_package(Catch2 3 REQUIRED)\n")):
            with self.subTest(path=path):
                target = self.directory / path
                original = target.read_text(encoding="utf-8")
                target.write_text(original + line, encoding="utf-8")
                result = self.run_()
                self.assertEqual(result.returncode, 0, result.stderr)
                target.write_text(original, encoding="utf-8")

    def test_missingBlockFails(self):
        readme = self.directory / "README.md"
        readme.write_text("# Isoline\n", encoding="utf-8")
        result = self.run_()
        self.assertEqual(result.returncode, 1)
        self.assertIn("no <!-- badges:begin -->", result.stderr)


if __name__ == "__main__":
    unittest.main()
