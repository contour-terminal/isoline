#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Self-test of ctest-shards.py: the shards are disjoint, cover the suite and balance by measured cost."""

import contextlib
import importlib.util
import io
import json
import pathlib
import tempfile
import unittest

SCRIPTS = pathlib.Path(__file__).resolve().parent
SCRIPT = SCRIPTS / "ctest-shards.py"


def loadCtestShards():
    """Loads ctest-shards.py by path: its name is not an importable module name."""
    spec = importlib.util.spec_from_file_location("ctest_shards", SCRIPT)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


ctestShards = loadCtestShards()

# A ctest log as a CI job prints it: timestamps, a pass, a failure and an entry too quick to record.
LOG = """\
2026-12-02T03:20:28.3090184Z    1/3 Test    #1: quick ..........   Passed    0.00 sec
2026-12-02T03:21:00.4199548Z    2/3 Test    #3: slow.case.1 ....   Passed   32.11 sec
2026-12-02T03:21:03.9484741Z    3/3 Test    #5: broken .........***Failed    3.53 sec
"""


class CtestShardsTest(unittest.TestCase):
    def test_theShardsAreDisjointAndCoverTheSuite(self):
        names = [f"test{index}" for index in range(50)]
        times = {f"test{index}": float(index % 7) for index in range(0, 50, 3)}
        for shards in (1, 2, 3, 4, 7):
            with self.subTest(shards=shards):
                parts = ctestShards.partition(names, times, shards)
                self.assertEqual(len(parts), shards)
                assigned = [name for _, members in parts for name in members]
                self.assertEqual(sorted(assigned), sorted(names))

    def test_slowEntriesAreSpreadNotStrided(self):
        # Every other entry is slow: ctest -I 1,,2 would put all of them on the first shard.
        names = [f"test{index}" for index in range(8)]
        times = {name: 100.0 for name in names[::2]}
        loads = [seconds for seconds, _ in ctestShards.partition(names, times, 2)]
        self.assertEqual(loads[0], loads[1])

    def test_theLongestEntryBoundsTheImbalance(self):
        names = [f"test{index}" for index in range(40)]
        times = {name: float((index * 37) % 101) for index, name in enumerate(names)}
        loads = [seconds for seconds, _ in ctestShards.partition(names, times, 4)]
        self.assertLessEqual(max(loads) - min(loads), max(times.values()))

    def test_anUnknownEntryCostsTheDefault(self):
        loads = [seconds for seconds, _ in ctestShards.partition(["known", "new"], {"known": 5.0}, 2)]
        self.assertEqual(sorted(loads), [ctestShards.DEFAULT_SECONDS, 5.0])

    def test_eachShardKeepsCtestsOrder(self):
        names = ["c", "a", "d", "b"]
        for _, members in ctestShards.partition(names, {"a": 3.0, "b": 2.0, "c": 2.0, "d": 1.0}, 2):
            self.assertEqual(members, [name for name in names if name in members])

    def test_entriesSharingAFixtureShareAShard(self):
        # ctest runs a selected entry's fixture setups wherever it runs: a split group would run them twice.
        showOnly = {"tests": [
            {"name": "part.0", "properties": [{"name": "FIXTURES_SETUP", "value": ["cache"]}]},
            {"name": "other", "properties": [{"name": "LABELS", "value": ["lint"]}]},
            {"name": "part.1", "properties": [{"name": "FIXTURES_SETUP", "value": ["cache"]}]},
            {"name": "merge", "properties": [{"name": "FIXTURES_REQUIRED", "value": ["cache", "more"]}]},
            {"name": "more.setup", "properties": [{"name": "FIXTURES_SETUP", "value": ["more"]}]},
            {"name": "lone", "properties": [{"name": "FIXTURES_SETUP", "value": ["alone"]}]}]}
        groups = ctestShards.fixtureGroups(showOnly)
        self.assertEqual(groups, [["part.0", "part.1", "merge", "more.setup"], ["lone"]])
        names = ctestShards.testNames(showOnly)
        times = {"part.0": 50.0, "part.1": 50.0, "merge": 1.0, "other": 60.0, "lone": 40.0}
        parts = ctestShards.partition(names, times, 3, groups)
        self.assertEqual(parts, [(101.05, ["part.0", "part.1", "merge", "more.setup"]), (60.0, ["other"]),
                                 (40.0, ["lone"])])

    def test_theLogBecomesTheTable(self):
        table = ctestShards.formatTimes(ctestShards.measuredTimes([LOG]), "asan")
        self.assertIn("under the asan build", table)
        self.assertEqual(ctestShards.parseTimes(table), {"slow.case.1": 32.11, "broken": 3.53})
        self.assertIn("32.11 slow.case.1\n3.53 broken\n", table)

    def test_aMalformedTableRowIsRefused(self):
        with self.assertRaises(ValueError):
            ctestShards.parseTimes("1.0 a b\n")

    def test_theCommandPrintsOneShard(self):
        with tempfile.TemporaryDirectory() as directory:
            tests = pathlib.Path(directory, "tests.json")
            tests.write_text(json.dumps({"tests": [{"name": name} for name in ("a", "b", "c")]}))
            times = pathlib.Path(directory, "times.txt")
            times.write_text("# comment\n9.0 a\n")
            outputs = []
            for shard in (1, 2):
                output = io.StringIO()
                with contextlib.redirect_stdout(output), contextlib.redirect_stderr(io.StringIO()):
                    self.assertEqual(ctestShards.main(["shard", "--tests", str(tests), "--times", str(times),
                                                       "--shard", str(shard), "--shards", "2"]), 0)
                outputs.append(output.getvalue())
            self.assertEqual(outputs, ["a\n", "b\nc\n"])

    def test_anEmptyShardIsRefused(self):
        with tempfile.TemporaryDirectory() as directory:
            tests = pathlib.Path(directory, "tests.json")
            tests.write_text(json.dumps({"tests": [{"name": "only"}]}))
            times = pathlib.Path(directory, "times.txt")
            times.write_text("")
            with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                with self.assertRaises(SystemExit):
                    ctestShards.main(["shard", "--tests", str(tests), "--times", str(times),
                                      "--shard", "2", "--shards", "2"])

    def test_theQuickLaneLeavesOutTheHeavyExecutablesAndTheSlowEntries(self):
        names = ["isoline_test.Fast.case", "isoline_test.Slow.case", "isoline_hostile.budget",
                 "isoline_differential_test.spec-seeds.0", "isoline_fuzz_test", "isoline_benchmark_test",
                 "isoline_test_memory", "isoline_test_memory.Bulk.granulesMatchReference.0",
                 "isoline_text_memory_test", "isoline_test.MemoryTranslation.case",
                 "isoline_fuzz_tools_test", "spec.interpreter.i32", "isoline_crosshost_matrix.x64-avx2",
                 "isoline_crosshost_x64_test.systemv"]
        times = {"isoline_test.Slow.case": ctestShards.QUICK_MAX_SECONDS + 1.0,
                 "isoline_test.Fast.case": ctestShards.QUICK_MAX_SECONDS}
        kept, leftOut = ctestShards.quickSelection(names, times)
        # A case named after memory is not a memory-cap run: only the executable's name is matched.
        self.assertEqual(kept, ["isoline_test.Fast.case", "isoline_test.MemoryTranslation.case",
                                "isoline_fuzz_tools_test", "spec.interpreter.i32",
                                "isoline_crosshost_x64_test.systemv"])
        self.assertEqual(sorted(kept + leftOut), sorted(names))

    def test_theQuickLaneLeavesOutTheThreadsLanesT1PartsAndKeepsTheRest(self):
        names = ["isoline_threads_lanes_test.t1.0", "isoline_threads_lanes_test.t1.3",
                 "isoline_threads_lanes_test.raceFreeModeIsScheduleIndependent", "isoline_threads_lanes_test"]
        slow = ctestShards.QUICK_MAX_SECONDS * 2
        times = {name: slow for name in names[2:]} | {name: ctestShards.QUICK_MAX_SECONDS / 2 for name in names[:2]}
        kept, leftOut = ctestShards.quickSelection(names, times)
        self.assertEqual((kept, leftOut), (names[2:], names[:2]))

    def test_theQuickLaneLeavesOutTheScansWhateverTheTableSays(self):
        names = ["enum-tables-current.0", "enum-tables-current.7", "enum-tables-current.merge", "c-api-require-reach",
                 "check-enum-tables-selftest", "c-api-require-reach-selftest"]
        for times in ({}, {name: 1.0 for name in names}):
            with self.subTest(times=times):
                kept, leftOut = ctestShards.quickSelection(names, times)
                self.assertEqual((kept, leftOut), (names[4:], names[:4]))

    def test_theQuickLaneKeepsTheDefaultGoldensAndTheInstallTestsWhateverTheyCost(self):
        names = ["isoline_crosshost_test", "isoline_crosshost_test.apple", "isoline_crosshost_x64_test.systemv",
                 "isoline_crosshost_test.corpus.0", "isoline_crosshost_x64_test.corpus.3",
                 "install-core-cpp", "install-examples", "isoline_crosshost_test.linux",
                 "isoline_crosshost_matrix.x64-avx2"]
        times = {name: ctestShards.QUICK_MAX_SECONDS * 5 for name in names}
        kept, leftOut = ctestShards.quickSelection(names, times, [["install-core-cpp", "install-examples"]])
        self.assertEqual((kept, leftOut), (names[:7], names[7:]))

    def test_theQuickLaneSamplesTheStatesOfDebugCode(self):
        names = ["spec.debug-compare.switch.wasm3.core.fac", "spec.debug-step-stress.switch.wasm3.core.fac",
                 "spec.debug-sample.switch.wasm3.core.fac", "spec.debug.compares"]
        kept, leftOut = ctestShards.quickSelection(names, {})
        self.assertEqual((kept, leftOut), (names[2:], names[:2]))

    def test_theQuickLaneKeepsOrLeavesOutAFixtureGroupWhole(self):
        names = ["part.0", "part.1", "merge", "other"]
        groups = [["part.0", "part.1", "merge"]]
        times = {"part.1": ctestShards.QUICK_MAX_SECONDS * 2}
        kept, leftOut = ctestShards.quickSelection(names, times, groups)
        self.assertEqual((kept, leftOut), (["other"], ["part.0", "part.1", "merge"]))

    def test_theQuickLaneCommandShardsTheKeptEntriesOnly(self):
        with tempfile.TemporaryDirectory() as directory:
            tests = pathlib.Path(directory, "tests.json")
            tests.write_text(json.dumps({"tests": [{"name": name} for name in ("a", "isoline_hostile.b", "c")]}))
            times = pathlib.Path(directory, "times.txt")
            times.write_text("9.0 a\n500.0 c\n")
            output = io.StringIO()
            errors = io.StringIO()
            with contextlib.redirect_stdout(output), contextlib.redirect_stderr(errors):
                self.assertEqual(ctestShards.main(["shard", "--tests", str(tests), "--times", str(times),
                                                   "--shard", "1", "--shards", "1", "--lane", "quick"]), 0)
            self.assertEqual(output.getvalue(), "a\n")
            # What the lane loses to a measurement is named; what a rule names is not.
            self.assertEqual([line for line in errors.getvalue().splitlines() if "its cost" in line],
                             ["quick lane: left out for its cost, or its fixture group's: c (500 s)"])

    def test_theCheckedInTablesParse(self):
        for build in ctestShards.BUILDS:
            with self.subTest(build=build):
                text = (SCRIPTS / f"{build}-test-times.txt").read_text(encoding="utf-8")
                self.assertTrue(text.startswith(ctestShards.TIMES_HEADER.format(build=build)))
                table = ctestShards.parseTimes(text)
                self.assertTrue(table)
                self.assertTrue(all(seconds >= ctestShards.RECORDED_SECONDS for seconds in table.values()))


if __name__ == "__main__":
    unittest.main()
