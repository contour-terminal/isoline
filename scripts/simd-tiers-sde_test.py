#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Self-test of simd-tiers-sde.py: each chip's rule, when a spec directory runs, and what runs under SDE."""

import contextlib
import importlib.util
import io
import json
import pathlib
import re
import tempfile
import threading
import types
import unittest

SCRIPTS = pathlib.Path(__file__).resolve().parent
SCRIPT = SCRIPTS / "simd-tiers-sde.py"


def loadSimdTiersSde():
    """Loads simd-tiers-sde.py by path: its name is not an importable module name."""
    spec = importlib.util.spec_from_file_location("simd_tiers_sde", SCRIPT)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


sde = loadSimdTiersSde()
CHIPS = {chip.name: chip for chip in sde.CHIPS}

SKIPS = """\
# A comment row: wasm3 core/simd/simd_const 1
wasm3 core/simd/simd_address 45 X64
wasm3 core/relaxed-simd/relaxed_min_max 25 Arm64
wasm3 core/simd_lookalike/x 3
proposals core/relaxed-simd/x 4
"""


def junit(*cases):
    """A Catch2 JUnit report of @p cases: (name, skipped)."""
    body = "".join(f'<testcase name="{name}">{"<skipped/>" if skipped else ""}</testcase>' for name, skipped in cases)
    return f'<testsuites><testsuite name="isoline_test">{body}</testsuite></testsuites>'


class FakeRun:
    """A subprocess.run that records each command and answers from @p answer(command, kwargs)."""

    def __init__(self, answer):
        self.commands = []
        self._answer = answer
        self._lock = threading.Lock()

    def __call__(self, command, **kwargs):
        with self._lock:
            self.commands.append((command, kwargs))
        code, stdout = self._answer(command, kwargs)
        return types.SimpleNamespace(returncode=code, stdout=stdout, stderr="")


def catch2Answer(cases, code=0):
    """An answer that writes the JUnit report of @p cases where the command asks for it."""
    def answer(command, kwargs):
        for argument in command:
            if argument.startswith("junit::out="):
                pathlib.Path(argument.removeprefix("junit::out=")).write_text(junit(*cases), encoding="utf-8")
        return code, ""
    return answer


def quietly(function, *arguments, **keywords):
    with contextlib.redirect_stdout(io.StringIO()):
        return function(*arguments, **keywords)


class ChipsTest(unittest.TestCase):
    def test_haswellAllowsSkipsAndIceLakeRefusesThem(self):
        self.assertEqual(CHIPS["hsw"].skips, sde.Skips.ALLOWED)
        self.assertEqual(CHIPS["icx"].skips, sde.Skips.REFUSED)
        self.assertEqual(len(CHIPS), len(sde.CHIPS))

    def test_aPassingRunIsNoError(self):
        for chip in sde.CHIPS:
            with self.subTest(chip=chip.name):
                self.assertIsNone(sde.catch2Verdict(chip, 0, [("SimdTierTable.a", False)]))

    def test_aSkipFailsOnlyWhereTheChipRefusesIt(self):
        cases = [("SimdTierTable.a", False), ("SimdTierTable.b", True)]
        self.assertIsNone(sde.catch2Verdict(CHIPS["hsw"], 0, cases))
        self.assertIn("1 of 2 [simd] cases skipped: SimdTierTable.b", sde.catch2Verdict(CHIPS["icx"], 0, cases))

    def test_catch2sAllSkippedStatusPassesOnlyWhereSkipsAre(self):
        cases = [("SimdTierTable.b", True)]
        self.assertIsNone(sde.catch2Verdict(CHIPS["hsw"], sde.CATCH2_ALL_SKIPPED, cases))
        self.assertIsNotNone(sde.catch2Verdict(CHIPS["icx"], sde.CATCH2_ALL_SKIPPED, cases))

    def test_aFailureOrAnEmptyRunFails(self):
        for chip in sde.CHIPS:
            with self.subTest(chip=chip.name):
                self.assertIn("failed (exit status 42)", sde.catch2Verdict(chip, 42, [("SimdTierTable.a", False)]))
                # SDE's chip check aborts on an EVEX instruction: exit status 1, a report perhaps cut short.
                self.assertIn("failed (exit status 1)", sde.catch2Verdict(chip, 1, [("SimdTierTable.a", False)]))
                self.assertIn("no [simd] case ran", sde.catch2Verdict(chip, 1, []))


