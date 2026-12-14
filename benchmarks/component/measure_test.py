#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Self-test of measure.py's pinned counts (`check`): which cells moved, when a tree is skipped, and what a tree
names as its compiler and build type."""

import contextlib
import importlib.util
import io
import pathlib
import tempfile
import unittest
import unittest.mock

HERE = pathlib.Path(__file__).resolve().parent
SPEC = importlib.util.spec_from_file_location("measure", HERE / "measure.py")
measure = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(measure)


def baselineOf(cells, tolerance=0.002, compiler="Clang 22"):
    return {"architecture": "aarch64", "compiler": compiler, "releaseFlags": "-O3 -DNDEBUG", "tolerance": tolerance,
            "bar": {"path": "typed", "over": "hand-written", "limit": 0.99}, "instructions": cells}


# (pinned count, measured count, moved): the tolerance is 0.2 % of the pinned count, either way.
MOVES = [
    (1000, 1000, False),
    (1000, 1002, False),
    (1000, 998, False),
    (1000, 1002.5, True),
    (1000, 997.5, True),
    (3668.3, 3584.4, True),
]

# (typed, hand-written, missed): the bar is typed / hand-written at most 0.99.
BARS = [
    (990, 1000, False),
    (989, 1000, False),
    (991, 1000, True),
    (3584.3, 3649.7, False),
    (3668.3, 3649.7, True),
]

# (build type, valgrind, cross build, skipped): the check needs a native Release tree and valgrind.
SKIPS = [
    ("Release", "/usr/bin/valgrind", False, False),
    ("Release", "/usr/bin/valgrind", True, True),
    ("Debug", "/usr/bin/valgrind", False, True),
    ("RelWithDebInfo", "/usr/bin/valgrind", False, True),
    ("", "/usr/bin/valgrind", False, True),
    ("Release", None, False, True),
]

# (compiler, Release flags, processor, pins skipped): the pinned counts are Clang 22's at -O3 -DNDEBUG for
# aarch64; any other compiler, flags or processor still check the bar.
PINS = [
    ("Clang 22", "-O3 -DNDEBUG", "aarch64", False),
    ("Clang 21", "-O3 -DNDEBUG", "aarch64", True),
    ("GNU 22", "-O3 -DNDEBUG", "aarch64", True),
    ("MSVC 19", "-O3 -DNDEBUG", "aarch64", True),
    ("Clang 22", "-O2", "aarch64", True),
    ("Clang 22", "", "aarch64", True),
    ("Clang 22", "-O3 -DNDEBUG", "x86_64", True),
    ("Clang 22", "-O3 -DNDEBUG", "", True),
]


class MovedCellsTest(unittest.TestCase):
    def testTheToleranceIsRelativeAndTwoSided(self):
        for pinned, count, moved in MOVES:
            with self.subTest(pinned=pinned, count=count):
                baseline = baselineOf({"interpreter": {"render": {"typed": pinned}}})
                found = measure.movedCells(baseline, {"interpreter": {"render": {"typed": count}}})
                self.assertEqual(found, [("interpreter", "render", "typed", pinned, count)] if moved else [])

    def testEveryCellIsCompared(self):
        cells = {"interpreter": {"load": {"typed": 10, "hand-written": 20}, "render": {"typed": 30}},
                 "reference": {"update": {"typed": 40}}}
        measured = {"interpreter": {"load": {"typed": 10, "hand-written": 25}, "render": {"typed": 31}},
                    "reference": {"update": {"typed": 40}}}
        self.assertEqual(measure.movedCells(baselineOf(cells), measured),
                         [("interpreter", "load", "hand-written", 20, 25), ("interpreter", "render", "typed", 30, 31)])


class SteadyStateTest(unittest.TestCase):
    """A count is the steady state: W calls of the phase run before the N it is taken over, in both runs."""

    def testTheWarmUpRunsInBothRuns(self):
        self.assertEqual(measure.countedRuns(1000, 100), (1100, 100))
        self.assertEqual(measure.countedRuns(1000, 0), (1000, 0))

    def testAPerCallCountLeavesTheWarmUpOut(self):
        # A process of 10 instructions, a warm-up of 100 calls of 3, then 1000 calls of 2.
        self.assertEqual(measure.perCallInstructions(10 + 300 + 2000, 10 + 300, 1000, 100), 2.0)

    def testAShorterLongerRunIsRefused(self):
        with self.assertRaises(measure.Refused):
            measure.perCallInstructions(10, 11, 1000, 100)

    def testTheListingNamesEachPhasesWarmUp(self):
        tables = measure.tablesFrom("path typed\nphase load 1000 100\nphase render 1000 0\nengine interpreter\n")
        self.assertEqual(tables, {"paths": ["typed"], "phases": [("load", 1000, 100), ("render", 1000, 0)],
                                  "engines": ["interpreter"]})


class BarTest(unittest.TestCase):
    def testTypedOverHandWrittenAtMostTheLimit(self):
        for typed, handWritten, missed in BARS:
            with self.subTest(typed=typed, handWritten=handWritten):
                cells = {"interpreter": {"render": {"typed": typed, "hand-written": handWritten}}}
                found = measure.barFindings(baselineOf(cells), cells)
                self.assertEqual([(engine, phase) for engine, phase, _ in found],
                                 [("interpreter", "render")] if missed else [])

    def testOnlyPhasesPinningBothPaths(self):
        cells = {"interpreter": {"load": {"typed": 2000}, "render": {"typed": 1, "hand-written": 1}},
                 "reference": {"update": {"hand-written": 1}}}
        self.assertEqual(measure.barFindings(baselineOf(cells), cells), [("interpreter", "render", 1.0)])


class SkipTest(unittest.TestCase):
    def testANativeReleaseTreeWithValgrind(self):
        for buildType, valgrind, cross, skipped in SKIPS:
            with self.subTest(buildType=buildType, valgrind=valgrind, cross=cross):
                reason = measure.skipReason(buildType, valgrind, cross)
                self.assertEqual(reason is not None, skipped, reason)

    def testOnlyThePinsAreTheBaselinesCompilerFlagsAndProcessor(self):
        for compiler, releaseFlags, architecture, skipped in PINS:
            with self.subTest(compiler=compiler, releaseFlags=releaseFlags, architecture=architecture):
                reason = measure.pinsSkipReason(baselineOf({}), compiler, releaseFlags, architecture)
                self.assertEqual(reason is not None, skipped, reason)

    def testABaselineWithoutAProcessorIsRefused(self):
        # A --baseline file from before the key: a refusal that names the key, not a KeyError.
        old = baselineOf({})
        del old["architecture"]
        with self.assertRaisesRegex(measure.Refused, "names no architecture"):
            measure.pinsSkipReason(old, "Clang 22", "-O3 -DNDEBUG", "aarch64")

    def testACheckRefusesSuchABaselineBeforeMeasuring(self):
        old = baselineOf({})
        del old["architecture"]
        with tempfile.TemporaryDirectory() as scratch:
            path = pathlib.Path(scratch) / "baseline.json"
            path.write_text(measure.json.dumps(old))
            stderr = io.StringIO()
            with contextlib.redirect_stderr(stderr):
                status = measure.main(["check", "--tree", scratch, "--baseline", str(path)])
        self.assertEqual(status, 1)
        self.assertIn("names no architecture", stderr.getvalue())

    def testTheCommittedBaselineNamesItsProcessor(self):
        baseline = measure.json.loads(measure.DEFAULT_BASELINE.read_text())
        self.assertEqual(baseline["architecture"], "aarch64")


PATHS = ["typed", "dynamic", "hand-written"]


class OneCallTest(unittest.TestCase):
    """Load's first call: one call after none, the one-time set-up included."""

    def testOneCallAfterNone(self):
        self.assertEqual(measure.countedRuns(*measure.ONE_CALL_ROW), (1, 0))
        self.assertEqual(measure.perCallInstructions(10 + 2500, 10, *measure.ONE_CALL_ROW), 2500.0)

    def testTheLineNamesTheRatio(self):
        line = measure.oneCallLine("interpreter", {"typed": 2000, "hand-written": 2500})
        self.assertIn("load's first call on interpreter", line)
        self.assertIn("typed / hand-written 0.800", line)

    def testTheReportCarriesIt(self):
        result = {"machine": "m", "tree": "t", "valgrind": "v", "core": 0, "runs": 1,
                  "tables": {"paths": PATHS, "phases": [("load", 1000, 100)], "engines": ["interpreter"]},
                  "instructions": {"interpreter": {"load": {path: 1 for path in PATHS}}},
                  "one_call": {"interpreter": {"typed": 3, "dynamic": 5, "hand-written": 4}},
                  "times": {"interpreter": {"load": {path: {"per_call": 1e-6, "aa_spread": 0.0} for path in PATHS}}}}
        self.assertIn("typed / hand-written 0.750", measure.reportMarkdown(result))


