#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Self-test of measure.py's pinned counts (`check`): which cells moved, when a tree is skipped, and what a tree
names as its compiler and build type; and of its async and context-slots benchmarks, their programs faked."""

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
            "bar": {"path": "typed", "over": "hand-written", "limit": 0.99}, "instructions": cells,
            "contextSlots": {"instructions": {}}}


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


class ContextSlotsTest(unittest.TestCase):
    """The context-slots benchmark (issue #576): its commands, its bars and its report, against made-up numbers,
    and a run and a check around a fake counter and clock, so that no valgrind and no built tree is needed."""

    COMPONENT = str(HERE / "context-slots" / "component.wasm")
    CORE = str(HERE / "context-slots" / "core.wasm")
    PROGRAMS = {"isoline": "isoline", "wasmtime": "wasmtime"}
    EVERY_RUNNER = ["isoline-component", "isoline-core", "wasmtime-component"]

    def runner(self, name):
        return next(runner for runner in measure.CONTEXT_SLOT_RUNNERS if runner.name == name)

    def test_context_slot_commands(self):
        expected = {
            "isoline-component": ["isoline", "run", "--no-cache", "--bounds", "explicit", self.COMPONENT, "sin",
                                  "1000"],
            "isoline-core": ["isoline", "run", "--no-cache", "--bounds", "explicit", self.CORE, "--invoke", "loop_sin",
                             "1000"],
            "wasmtime-component": ["wasmtime", "run", "-W", "component-model-async=y,timeout=86400s", "-S", "p3=y",
                                   "-O", "memory-reservation=0", "-O", "memory-guard-size=0", self.COMPONENT, "sin",
                                   "1000"],
        }
        self.assertEqual([runner.name for runner in measure.CONTEXT_SLOT_RUNNERS], self.EVERY_RUNNER)
        for name, command in expected.items():
            with self.subTest(runner=name):
                self.assertEqual(measure.contextSlotCommandOf(self.PROGRAMS, self.runner(name), "sin", 1000), command)

    def testACountedWasmtimeCompilesOnItsOwnThread(self):
        # Its pool's idle threads spin, which no loop of the guest does (scripts/benchmark.py's callgrind-jit).
        wasmtime = self.runner("wasmtime-component")
        command = measure.contextSlotCommandOf(self.PROGRAMS, wasmtime, "get", 7, counted=True)
        self.assertEqual(command[-5:], ["-C", "parallel-compilation=n", self.COMPONENT, "get", "7"])

    def testTheCoreModuleHasNoContextSlots(self):
        self.assertEqual([name for name, *_ in measure.CONTEXT_SLOT_PHASES], ["get", "getset", "sqrt", "sin", "malloc"])
        for phase, *_ in measure.CONTEXT_SLOT_PHASES:
            names = [runner.name for runner in measure.contextSlotRunnersOf(phase, measure.CONTEXT_SLOT_RUNNERS)]
            core = [] if phase in ("get", "getset") else ["isoline-core"]
            self.assertEqual(names, ["isoline-component", *core, "wasmtime-component"])

    def verdict(self, phase, times, instructions=None, spreads=(0.0, 0.0)):
        """The verdict on one phase's bar, over {runner: number} of its times and instructions, the times' A/A spreads
        in spreads."""
        rows = {runner: {"per_call": time, "aa_spread": spread}
                for (runner, time), spread in zip(times.items(), spreads)}
        judged = measure.contextSlotVerdicts({phase: rows}, {phase: instructions} if instructions else None)
        return next(verdict for bar, verdict, _ in judged if bar.phase == phase)

    def test_context_slot_bars(self):
        # (phase, Isoline's time, the other's, Isoline's instructions, the other's, verdict)
        rows = [
            ("get", 0.99, 1.0, 5, 5, "held"),
            ("get", 1.00, 1.0, 5, 5, "held"),
            ("get", 1.01, 1.0, 5, 5, "missed"),
            ("get", 0.99, 1.0, 6, 5, "missed"),
            ("getset", 0.99, 1.0, 5, 5, "held"),
            ("getset", 0.99, 1.0, 6, 5, "missed"),
            ("sin", 1.10, 1.0, 50, 5, "held"),
            ("sin", 1.11, 1.0, 5, 5, "missed"),
            ("malloc", 1.10, 1.0, 50, 5, "held"),
            ("malloc", 1.11, 1.0, 5, 5, "missed"),
            # No loop takes no time, or less: such a time is noise, on either side, and judges nothing.
            ("get", -0.5, 1.0, 5, 5, "open"),
            ("get", 0.0, 1.0, 5, 5, "open"),
            ("get", 0.5, 0.0, 5, 5, "open"),
            ("get", -0.5, -1.0, 5, 5, "open"),
            ("get", -0.5, 1.0, 6, 5, "missed"),
            ("sin", 1.0, 0.0, 5, 5, "open"),
        ]
        for phase, time, otherTime, count, otherCount, expected in rows:
            other = "wasmtime-component" if phase in ("get", "getset") else "isoline-core"
            with self.subTest(phase=phase, time=time, count=count):
                self.assertEqual(self.verdict(phase, {"isoline-component": time, other: otherTime},
                                              {"isoline-component": count, other: otherCount}), expected)

    def testATieMayDifferByTheMeasuredSpread(self):
        # (phase, Isoline's time over the other's, the two A/A spreads, verdict)
        rows = [
            ("get", 1.004, (0.0, 0.0), "missed"),
            ("get", 1.004, (0.005, 0.0), "held"),
            ("get", 1.004, (0.0, 0.005), "held"),
            ("get", 1.006, (0.005, 0.005), "missed"),
            ("getset", 1.004, (0.005, 0.0), "held"),
            # A spread this large excuses nothing: the machine was not quiet.
            ("get", 1.004, (0.02, 0.0), "open"),
            ("get", 1.500, (0.0, 0.02), "open"),
            # The bars against the core module have a margin of their own.
            ("sin", 1.104, (0.005, 0.005), "missed"),
            ("sin", 1.0, (0.03, 0.03), "held"),
        ]
        for phase, time, spreads, expected in rows:
            other = "wasmtime-component" if phase in ("get", "getset") else "isoline-core"
            with self.subTest(phase=phase, time=time, spreads=spreads):
                self.assertEqual(self.verdict(phase, {"isoline-component": time, other: 1.0},
                                              {"isoline-component": 5, other: 5}, spreads), expected)

    def testABarIsOpenUntilAllItNeedsIsMeasured(self):
        times = {"isoline-component": 0.5, "wasmtime-component": 1.0}
        self.assertEqual(self.verdict("get", times), "open")  # no valgrind
        self.assertEqual(self.verdict("get", {"isoline-component": 0.5}), "open")  # no Wasmtime
        self.assertEqual(self.verdict("get", {**times, "isoline-component": 2.0}), "missed")  # whatever it counts
        self.assertEqual(self.verdict("sin", {"isoline-component": 1.0, "isoline-core": 1.0}), "held")

    def testAStartUpsVaryingCountIsNoExtraInstruction(self):
        times = {"isoline-component": 0.5, "wasmtime-component": 1.0}
        self.assertEqual(self.verdict("get", times, {"isoline-component": 5.04, "wasmtime-component": 4.98}), "held")

    def testChecksumsAreReadAsNumbers(self):
        # The guest's own line, and what `isoline run --invoke` prints of the same loop's result.
        self.assertEqual(measure.contextSlotChecksum("checksum 1839.3433863759381\n"),
                         measure.contextSlotChecksum("1839.343386375938\n"))
        self.assertEqual(measure.contextSlotChecksum("checksum 7999998000000\n"),
                         measure.contextSlotChecksum("7.999998e+12\n"))
        for output in ("", "usage\n"):
            with self.subTest(output=output), self.assertRaises(measure.Refused):
                measure.contextSlotChecksum(output)

    def testAnAbsentProgramSkipsItsRowsWithAMessage(self):
        stdout = io.StringIO()
        with contextlib.redirect_stdout(stdout):
            runners = measure.contextSlotRunnersPresent({"isoline": "isoline", "wasmtime": None})
        self.assertEqual([runner.name for runner in runners], ["isoline-component", "isoline-core"])
        self.assertIn("wasmtime-component skipped", stdout.getvalue())

    def main(self, *arguments, valgrind="/usr/bin/valgrind", wasmtime="wasmtime", checksum=None, count=None):
        """main() on a tree with an isoline in it, its programs, callgrind and clock faked: (status, stdout, json)."""
        checksum = checksum or (lambda command: "checksum 21\n")
        count = count or (lambda label: 1234.0)
        with tempfile.TemporaryDirectory() as scratch:
            root = pathlib.Path(scratch)
            isoline = root / "tree" / measure.ISOLINE_CLI
            isoline.parent.mkdir(parents=True)
            isoline.touch()
            (root / "tree" / "CMakeCache.txt").write_text("CMAKE_BUILD_TYPE:STRING=Release\n")
            written = root / "context-slots.json"
            completed = unittest.mock.Mock(stdout="valgrind-3.99\n")
            row = {"iterations": 1000, "per_call": 2e-9, "aa_spread": 0.01}
            stdout = io.StringIO()
            with (unittest.mock.patch.object(measure, "ROOT", root),
                  unittest.mock.patch.object(measure, "DEFAULT_CONTEXT_SLOTS_JSON", written),
                  unittest.mock.patch.object(measure, "wasmtimePath", lambda: wasmtime),
                  unittest.mock.patch.object(measure.shutil, "which", lambda name: valgrind),
                  unittest.mock.patch.object(measure, "run", lambda command, prefix=(): checksum(command)),
                  unittest.mock.patch.object(measure, "countedInstructions",
                                             lambda commandAt, row, label, scratch, options, readChecksum:
                                             (count(label), readChecksum(checksum(commandAt(1))))),
                  unittest.mock.patch.object(measure, "timeRows",
                                             lambda commandsAt, *_, **__: {name: row for name in commandsAt}),
                  unittest.mock.patch.object(measure, "idlestCore", lambda: 3),
                  unittest.mock.patch.object(measure.subprocess, "run", lambda *args, **kwargs: completed),
                  contextlib.redirect_stdout(stdout), contextlib.redirect_stderr(stdout)):
                status = measure.main([*arguments, "--tree", str(root / "tree")])
            result = measure.json.loads(written.read_text()) if written.is_file() else None
        return status, stdout.getvalue(), result

    def testARunMeasuresEveryRow(self):
        status, _, result = self.main("run", "--benchmark", "context-slots")
        self.assertEqual(status, 0)
        for measured in (result["times"], result["instructions"]):
            self.assertEqual(list(measured), ["get", "getset", "sqrt", "sin", "malloc"])
            self.assertEqual(list(measured["get"]), ["isoline-component", "wasmtime-component"])
            self.assertEqual(list(measured["sin"]), self.EVERY_RUNNER)

    def testARunWithoutValgrindReportsTimesAlone(self):
        # No taskset either: the run is not pinned, and says so.
        status, output, result = self.main("run", "--benchmark", "context-slots", valgrind=None)
        self.assertEqual(status, 0)
        self.assertIsNone(result["instructions"])
        self.assertIsNone(result["core"])
        self.assertIn("instructions not counted: no valgrind", output)
        self.assertIn("not pinned", output)

    def testARunWhereTheSystemHasNoLoadAverageSaysSo(self):
        # Python has no os.getloadavg() on Windows.
        with unittest.mock.patch.object(measure.os, "getloadavg", None, create=True):
            status, output, result = self.main("run", "--benchmark", "context-slots")
        self.assertEqual(status, 0)
        self.assertEqual(result["load"], [None, None])
        self.assertIn("load average not known.", output)

    def testARunMissingABarStillSucceeds(self):
        # Reported, not enforced: Isoline's get counts more than Wasmtime's.
        status, output, _ = self.main("run", "--benchmark", "context-slots",
                                      count=lambda label: 9.0 if "isoline" in label else 5.0)
        self.assertEqual(status, 0)
        self.assertIn("get: missed", output)

    def testRunnersThatDisagreeOnTheChecksumAreRefused(self):
        # Counted, by the counted runs' own checksums; without valgrind, by a pass of their own.
        for valgrind in ("/usr/bin/valgrind", None):
            with self.subTest(valgrind=valgrind):
                status, output, _ = self.main(
                    "run", "--benchmark", "context-slots", valgrind=valgrind,
                    checksum=lambda command: "22\n" if "--invoke" in command else "checksum 21\n")
                self.assertEqual(status, 1)
                self.assertIn("disagree on sqrt's checksum", output)

    def testACountedRunRunsNoCellAgainForItsChecksum(self):
        with unittest.mock.patch.object(measure, "agreeOnContextSlots") as separatePass:
            self.assertEqual(self.main("run", "--benchmark", "context-slots")[0], 0)
            separatePass.assert_not_called()
            self.assertEqual(self.main("run", "--benchmark", "context-slots", valgrind=None)[0], 0)
            separatePass.assert_called_once()

    def testATimedRunsCountFitsTheGuestsInt(self):
        # 0.2 ns an iteration would take 5e9 of them to reach 1 s: more than the guest's int holds.
        largest = {}

        def timed(command, core):
            n = int(command[-1])
            name = "core" if "--invoke" in command else "component"
            largest[name] = max(n, largest.get(name, 0))
            return 1 + 0.2e-9 * n, ""

        with (unittest.mock.patch.object(measure, "timed", timed), contextlib.redirect_stdout(io.StringIO())):
            times = measure.measureContextSlotTimes(self.PROGRAMS, measure.CONTEXT_SLOT_RUNNERS, None, 1, 1.0)
        self.assertEqual(largest, {"core": 2**31 - 1, "component": 2**31 - 1})
        self.assertAlmostEqual(times["get"]["wasmtime-component"]["per_call"], 0.2e-9, delta=1e-13)

    def check(self, count, pins=None, contextSlots=None, architecture="aarch64"):
        """(status, output) of a check of a tree for architecture, whose loops count as count(label) says, against
        pins, the baseline's contextSlots.instructions, or against a whole contextSlots."""
        slots = {"instructions": pins or {}} if contextSlots is None else contextSlots
        with (unittest.mock.patch.object(measure, "tablesOf", lambda tree: {}),
              unittest.mock.patch.object(measure, "measureCells", lambda *_: {}),
              unittest.mock.patch.object(measure, "pinsSkipReason", lambda *_: "another compiler"),
              unittest.mock.patch.object(measure, "compilerOf", lambda tree: ""),
              unittest.mock.patch.object(measure, "architectureOf", lambda tree: architecture),
              tempfile.TemporaryDirectory() as scratch):
            path = pathlib.Path(scratch) / "baseline.json"
            path.write_text(measure.json.dumps({**baselineOf({}), "contextSlots": slots}))
            return self.main("check", "--baseline", str(path), count=count)[:2]

    @staticmethod
    def pins(count):
        """Every pin at count."""
        return {phase: {name: count for name in measure.CONTEXT_SLOT_PINNED
                        if name == "isoline-component" or "core.wasm" in guests}
                for phase, _, _, guests in measure.CONTEXT_SLOT_PHASES}

    def testACheckWithoutPinsPrintsTheCountsToPin(self):
        # Wasmtime's are not pinned.
        status, output = self.check(lambda label: 9.04 if "isoline" in label else 9.0)
        self.assertEqual(status, 0)
        self.assertIn("instructions sin isoline-core: 9.0 per iteration", output)
        self.assertIn("no counts are pinned for aarch64; measured: " + measure.json.dumps(self.pins(9.0)), output)

    def testACheckEnforcesTheBarsAgainstTheCoreModule(self):
        # (loop, the component's instructions, the core module's 100, the check's status)
        for loop, component, expected in [("sin", 110.0, 0), ("sin", 110.1, 1), ("malloc", 110.0, 0),
                                          ("malloc", 110.1, 1), ("sqrt", 200.0, 0)]:
            with self.subTest(loop=loop, component=component):
                counted = f"context-slots.{loop}.isoline-component"
                status, output = self.check(lambda label: component if label == counted else 100.0)
                self.assertEqual(status, expected)
                if loop == "sqrt":
                    self.assertNotIn("enforced: sqrt", output)
                else:
                    verdict = "missed" if expected else "held"
                    self.assertIn(f"enforced: {loop}: {verdict}: isoline-component / isoline-core "
                                  f"{component / 100:.3f} in instructions (the bar: at most 1.10)", output)
                # An enforced bar is judged by instructions alone, so no line calls it open for want of a time.
                self.assertNotIn(f"{loop}: open", output)

    def testACheckEnforcesTheTiesWithWasmtime(self):
        # (loop, the component's instructions, Wasmtime's 8, the check's status): whole instructions, no margin.
        for loop, component, expected in [("get", 8.0, 0), ("get", 8.4, 0), ("get", 7.0, 0), ("get", 9.0, 1),
                                          ("getset", 8.0, 0), ("getset", 9.0, 1), ("sqrt", 9.0, 0)]:
            with self.subTest(loop=loop, component=component):
                counted = f"context-slots.{loop}.isoline-component"
                status, output = self.check(lambda label: component if label == counted else 8.0)
                self.assertEqual(status, expected)
                if loop != "sqrt":
                    self.assertIn(f"enforced: {loop}: {'missed' if expected else 'held'}: isoline-component / "
                                  f"wasmtime-component {component / 8:.3f} in instructions (the bar: at most 1.00, in "
                                  "whole instructions)", output)

    def testABarIsEnforcedOnItsProcessorsAlone(self):
        # (loop, processor, the component's instructions, the other runners' 7, the line, the check's status): on x86-64
        # getset takes more than Wasmtime's, by which a check there does not fail.
        rows = [
            ("get", "aarch64", 9.0, "enforced: get: missed", 1),
            ("get", "x86_64", 9.0, "enforced: get: missed", 1),
            ("get", "x86_64", 7.0, "enforced: get: held", 0),
            ("getset", "aarch64", 9.0, "enforced: getset: missed", 1),
            ("getset", "x86_64", 9.0, "reported: getset: missed: isoline-component / wasmtime-component 1.286", 0),
            ("getset", "x86_64", 7.0, "reported: getset: held", 0),
            ("sin", "x86_64", 9.0, "enforced: sin: missed", 1),
            ("malloc", "x86_64", 9.0, "enforced: malloc: missed", 1),
        ]
        for loop, architecture, component, line, expected in rows:
            with self.subTest(loop=loop, architecture=architecture, component=component):
                counted = f"context-slots.{loop}.isoline-component"
                status, output = self.check(lambda label: component if label == counted else 7.0,
                                            architecture=architecture)
                self.assertEqual(status, expected)
                self.assertIn(line, output)

    def testEveryBarNamesProcessorsWithACodeGenerator(self):
        for bar in measure.CONTEXT_SLOT_BARS:
            with self.subTest(bar=bar.phase):
                self.assertTrue(bar.enforcedOn)
                self.assertLessEqual(set(bar.enforcedOn), set(measure.CONTEXT_SLOT_PROCESSORS))

    def testACheckSaysWhatItCannotJudge(self):
        # Without Wasmtime a check counts no row of it: its two bars are said not to be judged, and fail nothing.
        with unittest.mock.patch.object(measure, "contextSlotRunnersPresent",
                                        lambda _: [self.runner(name) for name in measure.CONTEXT_SLOT_PINNED]):
            status, output = self.check(lambda label: 9.0)
        self.assertEqual(status, 0)
        for loop in ("get", "getset"):
            self.assertIn(f"enforced: {loop}: not judged: no count of wasmtime-component", output)
        self.assertIn("enforced: sin: held", output)

    def testACheckHoldsTheProcessorsPins(self):
        # A count may differ by 0.2 %, or by half an instruction where that is less.
        pins = {**self.pins(1000.0), "get": {"isoline-component": 8.0}}
        for loop, count, expected in [("get", 8.4, 0), ("get", 8.6, 1), ("get", 7.4, 1), ("sin", 1001.9, 0),
                                      ("sin", 1002.1, 1), ("sin", 997.9, 1)]:
            with self.subTest(loop=loop, count=count):
                moved = f"context-slots.{loop}.isoline-component"
                status, output = self.check(
                    lambda label: count if label == moved else 8.0 if ".get." in label else 1000.0, {"aarch64": pins})
                self.assertEqual(status, expected)
                self.assertEqual(f"context-slots {loop} isoline-component: {count:.1f}" in output, expected == 1)
                self.assertNotIn("no counts are pinned", output)

    def testACheckIgnoresAnotherProcessorsPins(self):
        status, output = self.check(lambda label: 9.0, {"x86_64": {"get": {"isoline-component": 1.0}}})
        self.assertEqual(status, 0)
        self.assertIn("no counts are pinned for aarch64", output)

    def testACheckRefusesPinsThatWouldHoldNothing(self):
        whole = self.pins(9.0)
        rows = [
            ("empty", {"aarch64": {}}, "get isoline-component"),
            ("a loop missing", {"aarch64": {name: whole[name] for name in whole if name != "sin"}}, "sin isoline-core"),
            ("a loop without runners", {"aarch64": {**whole, "get": {}}}, "get isoline-component"),
            ("a runner missing", {"aarch64": {**whole, "sin": {"isoline-component": 9.0}}}, "sin isoline-core"),
            ("a loop misspelt", {"aarch64": {**whole, "sine": whole["sin"]}}, "sine isoline-component"),
            ("a runner misspelt", {"aarch64": {**whole, "get": {"isoline": 9.0}}}, "get isoline"),
            ("a processor misspelt", {"arm64": whole}, "arm64"),
        ]
        for name, pins, named in rows:
            with self.subTest(name):
                status, output = self.check(lambda label: 9.0, pins)
                self.assertEqual(status, 1)
                self.assertIn(named, output.splitlines()[-1])
        status, output = self.check(lambda label: 9.0, contextSlots={"instruction": {"aarch64": whole}})
        self.assertEqual(status, 1)
        self.assertIn("contextSlots names no instructions", output)
        self.assertEqual(self.check(lambda label: 9.0, {"aarch64": whole})[0], 0)

    def result(self):
        """A run's json: every loop 2 ns and 5 instructions an iteration on every runner, sin 20 ns in the component."""
        def cells(phase, value):
            return {runner.name: value for runner in measure.contextSlotRunnersOf(phase, measure.CONTEXT_SLOT_RUNNERS)}
        phases = [phase for phase, *_ in measure.CONTEXT_SLOT_PHASES]
        times = {phase: cells(phase, {"iterations": 1000, "per_call": 2e-9, "aa_spread": 0.01}) for phase in phases}
        times["sin"]["isoline-component"] = {"iterations": 1000, "per_call": 20e-9, "aa_spread": 0.03}
        return {"machine": "m", "tree": "t", "valgrind": "v", "core": None, "runs": 5, "load": [4.0, 6.0],
                "tables": {"runners": self.EVERY_RUNNER}, "times": times,
                "instructions": {phase: cells(phase, 5.0) for phase in phases}}

    def testTheReportCommandReadsTheContextSlotsJson(self):
        with tempfile.TemporaryDirectory() as scratch:
            path = pathlib.Path(scratch) / "context-slots.json"
            path.write_text(measure.json.dumps(self.result()))
            stdout = io.StringIO()
            with contextlib.redirect_stdout(stdout), contextlib.redirect_stderr(stdout):
                status = measure.main(["report", "--json", str(path)])
                withDoc = measure.main(["report", "--json", str(path), "--doc", str(path)])
        report = stdout.getvalue()
        self.assertEqual((status, withDoc), (0, 1))
        self.assertIn("| get | 2.00 ns |  | 2.00 ns | 1.00 % |", report)
        self.assertIn("| sin | 20.00 ns | 2.00 ns | 2.00 ns | 3.00 % (not quiet) |", report)
        self.assertIn("| sin | 5.0 | 5.0 | 5.0 |", report)
        self.assertIn("sin: missed", report)
        self.assertIn("load average 4.0 before and 6.0 after", report)


class TimedTest(unittest.TestCase):
    """A run is pinned to a core where there is one to pin it to; macOS has no taskset."""

    def testPinnedOnlyToANamedCore(self):
        for core, prefix in [(3, ("taskset", "-c", "3")), (None, ())]:
            with self.subTest(core=core):
                prefixes = []
                with unittest.mock.patch.object(measure, "run", lambda command, prefix=(): prefixes.append(prefix)):
                    measure.timed(["true"], core)
                self.assertEqual(prefixes, [prefix])

    def testARowIsTheMedianDifferenceOverItsIterations(self):
        # A fake clock: 1 s of start, then 2 ns an iteration of `slow` and 1 ns of `fast`.
        perCall = {"slow": 2e-9, "fast": 1e-9}
        with unittest.mock.patch.object(measure, "timed",
                                        lambda command, core: (1 + perCall[command[0]] * int(command[1]), "")):
            rows = measure.timeRows({name: lambda n, name=name: [name, str(n)] for name in perCall}, 100, None, 3, 0.5)
        for name, seconds in perCall.items():
            self.assertAlmostEqual(rows[name]["per_call"], seconds, delta=seconds * 1e-3)
            self.assertAlmostEqual(rows[name]["aa_spread"], 0.0)

    def testAStalledProbeDoesNotEndTheCalibration(self):
        # 1 s of start and 1 ns an iteration; the machine stalls the first probe for 0.2 s, which reads as a loop slow
        # enough to be calibrated on.
        seen = []

        def stalled(command, core):
            seen.append(int(command[0]))
            return 1 + 1e-9 * seen[-1] + (0.2 if len(seen) == 4 else 0), ""

        with unittest.mock.patch.object(measure, "timed", stalled):
            iterations = measure.calibrate(lambda n: [str(n)], 0, None, 0.5)
        self.assertAlmostEqual(iterations / 5e8, 1.0, delta=1e-3)

    def testOnlyACappedCalibrationStopsAtItsMost(self):
        # 0.2 ns an iteration, and a loop that takes no time at all, whose probe would grow for ever.
        for perIteration, most, expected in [(0.2e-9, 1100, 1000), (0.2e-9, None, 5_000_000_000), (0.0, 1100, 1000)]:
            with (self.subTest(perIteration=perIteration, most=most),
                  unittest.mock.patch.object(measure, "timed",
                                             lambda command, core: (1 + perIteration * int(command[0]), ""))):
                capped = {} if most is None else {"most": most}
                iterations = measure.calibrate(lambda n: [str(n)], 100, None, 1.0, **capped)
                self.assertAlmostEqual(iterations / expected, 1.0, delta=1e-3)

    def testASpreadAroundNoTimeIsNotQuiet(self):
        # Two medians that cancel out, or are negative, are noise: the report must flag them.
        for first, second in [(1e-3, -1e-3), (-1e-3, -1e-3)]:
            with self.subTest(first=first, second=second):
                self.assertGreater(measure.aaSpread(first, second), measure.AA_SPREAD_LIMIT)


if __name__ == "__main__":
    unittest.main()