class SpecDirectoriesTest(unittest.TestCase):
    def test_aDirectoryWaitsWhileX86_64SkipsAnyOfIt(self):
        self.assertEqual(sde.skippedDirectories(SKIPS), {"core/simd"})
        self.assertEqual(sde.skippedDirectories("wasm3 core/relaxed-simd/relaxed_laneselect 12\n"),
                         {"core/relaxed-simd"})
        self.assertEqual(sde.skippedDirectories(""), set())

    def test_theTreesSkipsFileReads(self):
        text = (SCRIPTS.parent / sde.COMPILED_SKIPS).read_text(encoding="utf-8")
        self.assertLessEqual(sde.skippedDirectories(text), set(sde.SPEC_DIRECTORIES))

    def test_thePatternSelectsTheDirectorysCompiledTestsInEveryMode(self):
        pattern = re.compile(sde.specPattern("core/simd"))
        for mode in sde.SPEC_MODES:
            self.assertTrue(pattern.search(f"spec.compiled.{mode}.wasm3.core.simd.simd_address"))
        for name in ("spec.compiled.production.wasm3.core.relaxed-simd.relaxed_min_max",
                     "spec.compiled.production.wasm3.core.simd_lookalike.x",
                     "spec.compiled-guard.a.production.wasm3.core.simd.simd_address",
                     "spec.compiled-object.production.wasm3.core.simd.simd_address",
                     "spec.interpreter.switch.wasm3.core.simd.simd_address",
                     "spec.wasm3.core.simd.simd_address"):
            with self.subTest(name=name):
                self.assertFalse(pattern.search(name))
        self.assertTrue(re.search(sde.specPattern("core/relaxed-simd"),
                                  "spec.compiled.deterministic.wasm3.core.relaxed-simd.relaxed_min_max"))

    def test_theModesAreTheSpecSuites(self):
        text = (SCRIPTS.parent / "tests" / "spec" / "CMakeLists.txt").read_text(encoding="utf-8")
        self.assertIn(f"set(specCompiledModes {' '.join(sde.SPEC_MODES)})", text)


class TaggedCasesTest(unittest.TestCase):
    def test_aTaggedCaseIsCountedOverLinesAndBesideOtherTags(self):
        with tempfile.TemporaryDirectory() as scratch:
            root = pathlib.Path(scratch)
            (root / "src" / "isoline" / "compiler").mkdir(parents=True)
            (root / "src" / "isoline" / "compiler" / "A_test.cpp").write_text(
                'TEST_CASE("A.one", "[simd]")\nTEST_CASE("A.two",\n          "[slow][simd]")\n'
                'TEST_CASE("A.three", "[simdx]")\nTEST_CASE("A.four")\n', encoding="utf-8")
            (root / "src" / "isoline" / "compiler" / "A.cpp").write_text('TEST_CASE("A.five", "[simd]")\n',
                                                                       encoding="utf-8")
            self.assertEqual(sde.taggedCaseCount(root), 2)

    def test_theTreeIsRead(self):
        self.assertGreaterEqual(sde.taggedCaseCount(SCRIPTS.parent), 0)