class TreeTest(unittest.TestCase):
    def tree(self, compilerFile, cache, cross="FALSE"):
        directory = pathlib.Path(self.enterContext(tempfile.TemporaryDirectory()))
        (directory / "CMakeFiles" / "4.1.2").mkdir(parents=True)
        (directory / "CMakeFiles" / "4.1.2" / "CMakeCXXCompiler.cmake").write_text(compilerFile)
        (directory / "CMakeFiles" / "4.1.2" / "CMakeSystem.cmake").write_text(
            f'set(CMAKE_SYSTEM_NAME "Linux")\nset(CMAKE_SYSTEM_PROCESSOR "x86_64")\n'
            f'set(CMAKE_CROSSCOMPILING "{cross}")\n')
        (directory / "CMakeCache.txt").write_text(cache)
        return directory

    def testCompilerAndBuildType(self):
        tree = self.tree('set(CMAKE_CXX_COMPILER "/usr/bin/clang++")\nset(CMAKE_CXX_COMPILER_ID "Clang")\n'
                         'set(CMAKE_CXX_COMPILER_VERSION "22.1.3")\n',
                         "CMAKE_AR:FILEPATH=/usr/bin/ar\nCMAKE_BUILD_TYPE:STRING=Release\n")
        self.assertEqual(measure.compilerOf(tree), "Clang 22")
        self.assertEqual(measure.buildTypeOf(tree), "Release")
        self.assertEqual(measure.architectureOf(tree), "x86_64")
        self.assertFalse(measure.crossCompiled(tree))

    def testCrossBuild(self):
        tree = self.tree('set(CMAKE_CXX_COMPILER_ID "Clang")\nset(CMAKE_CXX_COMPILER_VERSION "22.1.3")\n',
                         "CMAKE_BUILD_TYPE:STRING=Release\n", cross="TRUE")
        self.assertTrue(measure.crossCompiled(tree))

    def testNoBuildType(self):
        tree = self.tree('set(CMAKE_CXX_COMPILER_ID "GNU")\nset(CMAKE_CXX_COMPILER_VERSION "16.2.1")\n',
                         "CMAKE_BUILD_TYPE:STRING=\n")
        self.assertEqual(measure.compilerOf(tree), "GNU 16")
        self.assertEqual(measure.buildTypeOf(tree), "")

    def testNoCompilerIsRefused(self):
        tree = self.tree("", "")
        with self.assertRaises(measure.Refused):
            measure.compilerOf(tree)

    def testNoProcessorIsRefused(self):
        tree = self.tree("", "")
        (tree / "CMakeFiles" / "4.1.2" / "CMakeSystem.cmake").write_text('set(CMAKE_SYSTEM_NAME "Linux")\n')
        with self.assertRaises(measure.Refused):
            measure.architectureOf(tree)


class AsyncTest(unittest.TestCase):
    """The async call benchmark: its tables, the ratios D20 wants within 2, the report, which flags it, and the
    runs and the report command around them, against a fake counter, so that no valgrind is needed."""

    SCENARIOS = ["sync-export", "async-export-returns-at-once", "async-export-called-directly",
                 "async-host-import-resolves-at-once"]
    LISTING = "".join(f"scenario {name} 1000 100\n" for name in SCENARIOS) + "engine reference\nengine interpreter\n"

    def counts(self, sync, async_, direct, relay):
        return dict(zip(self.SCENARIOS, [sync, async_, direct, relay]))

    def result(self, counts):
        return {"machine": "m", "tree": "t", "valgrind": "v", "tables": measure.asyncTablesFrom(self.LISTING),
                "instructions": {"interpreter": counts}}

    def testTheListingNamesScenariosAndEngines(self):
        tables = measure.asyncTablesFrom(self.LISTING)
        self.assertEqual(tables["scenarios"][0], ("sync-export", 1000, 100))
        self.assertEqual([name for name, *_ in tables["scenarios"]], self.SCENARIOS)
        self.assertEqual(tables["engines"], ["reference", "interpreter"])

    def testTheRatiosAreTheAsyncExportOverTheSyncOneBothWays(self):
        # With the embedder's per-call bookkeeping (callAsync()) and without it (call()).
        self.assertEqual(measure.asyncRatios(self.counts(1000, 1500, 1200, 9)), [1.5, 1.2])

    def testTheReportFlagsTheD20RatioAboveTwo(self):
        within = measure.asyncReportMarkdown(self.result(self.counts(1000, 2000, 1000, 3000)))
        above = measure.asyncReportMarkdown(self.result(self.counts(1000, 2001, 1000, 1)))
        self.assertIn("| interpreter | 1,000 | 2,000 | 1,000 | 3,000 | 2.00 | 1.00 |", within)
        self.assertNotIn("above", within)
        self.assertIn("| 2.00 (above 2.0) | 1.00 |", above)

    def testTheDirectCallsRatioIsReportedNotFlagged(self):
        # It tells the bookkeeping from the lift; D20's limit is on the callAsync() ratio.
        report = measure.asyncReportMarkdown(self.result(self.counts(1000, 1000, 5000, 1000)))
        self.assertIn("| 1.00 | 5.00 |", report)
        self.assertNotIn("above", report)

    def measured(self, checksumOf, countOf=lambda name: 1234.0):
        def counted(commandAt, row, label, scratch):
            scenario = commandAt(1)[1]
            return countOf(scenario), checksumOf(scenario)
        tables = measure.asyncTablesFrom(self.LISTING)
        with unittest.mock.patch.object(measure, "countedInstructions", counted):
            return measure.measureAsync(pathlib.Path("tree"), tables, pathlib.Path("scratch"))

    def testEveryCellIsMeasuredAndTheChecksumsAgree(self):
        counts = self.measured(lambda scenario: "21", lambda scenario: float(len(scenario)))
        self.assertEqual(list(counts), ["reference", "interpreter"])
        self.assertEqual(counts["interpreter"], {name: float(len(name)) for name in self.SCENARIOS})

    def testScenariosThatDisagreeOnTheChecksumAreRefused(self):
        with self.assertRaisesRegex(measure.Refused, "disagree on reference's checksum"):
            self.measured(lambda scenario: "22" if scenario == "async-export-called-directly" else "21")

    def testARunWritesItsJsonWhereTheCommandLineNamesIt(self):
        with tempfile.TemporaryDirectory() as scratch:
            where = pathlib.Path(scratch) / "async.json"
            self.assertEqual(self.runAsync(scratch, ["--json", str(where)]), 0)
            written = measure.json.loads(where.read_text())
        self.assertEqual(written["tables"]["engines"], ["reference", "interpreter"])
        self.assertEqual(written["instructions"]["reference"]["sync-export"], 1234.0)

    def testARunWritesTheDefaultJsonWithoutOne(self):
        with tempfile.TemporaryDirectory() as scratch:
            self.assertEqual(self.runAsync(scratch, []), 0)
            self.assertTrue((pathlib.Path(scratch) / "out" / "component-async-benchmark.json").is_file())

    def runAsync(self, scratch, extra):
        """main()'s `run --benchmark async --tree <scratch>/tree`, its binary and callgrind faked, ROOT scratch."""
        root = pathlib.Path(scratch)
        defaultJson = root / "out" / "component-async-benchmark.json"
        completed = unittest.mock.Mock(stdout="valgrind-3.99\n")
        with (unittest.mock.patch.object(measure, "ROOT", root),
              unittest.mock.patch.object(measure, "DEFAULT_ASYNC_JSON", defaultJson),
              unittest.mock.patch.object(measure, "run", lambda command, prefix=(): self.LISTING),
              unittest.mock.patch.object(measure, "countedInstructions", lambda *args: (1234.0, "21")),
              unittest.mock.patch.object(measure.subprocess, "run", lambda *args, **kwargs: completed),
              contextlib.redirect_stdout(io.StringIO())):
            (root / "out").mkdir()
            return measure.main(["run", "--benchmark", "async", "--tree", str(root / "tree"), *extra])

    def testTheReportCommandReadsTheAsyncJson(self):
        # `report` takes either benchmark's json: this one has no paths, phases or wall times.
        with tempfile.TemporaryDirectory() as scratch:
            path = pathlib.Path(scratch) / "async.json"
            path.write_text(measure.json.dumps(self.result(self.counts(1000, 1500, 1200, 900))))
            stdout = io.StringIO()
            with contextlib.redirect_stdout(stdout):
                status = measure.main(["report", "--json", str(path)])
        self.assertEqual(status, 0)
        self.assertIn("| interpreter | 1,000 | 1,500 | 1,200 | 900 | 1.50 | 1.20 |", stdout.getvalue())

    def testTheAsyncReportIsNotWrittenIntoTheDoc(self):
        # The doc's block is the extension benchmark's table.
        with tempfile.TemporaryDirectory() as scratch:
            path = pathlib.Path(scratch) / "async.json"
            path.write_text(measure.json.dumps(self.result(self.counts(1000, 1500, 1200, 900))))
            doc = pathlib.Path(scratch) / "doc.md"
            doc.write_text(f"{measure.REPORT_BEGIN}\nkept\n{measure.REPORT_END}\n")
            stderr = io.StringIO()
            with contextlib.redirect_stderr(stderr):
                status = measure.main(["report", "--json", str(path), "--doc", str(doc)])
            kept = doc.read_text()
        self.assertEqual(status, 1)
        self.assertIn("kept", kept)
        self.assertIn("async", stderr.getvalue())


if __name__ == "__main__":
    unittest.main()