class RunTest(unittest.TestCase):
    # The fake build trees are POSIX paths on every host (PurePosixPath), so that the commands and messages
    # they make read alike on Windows, whose Path would spell /b as \b.

    def test_theSimdCasesRunUnderTheChip(self):
        run = FakeRun(catch2Answer([("SimdTierTable.a", False)]))
        self.assertIsNone(quietly(sde.runCatch2, pathlib.PurePosixPath("/sde/sde64"), pathlib.PurePosixPath("/b"), CHIPS["icx"], run))
        command = run.commands[0][0]
        self.assertEqual(command[:5], ["/sde/sde64", "-icx", "--", "/b/src/isoline/isoline_test", "[simd]"])

    def test_aMissingReportIsNoCaseRun(self):
        run = FakeRun(lambda command, kwargs: (1, ""))
        self.assertIn("no [simd] case ran", quietly(sde.runCatch2, "sde64", pathlib.PurePosixPath("/b"), CHIPS["hsw"], run))

    def test_eachSpecTestRunsUnderTheChipInItsDirectory(self):
        listing = {"tests": [
            {"name": "spec.compiled.production.wasm3.core.simd.a", "command": ["/b/runner", "a.wast"],
             "properties": [{"name": "WORKING_DIRECTORY", "value": "/b/tests/spec"}]},
            {"name": "spec.compiled.deterministic.wasm3.core.simd.a", "command": ["/b/runner", "b.wast"]},
        ]}

        def answer(command, kwargs):
            if command[0] == "ctest":
                return 0, json.dumps(listing)
            return (3 if "b.wast" in command else 0), ""

        run = FakeRun(answer)
        errors = quietly(sde.runSpec, "sde64", pathlib.PurePosixPath("/b"), CHIPS["hsw"], "core/simd", 2, run)
        self.assertEqual(errors, ["sde64 -hsw: spec.compiled.deterministic.wasm3.core.simd.a failed (exit status 3)"])
        ctest = run.commands[0][0]
        self.assertEqual(ctest[:5], ["ctest", "--test-dir", "/b", "--show-only=json-v1", "-R"])
        self.assertEqual(ctest[5], sde.specPattern("core/simd"))
        ran = sorted((command, kwargs["cwd"]) for command, kwargs in run.commands[1:])
        self.assertEqual(ran, [(["sde64", "-hsw", "--", "/b/runner", "a.wast"], "/b/tests/spec"),
                               (["sde64", "-hsw", "--", "/b/runner", "b.wast"], "/b")])

    def test_aDirectoryWithoutTestsFails(self):
        run = FakeRun(lambda command, kwargs: (0, json.dumps({"tests": []})))
        self.assertEqual(quietly(sde.runSpec, "sde64", pathlib.PurePosixPath("/b"), CHIPS["icx"], "core/simd", 1, run),
                         ["sde64 -icx: no compiled spec test of core/simd in /b"])


class MainTest(unittest.TestCase):
    def tree(self, scratch, skips, tagged):
        root = pathlib.Path(scratch)
        (root / "src" / "isoline").mkdir(parents=True)
        (root / "src" / "isoline" / "A_test.cpp").write_text(
            'TEST_CASE("A.one", "[simd]")\n' if tagged else 'TEST_CASE("A.one")\n', encoding="utf-8")
        (root / "tests" / "spec").mkdir(parents=True)
        (root / "tests" / "spec" / "compiled-skips.txt").write_text(skips, encoding="utf-8")
        return root

    def test_everyChipRunsTheSimdCasesAndTheLoweredDirectories(self):
        with tempfile.TemporaryDirectory() as scratch:
            root = self.tree(scratch, "wasm3 core/simd/simd_address 45 X64\n", tagged=True)
            listing = json.dumps({"tests": [{"name": "spec.compiled.production.wasm3.core.relaxed-simd.a",
                                             "command": ["runner"]}]})

            def answer(command, kwargs):
                if command[0] == "ctest":
                    return 0, listing
                return catch2Answer([("A.one", False)])(command, kwargs)

            run = FakeRun(answer)
            code = quietly(sde.main, ["--sde", "sde64", "--build", "/b", "--root", str(root)], run=run)
            self.assertEqual(code, 0)
            chips = [command[1] for command, _ in run.commands if command[0] == "sde64"]
            self.assertEqual(chips, ["-hsw", "-hsw", "-icx", "-icx"])
            patterns = [command[5] for command, _ in run.commands if command[0] == "ctest"]
            self.assertEqual(patterns, [sde.specPattern("core/relaxed-simd")] * 2)

    def test_aTreeWithoutSimdCasesAndUnloweredDirectoriesRunsNothing(self):
        skips = "wasm3 core/simd/simd_address 45 X64\nwasm3 core/relaxed-simd/relaxed_min_max 25 X64\n"
        with tempfile.TemporaryDirectory() as scratch:
            root = self.tree(scratch, skips, tagged=False)
            run = FakeRun(lambda command, kwargs: self.fail(f"ran {command}"))
            self.assertEqual(quietly(sde.main, ["--sde", "sde64", "--root", str(root)], run=run), 0)

    def test_oneChipAloneAndAFailureFails(self):
        with tempfile.TemporaryDirectory() as scratch:
            root = self.tree(scratch, "wasm3 core/simd/a 1\nwasm3 core/relaxed-simd/b 1\n", tagged=True)
            run = FakeRun(catch2Answer([("A.one", True)]))
            code = quietly(sde.main, ["--sde", "sde64", "--root", str(root), "--chip", "icx"], run=run)
            self.assertEqual(code, 1)
            self.assertEqual([command[1] for command, _ in run.commands], ["-icx"])


if __name__ == "__main__":
    unittest.main()
