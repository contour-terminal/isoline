#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Self-test of benchmark.py: its statistics, the bar, the A/A gate, the pins and the report, with fake
runners on a fake clock, so that nothing is timed and nothing is built."""

import argparse
import contextlib
import hashlib
import importlib.util
import io
import json
import pathlib
import sys
import tempfile
import unittest
from unittest import mock

SCRIPT = pathlib.Path(__file__).resolve().parent / "benchmark.py"
_spec = importlib.util.spec_from_file_location("benchmark", SCRIPT)
benchmark = importlib.util.module_from_spec(_spec)
sys.modules["benchmark"] = benchmark
_spec.loader.exec_module(benchmark)


class FakeClock:
    """A monotonic clock that moves only when a fake runner runs."""

    def __init__(self):
        self.now = 0.0

    def __call__(self):
        return self.now


class FakeExecutor:
    """Runs a command by advancing the clock: startup seconds, plus perIteration seconds per iteration of the
    runner the command names (its first word), and prints the checksum JSON isoline-benchmark prints."""

    def __init__(self, clock, perIteration, startup=0.05, noise=None):
        self.clock = clock
        self.perIteration = perIteration
        self.startup = startup
        self.noise = noise or (lambda runner, call: 0.0)
        self.calls = {}

    def run(self, command):
        runner, iterations = command[0], int(command[2])
        call = self.calls.get(runner, 0)
        self.calls[runner] = call + 1
        self.clock.now += self.startup + self.perIteration[runner] * iterations + self.noise(runner, call)
        return json.dumps({"checksum": 42 + 0 * iterations, "load_ns": 1, "invoke_ns": 2})


def fakeCommandOf(runner, guest, iterations, invocations):
    return [runner.name, guest.file, str(iterations)]


# How many guests benchmarks/guests.lock pins: the 19 shootout guests, 6 micro-kernels, 3 JavaScript guests, the
# 20 of P5b and P20's 10 GC kernels.
COMMITTED_GUESTS = 58


def guest(file, features="mvp,bulk-memory"):
    return benchmark.Guest(file, "0" * 64, features)


def kernelsOf(ratios, baseline="wamr-contour", runner="isoline-interpreter-tailcall", group="shootout"):
    """Kernels whose runner takes ratio times the baseline's time per iteration."""
    return {f"k{index}": {"group": group, "runners": {baseline: {"per_iteration": 1e-3},
                                                       runner: {"per_iteration": ratio * 1e-3}}}
            for index, ratio in enumerate(ratios)}


def compiledKernels(overInterpreter, overWasmtime):
    """Kernels of the compiled engine taking each ratio of overInterpreter times the fast interpreter's time per
    iteration and each of overWasmtime times Wasmtime's, guest by guest."""
    return {f"k{index}": {"group": "shootout", "runners": {
                "isoline-interpreter-tailcall": {"per_iteration": 1e-3},
                "isoline-compiled": {"per_iteration": interpreter * 1e-3},
                "wasmtime": {"per_iteration": interpreter * 1e-3 / wasmtime}}}
            for index, (interpreter, wasmtime) in enumerate(zip(overInterpreter, overWasmtime))}


def engineRunners():
    """The rows the compiled engine's bars are over, and the engine."""
    return [benchmark.runnerNamed(name) for name in ("isoline-compiled", "isoline-interpreter-tailcall", "wasmtime")]


def guardKernels(guardOverExplicit, guardOverWasmtime, layout="capped"):
    """Kernels of the compiled engine on guard pages of @p layout taking each ratio of guardOverExplicit times the
    explicitly checking engine's time per iteration, and each of guardOverWasmtime times Wasmtime's with the same
    layout, guest by guest."""
    guard = f"isoline-compiled-guard-{layout}"
    return {f"k{index}": {"group": "shootout", "runners": {
                "isoline-compiled": {"per_iteration": 1e-3},
                guard: {"per_iteration": overExplicit * 1e-3},
                f"wasmtime-guard-{layout}": {"per_iteration": overExplicit * 1e-3 / overWasmtime},
                "isoline-interpreter-tailcall": {"per_iteration": 2e-3}, "wasmtime": {"per_iteration": 2e-3}}}
            for index, (overExplicit, overWasmtime) in enumerate(zip(guardOverExplicit, guardOverWasmtime))}


def guardRunners(layout="capped"):
    """The guard row of @p layout, its explicit denominator and Wasmtime with the same layout, and the rows the
    explicit engine's own bars are over."""
    return [benchmark.runnerNamed(name) for name in (f"isoline-compiled-guard-{layout}", "isoline-compiled",
                                                     f"wasmtime-guard-{layout}", "isoline-interpreter-tailcall",
                                                     "wasmtime")]


def allGuardRunners():
    """Both layouts' guard rows and their Wasmtime denominators."""
    return [benchmark.runnerNamed(f"{row}-guard-{layout}") for layout in ("parity", "capped")
            for row in ("isoline-compiled", "wasmtime")]


def withGuardRows(kernels, overExplicit=0.95, overWasmtime=0.9):
    """@p kernels with both layouts' guard rows at overExplicit times the compiled engine's time per iteration,
    and their Wasmtime denominators at 1 / overWasmtime times that."""
    for entry in kernels.values():
        explicit = entry["runners"]["isoline-compiled"]["per_iteration"]
        for layout in ("parity", "capped"):
            entry["runners"][f"isoline-compiled-guard-{layout}"] = {"per_iteration": explicit * overExplicit}
            entry["runners"][f"wasmtime-guard-{layout}"] = {"per_iteration": explicit * overExplicit / overWasmtime}
    return kernels


class BenchmarkTest(unittest.TestCase):
    def test_paired_difference_median(self):
        # The fake clock gives each pair t(N) - t(0) exactly the kernel time; noise on one pair moves the mean
        # but not the median.
        clock = FakeClock()
        runner = benchmark.runnerNamed("wamr-contour")
        noise = lambda name, call: 0.5 if call == 4 else 0.0  # the third pair's t(N)
        executor = FakeExecutor(clock, {"wamr-contour": 0.01}, noise=noise)
        timer = benchmark.Timer(fakeCommandOf, executor, clock)
        pairs, checksum = timer.pairs([runner], guest("shootout-fib2.wasm"), {"wamr-contour": 100}, 5)["wamr-contour"]
        self.assertEqual(len(pairs), 5)
        self.assertEqual(checksum, 42)
        self.assertAlmostEqual(benchmark.pairedDifferenceMedian(pairs), 1.0)
        self.assertAlmostEqual(benchmark.pairedDifferenceMedian([(3.0, 1.0), (2.5, 1.0), (9.0, 1.0)]), 2.0)

    def test_runners_interleave_within_each_round(self):
        # Every round times each runner's pair in turn; the even rounds N first, the odd ones 0 first.
        clock = FakeClock()
        calls = []
        recorder = FakeExecutor(clock, {})
        recorder.run = lambda command: calls.append((command[0], int(command[2]))) or json.dumps({"checksum": 1})
        runners = [benchmark.runnerNamed("isoline-reference"), benchmark.runnerNamed("wamr-contour")]
        benchmark.Timer(fakeCommandOf, recorder, clock).pairs(runners, guest("micro-g.wasm"),
                                                              {"isoline-reference": 7, "wamr-contour": 9}, 2)
        self.assertEqual(calls, [("isoline-reference", 7), ("isoline-reference", 0), ("wamr-contour", 9),
                                 ("wamr-contour", 0), ("isoline-reference", 0), ("isoline-reference", 7),
                                 ("wamr-contour", 0), ("wamr-contour", 9)])

    def test_iterations_reach_one_second(self):
        # Each runner is calibrated on its own: 2 ms per iteration takes N = 500, 4 ms N = 250, and both report
        # their time per iteration, so that the two compare whatever their N.
        clock = FakeClock()
        executor = FakeExecutor(clock, {"isoline-interpreter-tailcall": 0.002, "wamr-contour": 0.004})
        timer = benchmark.Timer(fakeCommandOf, executor, clock)
        runners = [benchmark.runnerNamed("isoline-interpreter-tailcall"), benchmark.runnerNamed("wamr-contour")]
        entry = benchmark.measureGuest(timer, runners, guest("shootout-fib2.wasm"), runs=2, aa=False)
        self.assertEqual(entry["runners"]["isoline-interpreter-tailcall"]["iterations"], 500)
        self.assertEqual(entry["runners"]["wamr-contour"]["iterations"], 250)
        self.assertAlmostEqual(entry["runners"]["isoline-interpreter-tailcall"]["per_iteration"], 0.002)
        self.assertAlmostEqual(entry["runners"]["wamr-contour"]["per_iteration"], 0.004)
        self.assertEqual(benchmark.iterationsFor(0.002), 500)
        self.assertEqual(benchmark.iterationsFor(0.003), 334)
        self.assertEqual(benchmark.iterationsFor(5.0), 1)

    def test_pinned_iterations(self):
        # A run pinned to a file takes each (guest, runner)'s N from it, refuses a runner it has none for, and
        # writes back exactly what it ran.
        clock = FakeClock()
        executor = FakeExecutor(clock, {"isoline-reference": 0.002, "wamr-contour": 0.001})
        timer = benchmark.Timer(fakeCommandOf, executor, clock)
        runners = [benchmark.runnerNamed("isoline-reference"), benchmark.runnerNamed("wamr-contour")]
        pinned = {"isoline-reference": 40, "wamr-contour": 80}
        entry = benchmark.measureGuest(timer, runners, guest("shootout-fib2.wasm"), runs=1, iterations=pinned,
                                       aa=False)
        self.assertEqual({name: row["iterations"] for name, row in entry["runners"].items()}, pinned)
        self.assertEqual(benchmark.pinnedIterations({"shootout-fib2": entry}), {"shootout-fib2": pinned})
        with self.assertRaisesRegex(benchmark.Refused, "no pinned N for shootout-fib2 on wamr-contour"):
            benchmark.measureGuest(timer, runners, guest("shootout-fib2.wasm"), runs=1,
                                   iterations={"isoline-reference": 40}, aa=False)

    def test_aa_spread_gate(self):
        for runner in benchmark.RUNNERS:
            with self.subTest(runner=runner.name):
                verdicts = benchmark.aaVerdict({runner.name: [0.001, 0.015]})
                self.assertEqual(verdicts[runner.name][1], benchmark.AA_VERDICT_OK)
                verdicts = benchmark.aaVerdict({runner.name: [0.001, 0.025]})
                self.assertEqual(verdicts[runner.name], (0.025, "repeat on a quieter machine"))
        self.assertAlmostEqual(benchmark.aaSpread(1.0, 1.015), 0.015 / 1.0075)
        # The A/A run is a second series of pairs of the same runner: a runner whose second series is 2.5 %
        # slower is caught there, wamr-contour included. Call 0 is the checksum run, 1 to 4 the first series.
        clock = FakeClock()
        noise = lambda name, call: 0.025 if call in (5, 8) else 0.0  # the A/A series' t(N)s
        executor = FakeExecutor(clock, {"wamr-contour": 0.001}, startup=0.0, noise=noise)
        timer = benchmark.Timer(fakeCommandOf, executor, clock)
        entry = benchmark.measureGuest(timer, [benchmark.runnerNamed("wamr-contour")], guest("micro-g.wasm"), runs=2,
                                       iterations=1000, aa=True)
        self.assertGreater(entry["runners"]["wamr-contour"]["aa_spread"], benchmark.AA_SPREAD_LIMIT)

    def test_gate_uses_shootout_only(self):
        kernels = kernelsOf([0.9, 0.9])
        kernels.update({f"m{index}": entry for index, entry in enumerate(kernelsOf([5.0, 9.0], group="micro").values())})
        # The SIMD guest: no WAMR column, so no ratio, however slow the interpreter is.
        kernels["simd"] = {"group": "micro", "runners": {"isoline-interpreter-tailcall": {"median": 50.0}}}
        runners = [benchmark.runnerNamed("isoline-interpreter-tailcall"), benchmark.runnerNamed("wamr-contour")]
        verdict = benchmark.barVerdict(kernels, runners, minimum=2)
        self.assertAlmostEqual(verdict["rows"]["isoline-interpreter-tailcall"]["geomean"], 0.9)
        self.assertEqual(verdict["rows"]["isoline-interpreter-tailcall"]["guests"], 2)
        self.assertTrue(verdict["met"])
        self.assertEqual(set(benchmark.ratiosOver(kernels, "isoline-interpreter-tailcall", "wamr-contour")),
                         {"k0", "k1"})
        simd = benchmark.Guest("micro-simd.wasm", "0" * 64, "mvp,simd")
        self.assertFalse(benchmark.runnerNamed("wamr-contour").runs(simd))
        self.assertFalse(benchmark.runnerNamed("wamr-default").runs(simd))
        # measureGuest leaves the WAMR runners out of the SIMD guest.
        clock = FakeClock()
        executor = FakeExecutor(clock, {"isoline-interpreter-tailcall": 0.001, "wamr-contour": 0.001})
        timer = benchmark.Timer(fakeCommandOf, executor, clock)
        entry = benchmark.measureGuest(timer, runners, guest("micro-simd.wasm", "mvp,simd"), runs=1,
                                       iterations=1, aa=False)
        self.assertEqual(list(entry["runners"]), ["isoline-interpreter-tailcall"])

    def test_geomean_bar(self):
        # The cube root of 0.8 × 1.1 × 1.0 = 0.88.
        self.assertAlmostEqual(benchmark.geomean([0.8, 1.1, 1.0]), 0.9583, places=4)
        # A geomean below 1.00 is not the bar: every cell of a blocking row is (the owner's ruling).
        runners = [benchmark.runnerNamed("isoline-interpreter-tailcall"), benchmark.runnerNamed("wamr-contour")]
        verdict = benchmark.barVerdict(kernelsOf([0.8, 1.1, 0.9]), runners, minimum=3)
        row = verdict["rows"]["isoline-interpreter-tailcall"]
        self.assertAlmostEqual(row["geomean"], benchmark.geomean([0.8, 1.1, 0.9]))
        self.assertEqual(row["worst"], "k1")
        self.assertFalse(row["met"])
        self.assertFalse(verdict["met"])
        self.assertTrue(benchmark.barVerdict(kernelsOf([0.8, 0.95, 0.9]), runners, minimum=3)["met"])
        # A cell counts only where its ratio plus its A/A spread (the larger of the two runners') is below 1.00.
        kernels = kernelsOf([0.8, 0.95, 0.9])
        kernels["k1"]["runners"]["wamr-contour"]["aa_spread"] = 0.06
        verdict = benchmark.barVerdict(kernels, runners, minimum=3)
        self.assertAlmostEqual(verdict["rows"]["isoline-interpreter-tailcall"]["cells"]["k1"]["spread"], 0.06)
        self.assertFalse(verdict["met"])
        kernels["k1"]["runners"]["wamr-contour"]["aa_spread"] = 0.04
        self.assertTrue(benchmark.barVerdict(kernels, runners, minimum=3)["met"])

    def test_only_the_blocking_rows_decide_the_bar(self):
        # The rows a build ships are blocking; a dispatch no build makes its best is published, however slow.
        kernels = kernelsOf([0.8, 0.9, 0.9])
        for name, entry in kernelsOf([1.3, 1.3, 1.3], runner="isoline-interpreter-switch-gcc").items():
            kernels[name]["runners"].update({k: v for k, v in entry["runners"].items() if k != "wamr-contour"})
        ran = [benchmark.runnerNamed(name) for name in
               ("isoline-interpreter-tailcall", "isoline-interpreter-switch-gcc", "wamr-contour")]
        # A blocking row that did not run leaves the bar without a verdict.
        self.assertIsNone(benchmark.barVerdict(kernels, list(benchmark.RUNNERS), minimum=3)["met"])
        verdict = benchmark.barVerdict(kernels, ran, minimum=3)
        self.assertEqual(verdict["rows"]["isoline-interpreter-switch-gcc"]["role"], "published")
        self.assertFalse(verdict["rows"]["isoline-interpreter-switch-gcc"]["met"])
        self.assertTrue(verdict["met"])
        for entry in kernels.values():
            for row in entry["runners"].values():
                row.update({"iterations": 10, "cold_start": 0.01})
        def reportOf(gate):
            return benchmark.reportMarkdown({
                "kernels": kernels, "runners": [r.name for r in ran], "bar": gate, "runs": 1, "aa": {},
                "provenance": {"machine": {"machine": "x86_64"}, "flags": []}})
        # The round trip is part of the bar: without it there is no verdict, with a missed one the bar is missed.
        self.assertIn("): no verdict.", reportOf(verdict))
        self.assertIn("**Round trip**: not measured", reportOf(verdict))
        cell = {"against": "wamr-contour", "role": "blocking", "ratio": 0.99, "spread": 0.02, "met": False}
        self.assertIn("): missed.", reportOf({**verdict, "round_trip": {"isoline-interpreter-tailcall": cell}}))
        verdict["round_trip"] = {"isoline-interpreter-tailcall": {**cell, "ratio": 0.9, "met": True}}
        report = reportOf(verdict)
        self.assertIn("**Bar** (every blocking row below 1.00 on each shootout guest and in the round trip, its ratio "
                      "plus its A/A spread; every blocking engine bar): met.", report)
        self.assertIn("**Round trip** isoline-interpreter-tailcall over wamr-contour: 0.900 ±2.0 % pass.", report)
        self.assertIn("**Published row** isoline-interpreter-switch-gcc over wamr-contour: geomean 1.3000 over 3 "
                      "shootout guests, worst k0 at 1.3000 (+0.0 % A/A), published.", report)
        # An information-only group has a table where it was measured, and none where it was not; its guests
        # never enter the bar.
        self.assertNotIn("### JavaScript guests", report)
        kernels["js-richards"] = {**kernels["k0"], "group": "javascript"}
        withJavaScript = reportOf(verdict)
        self.assertIn("### JavaScript guests (QuickJS; information only)\n", withJavaScript)
        self.assertIn("| js-richards |", withJavaScript)
        self.assertEqual(benchmark.barVerdict(kernels, ran, minimum=3)["rows"], verdict["rows"])
        del kernels["js-richards"]
        # The shipped dispatch of each build is the blocking row: tail calls under Clang and GCC 16, the threaded
        # dispatch under GCC 14, Switch under MSVC (over the WAMR MSVC builds).
        self.assertEqual({r.name for r in benchmark.RUNNERS if "blocking" in r.roles},
                         {"isoline-interpreter-tailcall", "isoline-interpreter-tailcall-gcc",
                          "isoline-interpreter-threaded-gcc14", "isoline-interpreter-switch-msvc"})
        self.assertEqual(benchmark.runnerNamed("isoline-interpreter-switch-msvc").against, "wamr-contour-msvc")
        self.assertEqual(benchmark.runnerNamed("wamr-contour-msvc").build, "msvc")
        self.assertEqual({r.name for r in benchmark.RUNNERS if "published" in r.roles},
                         {f"isoline-interpreter-{d}{c}" for d, c in (("switch", ""), ("switch", "-gcc"),
                                                                     ("threaded", ""), ("threaded", "-gcc"))})

    def test_run_refuses_a_tree_built_from_another_commit(self):
        # Every tree carries the source it was built from (build's stamp); run takes binaries only from trees of
        # the checkout's own commit and state, and records both in the JSON.
        head = {"commit": "a" * 40, "dirty": False}
        with tempfile.TemporaryDirectory() as directory:
            trees = {"clang": pathlib.Path(directory) / "c", "gcc": pathlib.Path(directory) / "g"}
            for tree in trees.values():
                benchmark.writeStamp(tree, head)
            runners = [benchmark.runnerNamed("isoline-interpreter-tailcall"),
                       benchmark.runnerNamed("isoline-interpreter-threaded-gcc")]
            self.assertEqual(benchmark.checkStamps(trees, runners, head),
                             {"source": head, "trees": {"clang": head, "gcc": head}})
            benchmark.writeStamp(trees["gcc"], {"commit": "b" * 40, "dirty": False})
            with self.assertRaises(benchmark.Refused):
                benchmark.checkStamps(trees, runners, head)
            # A tree only a runner not selected comes from is not checked.
            self.assertEqual(set(benchmark.checkStamps(trees, runners[:1], head)["trees"]), {"clang"})
            benchmark.writeStamp(trees["clang"], {"commit": "a" * 40, "dirty": True})
            with self.assertRaises(benchmark.Refused):
                benchmark.checkStamps(trees, runners[:1], head)
            (trees["clang"] / benchmark.STAMP_FILE).unlink()
            with self.assertRaises(benchmark.Refused):
                benchmark.checkStamps(trees, runners[:1], head)

    def test_bar_refuses_too_few_shootout_guests(self):
        self.assertEqual(benchmark.BAR_MINIMUM_SHOOTOUT_GUESTS, 19)
        runners = [benchmark.runnerNamed("isoline-interpreter-tailcall"), benchmark.runnerNamed("wamr-contour")]
        verdict = benchmark.barVerdict(kernelsOf([0.5] * 18), runners)
        self.assertIsNone(verdict["met"])
        self.assertEqual(verdict["rows"], {})
        self.assertEqual(verdict["refused"], ["isoline-interpreter-tailcall has ratios over 18 shootout guests, "
                                              "fewer than the 19 the bar is computed over"])
        verdict = benchmark.barVerdict(kernelsOf([0.5] * 19), runners)
        self.assertTrue(verdict["met"])
        result = {"runs": 1, "runners": [r.name for r in runners], "kernels": kernelsOf([0.5] * 19), "aa": {},
                  "bar": verdict, "provenance": {"machine": {"machine": "x86_64"}, "flags": []}}
        for entry in result["kernels"].values():
            for row in entry["runners"].values():
                row.update({"iterations": 10, "cold_start": 0.01})
        self.assertIn("**Blocking row** isoline-interpreter-tailcall over wamr-contour: geomean 0.5000 over 19",
                      benchmark.reportMarkdown(result))
        result["bar"] = benchmark.barVerdict(kernelsOf([0.5] * 18), runners)
        self.assertIn("**No bar verdict**: isoline-interpreter-tailcall has ratios over 18",
                      benchmark.reportMarkdown(result))

    def test_cold_start_row(self):
        clock = FakeClock()
        executor = FakeExecutor(clock, {"isoline-reference": 0.001, "wamr-contour": 0.001}, startup=0.07)
        timer = benchmark.Timer(fakeCommandOf, executor, clock)
        runners = [benchmark.runnerNamed("isoline-reference"), benchmark.runnerNamed("wamr-contour")]
        entry = benchmark.measureGuest(timer, runners, guest("shootout-sieve.wasm"), runs=3, iterations=10, aa=False)
        for runner in ("isoline-reference", "wamr-contour"):
            self.assertAlmostEqual(entry["runners"][runner]["cold_start"], 0.07)
        result = {"runs": 3, "runners": [r.name for r in runners], "kernels": {"shootout-sieve": entry},
                  "aa": {}, "bar": benchmark.barVerdict({"shootout-sieve": entry}, runners),
                  "provenance": {"machine": {"machine": "x86_64"}, "flags": [{"flag": "-O2", "reason": ""}]}}
        markdown = benchmark.reportMarkdown(result)
        self.assertIn("### Cold start", markdown)
        self.assertIn("| isoline-reference | 70.0 ms |", markdown)
        self.assertIn("| wamr-contour | 70.0 ms |", markdown)

    def test_guest_lock_is_checked(self):
        with tempfile.TemporaryDirectory() as directory:
            directory = pathlib.Path(directory)
            (directory / "micro-a.wasm").write_bytes(b"\0asm")
            digest = hashlib.sha256(b"\0asm").hexdigest()
            lock = directory / "guests.lock"
            lock.write_text(f"# pins\nmicro-a.wasm = {digest}\nmicro-a.wasm.features = mvp\n")
            self.assertEqual([g.file for g in benchmark.checkGuests(lock, directory)], ["micro-a.wasm"])
            (directory / "micro-a.wasm").write_bytes(b"\0asm\1")
            with self.assertRaisesRegex(benchmark.Refused, "is not the guest"):
                benchmark.checkGuests(lock, directory)
            (directory / "micro-a.wasm").write_bytes(b"\0asm")
            (directory / "micro-b.wasm").write_bytes(b"\0asm")
            with self.assertRaisesRegex(benchmark.Refused, "is not in"):
                benchmark.checkGuests(lock, directory)
            (directory / "micro-b.wasm").unlink()
            lock.write_text(f"micro-a.wasm = {digest}\n")
            with self.assertRaisesRegex(benchmark.Refused, "no features row"):
                benchmark.checkGuests(lock, directory)
            # A guest whose name starts with no group's prefix is refused: it would land in no table.
            (directory / "a.wasm").write_bytes(b"\0asm")
            lock.write_text(f"micro-a.wasm = {digest}\nmicro-a.wasm.features = mvp\n"
                            f"a.wasm = {digest}\na.wasm.features = mvp\n")
            with self.assertRaisesRegex(benchmark.Refused, "in no guest group"):
                benchmark.checkGuests(lock, directory)
            # A frozen kernel is checked against its SHA-256: an edited one is refused.
            (directory / "a.wasm").unlink()
            (directory / "kernel.wat").write_text("(module)\n")
            kernelDigest = hashlib.sha256(b"(module)\n").hexdigest()
            lock.write_text(f"micro-a.wasm = {digest}\nmicro-a.wasm.features = mvp\n"
                            f"micro-a.wasm.source = kernel.wat\nmicro-a.wasm.source-sha256 = {kernelDigest}\n")
            self.assertEqual(len(benchmark.checkGuests(lock, directory, directory)), 1)
            (directory / "kernel.wat").write_text("(module (func))\n")
            with self.assertRaisesRegex(benchmark.Refused, "is not the kernel"):
                benchmark.checkGuests(lock, directory, directory)
        # The committed guests hold to their lock.
        self.assertEqual(len(benchmark.checkGuests()), COMMITTED_GUESTS)

    def test_guest_groups(self):
        # Every guest is in the group its prefix names; the JavaScript guests are information only: no run takes
        # them unasked, and --guests takes them by name, file or group.
        self.assertEqual(guest("shootout-fib2.wasm").group, "shootout")
        self.assertEqual(guest("micro-loop.wasm").group, "micro")
        self.assertEqual(guest("js-richards.wasm").group, "javascript")
        guests = [guest("shootout-fib2.wasm"), guest("micro-loop.wasm"), guest("js-richards.wasm"),
                  guest("js-json.wasm")]

        def names(selection):
            arguments = argparse.Namespace(runners="", guests=selection)
            return [g.name for g in benchmark.selected(arguments, guests)[1]]

        self.assertEqual(names(""), ["shootout-fib2", "micro-loop"])
        self.assertEqual(names("javascript"), ["js-richards", "js-json"])
        self.assertEqual(names("js-json.wasm,shootout-fib2"), ["shootout-fib2", "js-json"])
        committed = {g.group for g in benchmark.checkGuests()}
        self.assertEqual(committed, {group.name for group in benchmark.GUEST_GROUPS})

    def test_runners_run_the_guests_their_features_hold(self):
        # A P5b guest runs on Isoline's interpreters and on Wasmtime; not on WAMR, and on the compiled engine
        # only once its gate flipped its feature (tail calls since P5b-a, SIMD since P5b-c); an MVP guest
        # runs everywhere. P5b's groups are taken only where --guests names them.
        p5b = guest("tailcall-mutual.wasm", "mvp,bulk-memory,tail-call")
        simd = guest("simd-fir.wasm", "mvp,simd")
        mvp = guest("shootout-fib2.wasm")
        self.assertEqual([r.name for r in benchmark.RUNNERS if not r.runs(mvp)], [])
        running = {r.name for r in benchmark.RUNNERS if r.runs(p5b)}
        self.assertIn("isoline-interpreter-tailcall", running)
        self.assertIn("isoline-reference", running)
        self.assertIn("wasmtime", running)
        self.assertIn("isoline-compiled", running)
        self.assertNotIn("wamr-contour", running)
        self.assertNotIn("wasmtime-guard-parity", running)
        self.assertIn("isoline-compiled", {r.name for r in benchmark.RUNNERS if r.runs(simd)})
        self.assertEqual(p5b.group, "tailcall")
        self.assertEqual(benchmark.guestGroupOf("simd-fir.wasm").selection, "on-request")
        # Every committed guest's features are known to the runners' sets.
        for committed in benchmark.checkGuests():
            self.assertLessEqual(set(committed.features.split(",")), benchmark.INTERPRETER_FEATURES, committed.file)

    def test_instruction_rows_count_the_round_trip_with_its_guest(self):
        # Counting the JavaScript guests leaves the round trip alone; a selection with micro-loop counts it.
        def commandOf(runner, guest, iterations, invocations, extra=()):
            return [guest.file, str(iterations), str(invocations), *extra]

        tailcall = [benchmark.runnerNamed("isoline-interpreter-tailcall")]
        javascript = [guest("js-json.wasm"), guest("js-richards.wasm")]
        _, rows = benchmark.instructionRows(tailcall, javascript, commandOf, {})
        self.assertEqual([row[1] for row in rows], ["js-json", "js-richards"])
        self.assertIs(rows[0][3], benchmark.INSTRUCTION_COUNTERS["cachegrind"])
        _, rows = benchmark.instructionRows(tailcall, [guest(benchmark.CALLS_GUEST)], commandOf, {})
        self.assertEqual([row[1] for row in rows], ["micro-loop", benchmark.CALL_INSTRUCTION_ROW])
        self.assertEqual(rows[1][4][0][1], [benchmark.CALLS_GUEST, "0", str(benchmark.CALL_INSTRUCTION_INVOCATIONS + 1)])

    def test_counter_follows_the_guest_group(self):
        # A valgrind-counted build counts the JavaScript guests with cachegrind, whose out file's summary line the
        # same reader takes; a perf-counted build (MSVC under wine) keeps perf for every guest.
        clang = benchmark.buildNamed("clang")
        msvc = benchmark.buildNamed("msvc")
        cachegrind = benchmark.INSTRUCTION_COUNTERS["cachegrind"]
        self.assertIs(benchmark.counterFor(clang, guest("shootout-fib2.wasm")),
                      benchmark.INSTRUCTION_COUNTERS["callgrind"])
        self.assertIs(benchmark.counterFor(clang, guest("js-splay.wasm")), cachegrind)
        self.assertIs(benchmark.counterFor(msvc, guest("js-splay.wasm")), benchmark.INSTRUCTION_COUNTERS["perf"])
        self.assertIn("--tool=cachegrind", cachegrind.command)
        self.assertEqual(cachegrind.read("desc: I1 cache:\ncmd: x\nevents: Ir\nsummary: 4321\n"), 4321)
        for group in benchmark.GUEST_GROUPS:
            self.assertIn(group.valgrindTool, benchmark.INSTRUCTION_COUNTERS)

    def test_wamr_patches_are_pinned(self):
        with tempfile.TemporaryDirectory() as directory:
            directory = pathlib.Path(directory)
            # Bytes, not text: a text write on Windows ends the line with CRLF, and the hash is of the bytes.
            (directory / "one.patch").write_bytes(b"diff\n")
            digest = hashlib.sha256(b"diff\n").hexdigest()
            lock = directory / "patches.lock"
            lock.write_text(f"contour.commit = abc\npatches = one.patch\nsha256.one.patch = {digest}\n")
            self.assertEqual(benchmark.checkWamrPatches(lock, directory),
                             {"contour_commit": "abc", "patches": {"one.patch": digest}})
            (directory / "one.patch").write_bytes(b"diff changed\n")
            with self.assertRaisesRegex(benchmark.Refused, "is not the patch"):
                benchmark.checkWamrPatches(lock, directory)
            lock.write_text("patches = one.patch\n")
            with self.assertRaisesRegex(benchmark.Refused, "pins no SHA-256"):
                benchmark.checkWamrPatches(lock, directory)
        # The committed patches hold to their lock.
        self.assertEqual(len(benchmark.checkWamrPatches()["patches"]), 2)

    def test_flag_table_is_recorded(self):
        recorded = benchmark.provenance(benchmark.checkGuests())
        self.assertEqual([row["flag"] for row in recorded["flags"]], [flag.flag for flag in benchmark.FLAG_TABLE])
        for flag in ("-O2", "-fno-lto", "-fcf-protection", "-D_FORTIFY_SOURCE=3", "-fstack-clash-protection",
                     "-fstack-protector-strong", "-fPIE", "-pie", "-Wl,-z,relro", "-Wl,-z,now"):
            self.assertIn(flag, [row["flag"] for row in recorded["flags"]])
        self.assertNotIn("node", recorded["machine"])
        compile = benchmark.flagsFor("compile", "x86_64")
        self.assertLess(compile.index("-U_FORTIFY_SOURCE"), compile.index("-D_FORTIFY_SOURCE=3"))
        self.assertIn("-fcf-protection", compile)
        self.assertNotIn("-fcf-protection", benchmark.flagsFor("compile", "aarch64"))
        self.assertNotIn("-pie", compile)
        self.assertIn("-pie", benchmark.flagsFor("link", "x86_64"))
        self.assertNotIn("-D_FORTIFY_SOURCE=3", benchmark.flagsFor("link", "x86_64"))
        self.assertNotIn("-march=native", [row["flag"] for row in recorded["flags"]])
        self.assertEqual(set(recorded["compilers"]), {build.name for build in benchmark.BUILDS})
        for versions in recorded["compilers"].values():
            self.assertLessEqual({"c", "cxx"}, set(versions))
        # The MSVC row is timed under wine, whose version is recorded beside the compiler's.
        self.assertIn("wine", recorded["compilers"]["msvc"])
        # Each family takes its own rows: MSVC none of GCC's and Clang's, and they none of MSVC's.
        msvc = benchmark.flagsFor("compile", "x86_64", family="msvc")
        self.assertEqual(msvc[:3], ["/O2", "/Ob2", "/DNDEBUG"])
        self.assertIn("/guard:cf", msvc)
        self.assertNotIn("-O2", msvc)
        self.assertNotIn("/O2", compile)
        self.assertEqual(benchmark.flagsFor("link", "x86_64", family="msvc"),
                         ["/guard:cf", "/OPT:REF", "/OPT:ICF", "/CETCOMPAT"])
        self.assertIn("wasi-sdk", recorded["guest_compiler"])
        self.assertEqual(recorded["wamr"]["commit"], "25bd7eb63e828e4bd242cc9b38d260b4b31c6605")
        self.assertEqual(len(recorded["guests"]), COMMITTED_GUESTS)

    def test_checksums_must_agree(self):
        clock = FakeClock()
        executor = FakeExecutor(clock, {"isoline-reference": 0.001, "wamr-contour": 0.001})
        original = executor.run

        def lying(command):
            output = json.loads(original(command))
            if command[0] == "wamr-contour":
                output["checksum"] = 7
            return json.dumps(output)

        executor.run = lying
        timer = benchmark.Timer(fakeCommandOf, executor, clock)
        runners = [benchmark.runnerNamed("isoline-reference"), benchmark.runnerNamed("wamr-contour")]
        with self.assertRaisesRegex(benchmark.Refused, "disagree"):
            benchmark.measureGuest(timer, runners, guest("micro-g.wasm"), runs=1, iterations=1, aa=False)

    def test_wasmtime_checksum_is_unsigned(self):
        runner = benchmark.runnerNamed("wasmtime")
        self.assertEqual(benchmark.checksumOf(runner, "warning: experimental\n-1\n"), (1 << 64) - 1)
        self.assertEqual(benchmark.checksumOf(benchmark.runnerNamed("wamr-contour"), '{"checksum": 5}'), 5)

    def test_report_replaces_its_block(self):
        with tempfile.TemporaryDirectory() as directory:
            doc = pathlib.Path(directory) / "performance.md"
            doc.write_text(f"# Performance\n\nbefore\n{benchmark.REPORT_BEGIN}\nold\n{benchmark.REPORT_END}\nafter\n")
            benchmark.writeReport(doc, "new")
            self.assertEqual(doc.read_text(), f"# Performance\n\nbefore\n{benchmark.REPORT_BEGIN}\nnew\n"
                                              f"{benchmark.REPORT_END}\nafter\n")
            doc.write_text("no markers\n")
            with self.assertRaises(benchmark.Refused):
                benchmark.writeReport(doc, "new")

    def test_instruction_tolerance(self):
        baseline = {"isoline-reference": {"a": 1000, "b": 1000}}
        measured = {"isoline-reference": {"a": 1010, "b": 1011, "c": 5}}
        self.assertEqual(benchmark.compareInstructions(baseline, measured),
                         [("isoline-reference", "b", 1000, 1011), ("isoline-reference", "c", None, 5)])
        self.assertEqual(benchmark.callgrindInstructions("events: Ir\nsummary: 12345\n"), 12345)
        # The kernel's count leaves out what a run at 0 iterations counts: start, load, lowering.
        self.assertEqual(benchmark.kernelInstructions(15000, 12000), 3000)
        with self.assertRaises(benchmark.Refused):
            benchmark.kernelInstructions(100, 200)

    def test_merge_keeps_the_quieter_measurement(self):
        def kernel(spread, time):
            return {"group": "micro", "simd": False, "checksum": 1,
                    "runners": {"wamr-contour": {"per_iteration": time, "aa_spread": spread, "pairs": [[1, 0]],
                                                 "iterations": 1, "median": time, "cold_start": 0.0}}}
        def run(kernels):
            return {"runners": ["wamr-contour"], "kernels": kernels}
        base = run({"a": kernel(0.05, 1.0), "b": kernel(0.01, 2.0)})
        merged = benchmark.mergeRuns(base, [run({"a": kernel(0.03, 1.5), "b": kernel(0.02, 9.0)}),
                                            run({"a": kernel(0.04, 7.0)})])
        self.assertEqual(merged["kernels"]["a"]["runners"]["wamr-contour"]["per_iteration"], 1.5)
        self.assertEqual(merged["kernels"]["b"]["runners"]["wamr-contour"]["per_iteration"], 2.0)
        self.assertEqual(merged["merged"], {"a": 1, "b": 0})
        self.assertEqual(merged["aa"]["wamr-contour"][1], benchmark.AA_VERDICT_REPEAT)
        self.assertEqual(base["kernels"]["a"]["runners"]["wamr-contour"]["per_iteration"], 1.0)
        with self.assertRaisesRegex(benchmark.Refused, "other runners"):
            benchmark.mergeRuns(base, [{"runners": ["wasmtime"], "kernels": {}}])
        with self.assertRaisesRegex(benchmark.Refused, "no row for"):
            benchmark.mergeRuns(base, [run({"c": kernel(0.0, 1.0)})])

    def test_call_instructions(self):
        self.assertEqual(benchmark.callInstructions(5_000_000 + 1000 * 4_234, 5_000_000), 4_234)
        self.assertEqual(benchmark.callInstructions(1_500, 1_000, invocations=100), 5)
        with self.assertRaises(benchmark.Refused):
            benchmark.callInstructions(1, 2)

    def test_instruction_table(self):
        instructions = {"wamr-contour": {"a.wasm": 200, "b.wasm": 100}, "isoline-interpreter-tailcall": {"a.wasm": 100}}
        lines = benchmark.instructionsMarkdown(instructions, "wamr-contour")
        self.assertIn("| a.wasm | 100 (0.50×) | 200 |", lines)
        self.assertIn("| b.wasm | – | 100 |", lines)

    def test_a_container_build_runs_in_its_image(self):
        # GCC 14 is not the host's compiler: its tree is configured and built in a container, with the C++
        # runtime linked statically, so that its binaries run on the host beside every other runner's.
        gcc14 = benchmark.buildNamed("gcc14")
        command = benchmark.inBuild(gcc14, ["cmake", "--version"])
        self.assertEqual(command[:3], ["podman", "run", "--rm"])
        self.assertIn(gcc14.container, command)
        self.assertEqual(command[-2:], [gcc14.cmake, "--version"])
        self.assertEqual(benchmark.inBuild(benchmark.buildNamed("clang"), ["cmake", "--version"]),
                         ["cmake", "--version"])
        configure = benchmark.configureCommand(gcc14, jobs=4, paceScheduler="", wamrArchive="")
        self.assertIn("-DCMAKE_CXX_COMPILER=g++-14", configure)
        linker = next(argument for argument in configure if argument.startswith("-DCMAKE_EXE_LINKER_FLAGS="))
        self.assertIn("-static-libstdc++", linker)
        self.assertIn("-pie", linker)
        self.assertEqual(benchmark.buildNamed("gcc14").targets, ("isoline-benchmark",))
        self.assertEqual(benchmark.runnerNamed("isoline-interpreter-threaded-gcc14").build, "gcc14")

    def test_a_cross_build_takes_its_toolchain_and_launcher(self):
        # MSVC's tree is configured with its toolchain file and its family's flags, and its binaries run through
        # the tree's wine launcher, with their suffix.
        msvc = benchmark.buildNamed("msvc")
        configure = benchmark.configureCommand(msvc, jobs=4, paceScheduler="", wamrArchive="")
        self.assertIn(f"-DCMAKE_TOOLCHAIN_FILE={benchmark.MSVC_TOOLCHAIN}", configure)
        self.assertFalse(any(argument.startswith("-DCMAKE_CXX_COMPILER=") for argument in configure))
        self.assertIn("-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded", configure)
        self.assertIn("-DCMAKE_CXX_FLAGS_RELEASE=/O2 /Ob2 /DNDEBUG /Gw /Gy /guard:cf", configure)
        self.assertEqual(msvc.targets, ("isoline-benchmark", "wamr-contour"))
        commandOf = benchmark.commandFactory({"msvc": pathlib.Path("/m")}, None)
        g = guest("shootout-fib2.wasm")
        path = str(benchmark.GUESTS / "shootout-fib2.wasm")
        # Without a display, which wine would otherwise load its graphics driver for at every start.
        unset = ["env", "-u", "DISPLAY", "-u", "WAYLAND_DISPLAY"]
        self.assertEqual(commandOf(benchmark.runnerNamed("isoline-interpreter-switch-msvc"), g, 5, 1),
                         [*unset, str(pathlib.Path("/m")) + "/wine-run.sh",
                          str(pathlib.Path("/m") / "benchmarks/isoline-benchmark.exe"), path, "5", "--engine",
                          "interpreter", "--dispatch", "switch"])
        self.assertEqual(commandOf(benchmark.runnerNamed("wamr-contour-msvc"), g, 0, 3)[len(unset) + 1:],
                         [str(pathlib.Path("/m") / "benchmarks/wamr/wamr-contour/isoline-benchmark-wamr.exe"), path,
                          "0", "--invocations", "3"])
        # Its session keeps one wineserver for the tree's prefix, once any running one has gone.
        self.assertEqual([benchmark.inTree(part, "/m") for part in msvc.session][:2],
                         ["env", "WINEPREFIX=/m/wineprefix"])
        self.assertEqual(msvc.counter, "perf")

    def test_instruction_counters(self):
        # A kernel row is the count at the counter's iterations less the one at 0, per iteration.
        self.assertEqual(benchmark.kernelInstructions(1500, 500), 1000)
        self.assertEqual(benchmark.kernelInstructions(10_000_500, 500, iterations=10), 1_000_000)
        with self.assertRaises(benchmark.Refused):
            benchmark.kernelInstructions(400, 500, iterations=10)
        # perf stat -x, writes CSV: the count, the unit, the event.
        perf = "# started on Sat Nov 28 23:00:00 2026\n\n7387923,,instructions:u,4396836,100.00,,\n"
        self.assertEqual(benchmark.perfInstructions(perf), 7387923)
        with self.assertRaises(benchmark.Refused):
            benchmark.perfInstructions("# started\n")
        self.assertEqual(benchmark.callgrindInstructions("events: Ir\nsummary: 1234\n"), 1234)
        # Every build names a counter of the table; one whose process start varies runs more iterations.
        for build in benchmark.BUILDS:
            self.assertIn(build.counter, benchmark.INSTRUCTION_COUNTERS)
        self.assertEqual(benchmark.INSTRUCTION_COUNTERS["callgrind"].iterations, benchmark.INSTRUCTION_ITERATIONS)
        self.assertGreater(benchmark.INSTRUCTION_COUNTERS["perf"].iterations, 1)

    def test_instruction_matrix(self):
        # The blocking rows' instruction ratios over their baselines, per shootout guest and for the round trip;
        # a cell at or above the target (instructions undershoot time) is a miss to tune.
        counts = {"wamr-contour": {"shootout-a": 100, "shootout-b": 100, "micro-c": 100,
                                   benchmark.CALL_INSTRUCTION_ROW: 1000},
                  "isoline-interpreter-tailcall": {"shootout-a": 90, "shootout-b": 96, "micro-c": 500,
                                                   benchmark.CALL_INSTRUCTION_ROW: 1500},
                  "isoline-interpreter-switch": {"shootout-a": 200, "shootout-b": 200}}
        rows, misses = benchmark.instructionMatrix(counts, list(benchmark.RUNNERS))
        self.assertEqual(set(rows), {"isoline-interpreter-tailcall"})
        self.assertEqual(rows["isoline-interpreter-tailcall"],
                         {"shootout-a": 0.9, "shootout-b": 0.96, benchmark.CALL_INSTRUCTION_ROW: 1.5})
        self.assertEqual(misses, [("isoline-interpreter-tailcall", benchmark.CALL_INSTRUCTION_ROW, 1.5),
                                  ("isoline-interpreter-tailcall", "shootout-b", 0.96)])
        self.assertEqual(benchmark.INSTRUCTION_TARGET, 0.95)
        # --update merges the guests it measured into the baseline, keeping the other runners and guests.
        known = {"x", "y", "z"}
        self.assertEqual(benchmark.mergedInstructions({"a": {"x": 1}, "b": {"x": 2, "y": 5}},
                                                      {"b": {"x": 3}, "c": {"z": 4}}, known),
                         {"a": {"x": 1}, "b": {"x": 3, "y": 5}, "c": {"z": 4}})
        # A guest the lock no longer has leaves the baseline, measured or not.
        self.assertEqual(benchmark.mergedInstructions({"a": {"x": 1, "gone": 7}}, {"b": {"gone": 8}}, known),
                         {"a": {"x": 1}, "b": {}})

    def test_runner_commands(self):
        commandOf = benchmark.commandFactory({"clang": pathlib.Path("/c"), "gcc": pathlib.Path("/g")},
                                             pathlib.Path("/w/wasmtime"))
        g = guest("shootout-fib2.wasm")
        path = str(benchmark.GUESTS / "shootout-fib2.wasm")
        # The binaries' paths as this platform spells them (backslashes on Windows).
        isoline = str(pathlib.Path("/g") / "benchmarks/isoline-benchmark")
        wamr = str(pathlib.Path("/c") / "benchmarks/wamr/wamr-contour/isoline-benchmark-wamr")
        self.assertEqual(commandOf(benchmark.runnerNamed("isoline-interpreter-switch-gcc"), g, 5, 1),
                         [isoline, path, "5", "--engine", "interpreter", "--dispatch", "switch"])
        self.assertEqual(commandOf(benchmark.runnerNamed("isoline-interpreter-threaded"), g, 5, 1),
                         [str(pathlib.Path("/c") / "benchmarks/isoline-benchmark"), path, "5", "--engine",
                          "interpreter", "--dispatch", "threaded"])
        self.assertEqual(commandOf(benchmark.runnerNamed("isoline-interpreter-tailcall-gcc"), g, 5, 1),
                         [isoline, path, "5", "--engine", "interpreter", "--dispatch", "tailcall"])
        self.assertEqual(commandOf(benchmark.runnerNamed("wamr-contour"), g, 5, 3),
                         [wamr, path, "5", "--invocations", "3"])
        self.assertEqual(commandOf(benchmark.runnerNamed("wasmtime"), g, 5, 1),
                         [str(pathlib.Path("/w/wasmtime")), "run", "-W", "timeout=86400s", "-O",
                          "memory-reservation=0", "-O", "memory-guard-size=0", "-C",
                          "cache=n", "--invoke", "run", path, "5"])
        self.assertEqual(commandOf(benchmark.runnerNamed("wasmtime"), g, 5, 1, ("-C", "parallel-compilation=n")),
                         [str(pathlib.Path("/w/wasmtime")), "run", "-W", "timeout=86400s", "-O",
                          "memory-reservation=0", "-O", "memory-guard-size=0", "-C",
                          "parallel-compilation=n", "-C", "cache=n", "--invoke", "run", path, "5"])
        # The compiled engine, with the host CPU's features, which isoline-benchmark names as an embedder would.
        self.assertEqual(commandOf(benchmark.runnerNamed("isoline-compiled"), g, 5, 1),
                         [str(pathlib.Path("/c") / "benchmarks/isoline-benchmark"), path, "5", "--engine",
                          "compiled"])
        # Debug code (--debug): the fast dispatch of the release builds, a debugger attached.
        self.assertEqual(commandOf(benchmark.runnerNamed("isoline-interpreter-debug"), g, 5, 1),
                         [str(pathlib.Path("/c") / "benchmarks/isoline-benchmark"), path, "5", "--engine",
                          "interpreter", "--dispatch", "tailcall", "--debug"])
        with self.assertRaises(benchmark.Refused):
            commandOf(benchmark.runnerNamed("wasmtime"), g, 0, 10)

    def test_the_debug_row_gates_nothing(self):
        # Debug code is information: no ratio of a dispatch row, engine bar or cell bar reads it, so that it counts
        # at its counter's own N, as the reference interpreter it is held against by hand does.
        debug = benchmark.runnerNamed("isoline-interpreter-debug")
        self.assertEqual(debug.roles, ("information",))
        self.assertEqual(benchmark.comparedRunners(debug), {debug.name})
        self.assertNotIn(debug.name, {name for bar in benchmark.ENGINE_BARS for name in (bar.runner, bar.against)})
        self.assertNotIn(debug.name, {name for gate in benchmark.CELL_GATES for name in gate.runners})
        g = guest("shootout-fib2.wasm")
        self.assertEqual(benchmark.guestIterations(debug, g, {}),
                         benchmark.guestIterations(benchmark.runnerNamed("isoline-reference"), g, {}))

    def test_an_invalid_cell_stays_out_of_the_geomean(self):
        # A time per iteration that is not positive (t(N) - t(0) under load) is no ratio: its cell is invalid and
        # missed, the geomean and the worst cell are over the others, and neither the bar nor the report raises.
        runners = [benchmark.runnerNamed("isoline-interpreter-tailcall"), benchmark.runnerNamed("wamr-contour")]
        kernels = kernelsOf([0.8, 0.9, 0.7])
        kernels["k1"]["runners"]["isoline-interpreter-tailcall"]["per_iteration"] = -0.38e-3
        kernels["k2"]["runners"]["wamr-contour"]["per_iteration"] = 0.0
        self.assertEqual(benchmark.ratiosOver(kernels, "isoline-interpreter-tailcall", "wamr-contour"),
                         {"k0": 0.8, "k1": None, "k2": None})
        verdict = benchmark.barVerdict(kernels, runners, minimum=3)
        row = verdict["rows"]["isoline-interpreter-tailcall"]
        self.assertEqual(row["invalid"], ["k1", "k2"])
        self.assertTrue(row["cells"]["k1"]["invalid"])
        self.assertIsNone(row["cells"]["k1"]["ratio"])
        self.assertAlmostEqual(row["geomean"], 0.8)
        self.assertEqual(row["worst"], "k0")
        self.assertFalse(row["met"])
        self.assertFalse(verdict["met"])
        # Every cell invalid: no geomean, no worst cell, no exception.
        for entry in kernels.values():
            entry["runners"]["wamr-contour"]["per_iteration"] = -1.0
        row = benchmark.barVerdict(kernels, runners, minimum=3)["rows"]["isoline-interpreter-tailcall"]
        self.assertIsNone(row["geomean"])
        self.assertIsNone(row["worst"])
        result = {"date": "", "runs": 1, "runners": [r.name for r in runners], "kernels": kernels,
                  "bar": benchmark.barVerdict(kernels, runners, minimum=3),
                  "provenance": {"machine": {"machine": "x"}, "flags": []}}
        for entry in kernels.values():
            for row in entry["runners"].values():
                row.update(iterations=1, cold_start=0.0)
        self.assertIn("invalid", benchmark.reportMarkdown(result))

    def test_a_run_keeps_its_samples_and_survives_a_failure(self):
        # The samples are on disk after every runner's pair and every guest; a guest that fails is recorded and
        # skipped, and the verdicts over what was measured never raise.
        clock = FakeClock()
        executor = FakeExecutor(clock, {"isoline-interpreter-tailcall": 0.002, "wamr-contour": 0.004})
        run = executor.run

        def failing(command):
            if command[1] == "broken.wasm" and executor.calls.get(command[0], 0) >= 6:
                raise OSError("the runner crashed")
            return run(command)
        executor.run = failing
        timer = benchmark.Timer(fakeCommandOf, executor, clock)
        runners = [benchmark.runnerNamed("isoline-interpreter-tailcall"), benchmark.runnerNamed("wamr-contour")]
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory) / "run.samples.json"
            log = benchmark.SampleLog(path, runners, {"commit": "c", "dirty": False})
            writes = []
            write = log.write
            log.write = lambda: (write(), writes.append(json.loads(path.read_text())))
            kernels = benchmark.measureGuests(timer, runners, [guest("shootout-fib2.wasm"), guest("broken.wasm")],
                                              2, lambda g: 10, True, 1.0, log)
            self.assertEqual(list(kernels), ["shootout-fib2"])
            # Two series of two rounds of two runners: eight pairs, then the guest, for the first guest.
            self.assertEqual([w["in_progress"]["series"] for w in writes[:8]], ["first"] * 4 + ["repeat"] * 4)
            self.assertEqual(len(writes[3]["in_progress"]["pairs"]["wamr-contour"]), 2)
            self.assertIsNone(writes[8]["in_progress"])
            self.assertIn("shootout-fib2", writes[8]["kernels"])
            saved = json.loads(path.read_text())
            self.assertEqual(saved["runners"], ["isoline-interpreter-tailcall", "wamr-contour"])
            self.assertIn("broken", saved["failed"])
            self.assertIn("the runner crashed", saved["failed"]["broken"])
            self.assertIn("shootout-fib2", saved["kernels"])
        # The verdicts record an error instead of raising it.
        broken = {"g": {"group": "shootout", "runners": {"wamr-contour": {}, "isoline-interpreter-tailcall": {}}}}
        aa, bar, errors = benchmark.verdictsOf(broken, runners, True)
        self.assertEqual(aa, {"isoline-interpreter-tailcall": (0.0, benchmark.AA_VERDICT_OK),
                              "wamr-contour": (0.0, benchmark.AA_VERDICT_OK)})
        self.assertIsNone(bar)
        self.assertTrue(errors[0].startswith("bar: KeyError"))

    def test_the_round_trip_interleaves_and_has_its_own_spread(self):
        # Every round runs each runner once in turn; the per-call time is the median of the runner's own clock,
        # and the A/A spread that of the two series' medians.
        clock = FakeClock()
        calls = []
        invokeNs = {"isoline-interpreter-tailcall": [90, 91, 92, 100], "wamr-contour": [100, 100, 100, 104]}

        class Executor:
            def run(self, command):
                calls.append(command[0])
                ns = invokeNs[command[0]][sum(1 for c in calls if c == command[0]) - 1]
                return json.dumps({"checksum": 1, "load_ns": 1, "invoke_ns": ns * 1000})

        runners = [benchmark.runnerNamed("isoline-interpreter-tailcall"), benchmark.runnerNamed("wamr-contour")]
        timer = benchmark.Timer(fakeCommandOf, Executor(), clock)
        measured = benchmark.measureCalls(timer, runners, guest("micro-loop.wasm"), 1000, 2)
        self.assertEqual(calls, ["isoline-interpreter-tailcall", "wamr-contour"] * 4)
        self.assertAlmostEqual(measured["isoline-interpreter-tailcall"]["per_call"], 91.5e-9)
        self.assertAlmostEqual(measured["wamr-contour"]["aa_spread"], aaOf(100, 102))
        cells = benchmark.roundTripVerdict(measured, runners)
        cell = cells["isoline-interpreter-tailcall"]
        self.assertEqual(cell["against"], "wamr-contour")
        self.assertAlmostEqual(cell["ratio"], 91.5 / 100.0)
        self.assertAlmostEqual(cell["spread"], aaOf(90.5, 96))
        self.assertTrue(cell["met"])

    def test_lanes_combine_into_one_bar(self):
        # Each lane's row keeps its own cells and round trip; the bar is met where every blocking row is, round
        # trip included; a lane's failed guest or a missing round trip is a problem, not a pass.
        def lane(runner, ratios, roundTrip, baseline="wamr-contour"):
            runners = [benchmark.runnerNamed(runner), benchmark.runnerNamed(baseline)]
            bar = benchmark.barVerdict(kernelsOf(ratios, baseline=baseline, runner=runner), runners, minimum=2)
            bar["round_trip"] = {runner: {"against": baseline, "role": "blocking", "ratio": roundTrip,
                                          "spread": 0.01, "met": roundTrip + 0.01 < 1.0}}
            return {"bar": bar, "failed": {}, "errors": []}
        lanes = {"clang": lane("isoline-interpreter-tailcall", [0.8, 0.9], 0.9),
                 "msvc": lane("isoline-interpreter-switch-msvc", [0.5, 0.6], 0.3, baseline="wamr-contour-msvc")}
        # Every blocking row must have run in some lane: two lanes of four leave the bar missed.
        combined = benchmark.combineLanes(lanes)
        self.assertFalse(combined["met"])
        self.assertEqual(combined["problems"], ["isoline-interpreter-tailcall-gcc: no lane ran this blocking row",
                                                "isoline-interpreter-threaded-gcc14: no lane ran this blocking row",
                                                "floor: no lane ran this blocking bar",
                                                "wasmtime: no lane ran this blocking bar",
                                                "guard-parity: no lane ran this blocking bar",
                                                "guard-capped: no lane ran this blocking bar"])
        lanes["gcc16"] = lane("isoline-interpreter-tailcall-gcc", [0.8, 0.9], 0.9)
        lanes["gcc14"] = lane("isoline-interpreter-threaded-gcc14", [0.8, 0.9], 0.9)
        lanes["compiled"] = {"bar": benchmark.barVerdict(withGuardRows(compiledKernels([0.3, 0.3], [0.9, 0.9])),
                                                         engineRunners() + allGuardRunners(), minimum=2),
                             "failed": {}, "errors": []}
        combined = benchmark.combineLanes(lanes)
        self.assertEqual(combined["problems"], [])
        self.assertTrue(combined["met"])
        self.assertEqual(combined["rows"]["isoline-interpreter-switch-msvc"]["lane"], "msvc")
        table = benchmark.combinedMarkdown(combined)
        self.assertIn("| round trip | 0.300 ±1.0 % pass | 0.900 ±1.0 % pass | 0.900 ±1.0 % pass | "
                      "0.900 ±1.0 % pass |", table)
        lanes["clang"] = lane("isoline-interpreter-tailcall", [0.8, 0.9], 0.995)
        self.assertFalse(benchmark.combineLanes(lanes)["met"])
        lanes["clang"] = lane("isoline-interpreter-tailcall", [0.8, 0.9], 0.9)
        lanes["clang"]["failed"] = {"k1": "OSError: crashed"}
        combined = benchmark.combineLanes(lanes)
        self.assertFalse(combined["met"])
        self.assertEqual(combined["problems"], ["clang: k1 failed: OSError: crashed"])
        # A JavaScript guest's failure is information: the bar is met without it.
        lanes["clang"]["failed"] = {"js-splay": "OSError: crashed"}
        self.assertTrue(benchmark.combineLanes(lanes)["met"])

    def test_a_repeat_whose_median_is_not_positive_is_invalid(self):
        # A first median of 0.9 ms and a repeat of -1.5 ms is no A/A spread of 0 but a measurement error: the cell is
        # invalid, missed and out of the geomean, and the bar is not met.
        self.assertEqual(benchmark.aaSpread(0.9e-3, -1.5e-3), float("inf"))
        self.assertEqual(benchmark.aaSpread(-1.5e-3, 0.9e-3), float("inf"))
        self.assertEqual(benchmark.aaSpread(0.9e-3, 0.0), float("inf"))
        runners = [benchmark.runnerNamed("isoline-interpreter-tailcall"), benchmark.runnerNamed("wamr-contour")]
        kernels = kernelsOf([0.9, 0.8, 0.8])
        kernels["k0"]["runners"]["isoline-interpreter-tailcall"]["aa_spread"] = benchmark.aaSpread(0.9e-3, -1.5e-3)
        self.assertFalse(benchmark.validCell(kernels["k0"], "isoline-interpreter-tailcall", "wamr-contour"))
        verdict = benchmark.barVerdict(kernels, runners, minimum=3)
        row = verdict["rows"]["isoline-interpreter-tailcall"]
        self.assertEqual(row["invalid"], ["k0"])
        self.assertAlmostEqual(row["geomean"], 0.8)
        self.assertFalse(row["met"])
        self.assertFalse(verdict["met"])
        # The same for the baseline's repeat, and for the round trip.
        kernels = kernelsOf([0.9, 0.8, 0.8])
        kernels["k1"]["runners"]["wamr-contour"]["aa_spread"] = benchmark.aaSpread(1e-3, -1e-3)
        self.assertFalse(benchmark.barVerdict(kernels, runners, minimum=3)["met"])
        calls = {"isoline-interpreter-tailcall": {"per_call": 90e-9, "aa_spread": benchmark.aaSpread(90e-9, -1e-9)},
                 "wamr-contour": {"per_call": 100e-9, "aa_spread": 0.01}}
        cell = benchmark.roundTripVerdict(calls, runners)["isoline-interpreter-tailcall"]
        self.assertIsNone(cell["ratio"])
        self.assertFalse(cell["met"])
        self.assertEqual(benchmark.formatCell(cell), "invalid")
        # The A/A verdict of such a runner asks for a repeat.
        # An information-only guest's spread asks for no repeat; a verdict-standing one's does.
        noisy = {"wamr-contour": {"aa_spread": 0.5}}
        runner = [benchmark.runnerNamed("wamr-contour")]
        self.assertEqual(benchmark.spreadsOf({"js-json": {"group": "javascript", "runners": noisy}}, runner),
                         {"wamr-contour": []})
        self.assertEqual(benchmark.spreadsOf({"micro-loop": {"group": "micro", "runners": noisy}}, runner),
                         {"wamr-contour": [0.5]})
        self.assertFalse(benchmark.hasVerdictStanding("js-splay"))
        self.assertTrue(benchmark.hasVerdictStanding("shootout-fib2"))
        self.assertTrue(benchmark.hasVerdictStanding("broken"))
        self.assertEqual(benchmark.aaVerdict({"wamr-contour": [0.001, float("inf")]})["wamr-contour"][1],
                         benchmark.AA_VERDICT_REPEAT)

    def test_merge_never_prefers_an_invalid_measurement(self):
        def kernel(spread, time):
            return {"group": "shootout", "simd": False, "checksum": 1,
                    "runners": {"wamr-contour": {"per_iteration": time, "aa_spread": spread, "pairs": [[1, 0]],
                                                 "iterations": 1, "median": time, "cold_start": 0.0}}}
        def run(kernels):
            return {"runners": ["wamr-contour"], "kernels": kernels}
        invalid = benchmark.aaSpread(1e-3, -1e-3)
        base = run({"a": kernel(0.02, 1.0), "b": kernel(invalid, 2.0), "c": kernel(0.01, -1.0)})
        merged = benchmark.mergeRuns(base, [run({"a": kernel(invalid, 1.5), "b": kernel(0.05, 3.0),
                                                 "c": kernel(0.03, 4.0)})])
        # An invalid re-run never replaces a valid measurement, however small it reads; a valid one always
        # replaces an invalid one, whatever its spread.
        self.assertEqual(merged["merged"], {"a": 0, "b": 1, "c": 1})
        merged = benchmark.mergeRuns(base, [run({"b": kernel(invalid, 5.0), "c": kernel(0.0, -2.0)})])
        self.assertEqual(merged["merged"], {"a": 0, "b": 0, "c": 0})


    def test_compiled_floor_blocks(self):
        # The floor: the compiled engine's geomean over the fast interpreter's on the shootout guests, at or below
        # 1.00, blocking. [0.4, 0.6, 1.2] is 0.66, met though one guest is slower.
        verdict = benchmark.barVerdict(compiledKernels([0.4, 0.6, 1.2], [0.5, 0.5, 0.5]), engineRunners(), minimum=3)
        floor = verdict["engines"]["floor"]
        self.assertEqual((floor["runner"], floor["against"], floor["role"], floor["rule"]),
                         ("isoline-compiled", "isoline-interpreter-tailcall", "blocking", "geomean"))
        self.assertAlmostEqual(floor["geomean"], 0.66, places=2)
        self.assertTrue(floor["met"])
        self.assertTrue(verdict["met"])
        # Past 1.00 the floor is missed, and so is the bar.
        verdict = benchmark.barVerdict(compiledKernels([1.1, 1.2, 0.9], [0.5, 0.5, 0.5]), engineRunners(), minimum=3)
        self.assertFalse(verdict["engines"]["floor"]["met"])
        self.assertFalse(verdict["met"])
        # An invalid cell is to be measured again: the floor is not met over the others alone.
        kernels = compiledKernels([0.4, 0.6, 0.5], [0.5, 0.5, 0.5])
        kernels["k1"]["runners"]["isoline-compiled"]["per_iteration"] = -1e-6
        self.assertFalse(benchmark.barVerdict(kernels, engineRunners(), minimum=3)["engines"]["floor"]["met"])

    def gateRun(self, overInterpreter, overWasmtime, machine="aarch64", aa=None, guardOverExplicit=0.95):
        """A benchmark.json of the compiled engine's bars on @p machine, as `run` writes it, with both guard
        layouts at guardOverExplicit times the explicit engine (None: no guard rows), and gate's exit status and
        output over it."""
        kernels = compiledKernels(overInterpreter, overWasmtime)
        runners = engineRunners()
        if guardOverExplicit is not None:
            kernels = withGuardRows(kernels, guardOverExplicit)
            runners += allGuardRunners()
        result = {"bar": benchmark.barVerdict(kernels, runners, minimum=3),
                  "aa": aa or {}, "provenance": {"machine": {"machine": machine}}}
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory) / "benchmark.json"
            path.write_text(json.dumps(result))
            output = io.StringIO()
            with contextlib.redirect_stdout(output):
                status = benchmark.main(["gate", "--json", str(path)])
        return status, output.getvalue()

    def test_arm64_floor_blocks(self):
        # On arm64 as on x86-64, the floor is blocking: a compiled geomean over the fast interpreter past 1.00
        # fails the gate, and one at or below it passes where the Wasmtime bar is met too.
        status, output = self.gateRun([1.1, 1.2, 0.9], [0.5, 0.5, 0.5])
        self.assertEqual(status, benchmark.EXIT_MISSED)
        self.assertIn("floor: missed", output)
        status, output = self.gateRun([0.4, 0.6, 0.9], [0.5, 0.5, 0.5])
        self.assertEqual(status, 0)
        self.assertIn("floor: met", output)

    def test_guard_bars_bind_only_where_guard_pages_compile(self):
        # The guard bars are blocking on the machines that compile guard-page code (GUARD_PAGE_MACHINES): an
        # x86-64 or arm64 run without the guard rows is unmeasured; a machine with no guard-page code (riscv64) is
        # gated on its other bars alone.
        self.assertEqual(benchmark.GUARD_PAGE_MACHINES, ("x86_64", "AMD64", "aarch64", "arm64"))
        for machine in benchmark.GUARD_PAGE_MACHINES:
            status, output = self.gateRun([0.4, 0.6, 0.9], [0.5, 0.5, 0.5], machine=machine, guardOverExplicit=None)
            self.assertEqual(status, benchmark.EXIT_UNMEASURED, machine)
            self.assertIn("guard-parity: unmeasured", output)
            self.assertIn("guard-capped: unmeasured", output)
            status, output = self.gateRun([0.4, 0.6, 0.9], [0.5, 0.5, 0.5], machine=machine)
            self.assertEqual(status, 0, machine)
            self.assertIn("guard-parity: met", output)
            self.assertIn("guard-capped: met", output)
        status, output = self.gateRun([0.4, 0.6, 0.9], [0.5, 0.5, 0.5], machine="riscv64", guardOverExplicit=None)
        self.assertEqual(status, 0)
        self.assertNotIn("guard-", output)

    def test_arm64_guard_bars_block(self):
        # arm64 compiles guard-page code (P6's Task 16), so its guard rows are held to P7's bars: a guard layout
        # slower than explicit checks over the shootout geomean fails the gate.
        status, output = self.gateRun([0.4, 0.6, 0.9], [0.5, 0.5, 0.5], guardOverExplicit=1.05)
        self.assertEqual(status, benchmark.EXIT_MISSED)
        self.assertIn("guard-parity: missed", output)
        self.assertIn("guard-capped: missed", output)

    def test_arm64_wasmtime_bar_blocks(self):
        # The owner's ruling (match or beat the reference before merging): a cell past Wasmtime fails the gate.
        status, output = self.gateRun([0.2, 0.2, 0.2], [0.8, 0.9, 1.05])
        self.assertEqual(status, benchmark.EXIT_MISSED)
        self.assertIn("wasmtime: missed", output)

    def test_unmeasured_after_three_noisy_runs(self):
        # A run whose A/A spread says the machine was not quiet is unmeasured, never met, however its ratios read.
        noisy = {"isoline-compiled": [0.03, benchmark.AA_VERDICT_REPEAT]}
        status, output = self.gateRun([0.4, 0.6, 0.9], [0.5, 0.5, 0.5], aa=noisy)
        self.assertEqual(status, benchmark.EXIT_UNMEASURED)
        self.assertIn("floor: unmeasured", output)
        self.assertNotIn(": met", output)

    def test_unmeasured_floor_exits_non_zero(self):
        # A floor without a verdict (the fast interpreter did not run) exits non-zero; a missed bar outranks it.
        result = {"bar": benchmark.barVerdict(compiledKernels([0.4], [0.5]), engineRunners(), minimum=3), "aa": {}}
        self.assertEqual(benchmark.gateOf(result)["floor"][0], "unmeasured")
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory) / "benchmark.json"
            path.write_text(json.dumps(result))
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(benchmark.main(["gate", "--json", str(path)]), benchmark.EXIT_UNMEASURED)

    def test_wasmtime_runs_with_explicit_bounds_checks(self):
        # Wasmtime checks every access explicitly, as the compiled engine does: no virtual reservation and no
        # guard pages.
        arguments = benchmark.runnerNamed("wasmtime").arguments
        self.assertIn("memory-reservation=0", arguments)
        self.assertIn("memory-guard-size=0", arguments)

    def test_wasmtime_bar_blocks(self):
        # The owner's ruling (Task 19) overrides the plan's published bar: compiled / wasmtime is held to P4's rule,
        # every shootout cell's ratio plus its A/A spread below 1.00, and a miss blocks the merge.
        verdict = benchmark.barVerdict(compiledKernels([0.2, 0.2, 0.2], [0.8, 0.9, 1.05]), engineRunners(),
                                       minimum=3)
        bar = verdict["engines"]["wasmtime"]
        self.assertEqual((bar["runner"], bar["against"], bar["role"], bar["rule"]),
                         ("isoline-compiled", "wasmtime", "blocking", "cells"))
        self.assertEqual(bar["worst"], "k2")
        self.assertEqual([guest for guest, cell in bar["cells"].items() if not cell["met"]], ["k2"])
        self.assertFalse(bar["met"])
        self.assertFalse(verdict["met"])
        kernels = compiledKernels([0.2, 0.2, 0.2], [0.8, 0.9, 0.95])
        self.assertTrue(benchmark.barVerdict(kernels, engineRunners(), minimum=3)["met"])
        # The spread counts, the larger of the two rows'.
        kernels["k2"]["runners"]["wasmtime"]["aa_spread"] = 0.06
        self.assertFalse(benchmark.barVerdict(kernels, engineRunners(), minimum=3)["engines"]["wasmtime"]["met"])
        # A bar whose engine ran without its baseline gets no verdict; one whose engine did not run is not computed.
        ran = [benchmark.runnerNamed(name) for name in ("isoline-compiled", "isoline-interpreter-tailcall")]
        verdict = benchmark.barVerdict(kernels, ran, minimum=3)
        self.assertNotIn("wasmtime", verdict["engines"])
        self.assertIn("wasmtime: its baseline wasmtime did not run", verdict["refused"])
        self.assertIsNone(verdict["met"])
        self.assertEqual(benchmark.barVerdict(kernelsOf([0.8, 0.9, 0.9]), [benchmark.runnerNamed("wamr-contour"),
                         benchmark.runnerNamed("isoline-interpreter-tailcall")], minimum=3)["engines"], {})
        # The report names both bars and their verdicts.
        for entry in kernels.values():
            for row in entry["runners"].values():
                row.update(iterations=10, cold_start=0.01)
        report = benchmark.reportMarkdown({
            "kernels": kernels, "runners": [r.name for r in engineRunners()], "runs": 1, "aa": {},
            "bar": benchmark.barVerdict(kernels, engineRunners(), minimum=3),
            "provenance": {"machine": {"machine": "x86_64"}, "flags": []}})
        self.assertIn("**Floor** (blocking) isoline-compiled over isoline-interpreter-tailcall: geomean 0.2000 at "
                      "or below 1.00 over 3 shootout guests, met.", report)
        self.assertIn("**Wasmtime bar** (blocking) isoline-compiled over wasmtime: every shootout guest below 1.00, "
                      "its ratio plus its A/A spread: geomean", report)
        self.assertIn("missed, 1 of 3 guests at or above 1.00 with their A/A spread.", report)

    def test_guard_rows_exist(self):
        # Both published layouts are runner rows of the compiled engine (isoline-benchmark --bounds), and Wasmtime
        # in its signals-based mode with each layout is their denominator: 4 GiB reserved and a 32 MiB guard, and
        # the capped layout's 32 MiB reserved, nothing more for growth, the same guard.
        for layout in ("parity", "capped"):
            guard = benchmark.runnerNamed(f"isoline-compiled-guard-{layout}")
            self.assertEqual((guard.kind, guard.build, guard.roles, guard.features),
                             ("isoline", "clang", ("engine",), benchmark.COMPILED_FEATURES))
            self.assertEqual(guard.arguments, ("--engine", "compiled", "--bounds", f"guard-{layout}"))
            wasmtime = benchmark.runnerNamed(f"wasmtime-guard-{layout}")
            self.assertEqual((wasmtime.kind, wasmtime.roles), ("wasmtime", ("baseline",)))
        self.assertIn("memory-reservation=4294967296", benchmark.runnerNamed("wasmtime-guard-parity").arguments)
        capped = benchmark.runnerNamed("wasmtime-guard-capped").arguments
        for option in ("memory-reservation=33554432", "memory-guard-size=33554432", "memory-reservation-for-growth=0"):
            self.assertIn(option, capped)
        commandOf = benchmark.commandFactory({"clang": "/tree"}, "/wasmtime")
        self.assertEqual(commandOf(benchmark.runnerNamed("isoline-compiled-guard-capped"), guest("shootout-fib2.wasm"),
                                   7, 1)[2:],
                         ["7", "--engine", "compiled", "--bounds", "guard-capped"])
        self.assertEqual(benchmark.FIRST_FAULT_RUNNERS, ("isoline-compiled", "isoline-compiled-guard-parity",
                                                         "isoline-compiled-guard-capped"))

    def test_guard_not_slower_than_explicit_blocks(self):
        # Guard pages over explicit checks, each layout's shootout geomean at or below 1.00: blocking.
        for layout in ("parity", "capped"):
            verdict = benchmark.barVerdict(guardKernels([0.9, 0.95, 1.05], [0.9, 0.9, 0.9], layout),
                                           guardRunners(layout), minimum=3)
            bar = verdict["engines"][f"guard-{layout}"]
            self.assertEqual((bar["runner"], bar["against"], bar["role"], bar["rule"]),
                             (f"isoline-compiled-guard-{layout}", "isoline-compiled", "blocking", "geomean"))
            self.assertTrue(bar["met"])
            self.assertTrue(verdict["met"])
            verdict = benchmark.barVerdict(guardKernels([1.01, 1.02, 0.99], [0.9, 0.9, 0.9], layout),
                                           guardRunners(layout), minimum=3)
            self.assertGreater(verdict["engines"][f"guard-{layout}"]["geomean"], 1.00)
            self.assertFalse(verdict["engines"][f"guard-{layout}"]["met"])
            self.assertFalse(verdict["met"])
        # A combined run lacks its verdict until a lane ran the guard rows with their denominator.
        self.assertIn("guard-capped: no lane ran this blocking bar", benchmark.combineLanes({})["problems"])

    def test_wasmtime_guard_bar_is_published(self):
        # guard-capped over Wasmtime's capped layout is published: a miss is recorded with its follow-up (P9 makes
        # it Contour's gate), and leaves the bar met.
        kernels = guardKernels([0.9, 0.9, 0.9], [0.8, 1.2, 0.9])
        verdict = benchmark.barVerdict(kernels, guardRunners(), minimum=3)
        bar = verdict["engines"]["wasmtime-guard-capped"]
        self.assertEqual((bar["runner"], bar["against"], bar["role"], bar["rule"]),
                         ("isoline-compiled-guard-capped", "wasmtime-guard-capped", "published", "cells"))
        self.assertFalse(bar["met"])
        self.assertTrue(verdict["met"])
        for entry in kernels.values():
            for row in entry["runners"].values():
                row.update(iterations=10, cold_start=0.01)
        report = benchmark.reportMarkdown({
            "kernels": kernels, "runners": [r.name for r in guardRunners()], "runs": 1, "aa": {}, "bar": verdict,
            "provenance": {"machine": {"machine": "x86_64"}, "flags": []}})
        self.assertIn("**Wasmtime guard-capped bar** (published) isoline-compiled-guard-capped over "
                      "wasmtime-guard-capped", report)
        self.assertIn("missed, 1 of 3 guests at or above 1.00 with their A/A spread; follow-up: P9 makes this bar "
                      "Contour's gate", report)
        # Met, it carries no follow-up.
        verdict = benchmark.barVerdict(guardKernels([0.9, 0.9, 0.9], [0.8, 0.9, 0.9]), guardRunners(), minimum=3)
        self.assertNotIn("follow-up", benchmark.engineBarMarkdown(verdict["engines"]["wasmtime-guard-capped"]))
        # The run's exit status does not read it: a bar is published, never an exit status.
        self.assertEqual(benchmark.EngineBar("x", "a", "b", "cells", 1.0, "published", "X").followUp, "")

    def test_first_fault_is_a_cold_row(self):
        # Every round runs each runner's process once in turn; each sample is the process's own call time to its
        # trap; the report states the median and the slowest.
        calls = []

        class Executor:
            def run(self, command):
                calls.append(command)
                runner = command[-1]
                return json.dumps({"checksum": 0, "load_ns": 1, "invoke_ns": 2000 if runner == "guard-capped" else 1000})

        runners = [benchmark.runnerNamed(name) for name in benchmark.FIRST_FAULT_RUNNERS]
        commandOf = benchmark.firstFaultCommandFactory({"clang": "/tree"})
        self.assertEqual(commandOf(runners[2]), ["/tree/benchmarks/isoline-benchmark", "--measure", "first-fault",
                                                 "--engine", "compiled", "--bounds", "guard-capped"])
        faults = benchmark.measureFirstFaults(commandOf, Executor(), runners, 3, ["taskset", "-c", "6"])
        self.assertEqual([command[-1] for command in calls[:3]], ["compiled", "guard-parity", "guard-capped"])
        self.assertEqual(calls[0][:3], ["taskset", "-c", "6"])
        self.assertEqual(len(calls), 9)
        self.assertAlmostEqual(faults["isoline-compiled-guard-capped"]["median"], 2e-6)
        self.assertEqual(len(faults["isoline-compiled"]["samples"]), 3)
        with self.assertRaises(benchmark.Refused):
            commandOf(benchmark.runnerNamed("wasmtime"))
        report = benchmark.reportMarkdown({
            "kernels": {}, "runners": [], "runs": 1, "aa": {}, "bar": {}, "first_fault": faults,
            "provenance": {"machine": {"machine": "x86_64"}, "flags": []}})
        self.assertIn("### First fault", report)
        self.assertIn("| isoline-compiled-guard-capped | 2.0 µs | 2.0 µs |", report)

    def test_engine_bars_are_data(self):
        # A bar is a row: its engine, its baseline, a rule of BAR_RULES and its limit.
        self.assertEqual([(bar.name, bar.runner, bar.against, bar.rule, bar.limit, bar.role)
                          for bar in benchmark.ENGINE_BARS],
                         [("floor", "isoline-compiled", "isoline-interpreter-tailcall", "geomean", 1.00, "blocking"),
                          ("wasmtime", "isoline-compiled", "wasmtime", "cells", 1.00, "blocking"),
                          ("guard-parity", "isoline-compiled-guard-parity", "isoline-compiled", "geomean", 1.00,
                           "blocking"),
                          ("guard-capped", "isoline-compiled-guard-capped", "isoline-compiled", "geomean", 1.00,
                           "blocking"),
                          ("wasmtime-guard-parity", "isoline-compiled-guard-parity", "wasmtime-guard-parity", "cells",
                           1.00, "published"),
                          ("wasmtime-guard-capped", "isoline-compiled-guard-capped", "wasmtime-guard-capped", "cells",
                           1.00, "published")])
        for bar in benchmark.ENGINE_BARS:
            self.assertIn(bar.rule, benchmark.BAR_RULES)
            benchmark.runnerNamed(bar.runner)
            benchmark.runnerNamed(bar.against)
        # The compiled engine compiles SIMD since P5b-c, and runs the SIMD guest; it is no dispatch row.
        compiled = benchmark.runnerNamed("isoline-compiled")
        self.assertTrue(compiled.runs(benchmark.Guest("micro-simd.wasm", "0" * 64, "mvp,simd")))
        self.assertNotIn("blocking", compiled.roles)
        self.assertNotIn("published", compiled.roles)

    def test_cold_start_includes_compile(self):
        # The compiled engine's t(0) is its process start, load, compilation and instantiation: a cold-start row.
        clock = FakeClock()
        executor = FakeExecutor(clock, {"isoline-compiled": 0.0001, "isoline-interpreter-tailcall": 0.001},
                                startup=0.09)
        timer = benchmark.Timer(fakeCommandOf, executor, clock)
        runners = [benchmark.runnerNamed("isoline-compiled"), benchmark.runnerNamed("isoline-interpreter-tailcall")]
        entry = benchmark.measureGuest(timer, runners, guest("shootout-sieve.wasm"), runs=3, iterations=10, aa=False)
        self.assertAlmostEqual(entry["runners"]["isoline-compiled"]["cold_start"], 0.09)
        result = {"runs": 3, "runners": [r.name for r in runners], "kernels": {"shootout-sieve": entry},
                  "aa": {}, "bar": benchmark.barVerdict({"shootout-sieve": entry}, runners),
                  "provenance": {"machine": {"machine": "x86_64"}, "flags": []}}
        markdown = benchmark.reportMarkdown(result)
        self.assertIn("t(0): process start, load, lowering or compilation, and instantiation", markdown)
        self.assertIn("| isoline-compiled | 90.0 ms |", markdown)

    def test_engine_bars_combine_from_their_lane(self):
        # The engine bars come from the lane that ran the engine with its baselines; a blocking one no lane ran
        # leaves the combined bar missed, and so does a missed one.
        def lane(runner, ratios, baseline):
            runners = [benchmark.runnerNamed(runner), benchmark.runnerNamed(baseline)]
            bar = benchmark.barVerdict(kernelsOf(ratios, baseline=baseline, runner=runner), runners, minimum=2)
            bar["round_trip"] = {runner: {"against": baseline, "role": "blocking", "ratio": 0.5, "spread": 0.01,
                                          "met": True}}
            return {"bar": bar, "failed": {}, "errors": []}
        lanes = {name: lane(runner, [0.8, 0.9], baseline) for name, runner, baseline in (
            ("clang", "isoline-interpreter-tailcall", "wamr-contour"),
            ("msvc", "isoline-interpreter-switch-msvc", "wamr-contour-msvc"),
            ("gcc16", "isoline-interpreter-tailcall-gcc", "wamr-contour"),
            ("gcc14", "isoline-interpreter-threaded-gcc14", "wamr-contour"))}
        combined = benchmark.combineLanes(lanes)
        self.assertFalse(combined["met"])
        self.assertEqual(combined["problems"], ["floor: no lane ran this blocking bar",
                                                "wasmtime: no lane ran this blocking bar",
                                                "guard-parity: no lane ran this blocking bar",
                                                "guard-capped: no lane ran this blocking bar"])
        def engineLane(overWasmtime):
            return {"bar": benchmark.barVerdict(withGuardRows(compiledKernels([0.3, 0.3], overWasmtime)),
                                                engineRunners() + allGuardRunners(), minimum=2),
                    "failed": {}, "errors": []}
        lanes["compiled"] = engineLane([0.9, 0.9])
        combined = benchmark.combineLanes(lanes)
        self.assertEqual(combined["problems"], [])
        self.assertTrue(combined["met"])
        self.assertEqual(combined["engines"]["wasmtime"]["lane"], "compiled")
        self.assertIn("| wasmtime bar | k0 0.900 ±0.0 % pass, k1 0.900 ±0.0 % pass | met |",
                      benchmark.combinedMarkdown(combined))
        lanes["compiled"] = engineLane([0.9, 1.1])
        self.assertFalse(benchmark.combineLanes(lanes)["met"])

    def test_instruction_matrix_holds_the_engine_bars(self):
        # The engine bars' instruction ratios, per shootout guest: an early read of each, as for the dispatch rows.
        counts = {"isoline-compiled": {"shootout-a": 30, "shootout-b": 50, "micro-c": 10},
                  "isoline-interpreter-tailcall": {"shootout-a": 300, "shootout-b": 250},
                  "wasmtime": {"shootout-a": 20, "shootout-b": 50}}
        rows, misses = benchmark.instructionMatrix(counts, list(benchmark.RUNNERS))
        self.assertEqual(rows["floor"], {"shootout-a": 0.1, "shootout-b": 0.2})
        self.assertEqual(rows["wasmtime"], {"shootout-a": 1.5, "shootout-b": 1.0})
        self.assertEqual(misses, [("wasmtime", "shootout-a", 1.5), ("wasmtime", "shootout-b", 1.0)])

    def test_instruction_matrix_fails_on_a_missing_blocking_bar(self):
        # A blocking row or engine bar the baseline lacks a count of is no pass: --matrix names it and fails.
        names = {benchmark.runnerNamed(name).against for name in ("isoline-interpreter-tailcall",
                                                                   "isoline-interpreter-switch-msvc")}
        names |= {runner.name for runner in benchmark.RUNNERS if "blocking" in runner.roles}
        names |= {name for bar in benchmark.ENGINE_BARS for name in (bar.runner, bar.against)}
        counts = {name: {"shootout-a": 100} for name in names}
        self.assertEqual(benchmark.missingBars(counts, list(benchmark.RUNNERS)), [])
        del counts["wasmtime"]
        self.assertEqual(benchmark.missingBars(counts, list(benchmark.RUNNERS)), ["wasmtime"])
        del counts["wamr-contour-msvc"]
        self.assertEqual(benchmark.missingBars(counts, list(benchmark.RUNNERS)),
                         ["isoline-interpreter-switch-msvc", "wasmtime"])
        with tempfile.TemporaryDirectory() as directory:
            baseline = pathlib.Path(directory) / "baseline-instructions.json"
            baseline.write_text(json.dumps(counts))
            saved = benchmark.INSTRUCTIONS_BASELINE
            benchmark.INSTRUCTIONS_BASELINE = baseline
            try:
                with contextlib.redirect_stdout(io.StringIO()) as output:
                    status = benchmark.main(["instructions", "--matrix"])
            finally:
                benchmark.INSTRUCTIONS_BASELINE = saved
        self.assertEqual(status, 1)
        self.assertIn("missing: wasmtime has no count in baseline-instructions.json", output.getvalue())

    def test_wasmtime_is_counted_serially_and_sized(self):
        # callgrind counts Wasmtime's process with its compiler on the calling thread (a pool's idle spinning is
        # no part of a kernel), JIT code checked, and at as many iterations as reach the counter's kernel size by
        # the smallest count the baseline holds of the guest, so that a start's few thousand instructions vanish.
        fib2 = guest("shootout-fib2.wasm")
        counter = benchmark.counterOf(benchmark.runnerNamed("wasmtime"), fib2)
        self.assertIn("--smc-check=all-non-file", counter.command)
        self.assertEqual(counter.runnerArguments, ("-C", "parallel-compilation=n"))
        baseline = {"isoline-compiled": {"shootout-a": 100_000}, "wasmtime": {"shootout-a": 40_000}}
        self.assertEqual(benchmark.iterationsOf(counter, "shootout-a", baseline), counter.sizedTo // 40_000)
        self.assertEqual(benchmark.iterationsOf(counter, "shootout-new", baseline), 1)
        self.assertEqual(benchmark.iterationsOf(counter, "shootout-a", {"x": {"shootout-a": 1}}), counter.maximum)
        self.assertEqual(benchmark.counterOf(benchmark.runnerNamed("isoline-compiled"), fib2),
                         benchmark.INSTRUCTION_COUNTERS["callgrind"])
        self.assertEqual(benchmark.iterationsOf(benchmark.INSTRUCTION_COUNTERS["callgrind"], "shootout-a", baseline),
                         benchmark.INSTRUCTION_ITERATIONS)
        # The runners a ratio compares count a guest at the same iterations, the most any of their counters asks
        # for: Isoline's callgrind at Wasmtime's sized N, so that a guest whose later iterations take shorter paths
        # compares like work.
        a = guest("shootout-a.wasm")
        self.assertEqual(benchmark.guestIterations(benchmark.runnerNamed("isoline-compiled"), a, baseline),
                         counter.sizedTo // 40_000)
        self.assertEqual(benchmark.guestIterations(benchmark.runnerNamed("isoline-compiled"), a, baseline,
                                                   [benchmark.runnerNamed("isoline-compiled")]),
                         benchmark.INSTRUCTION_ITERATIONS)
        _, sized = benchmark.instructionRows([benchmark.runnerNamed("isoline-compiled")], [guest("shootout-a.wasm")],
                                             lambda runner, guest, iterations, invocations, extra=(): [iterations],
                                             baseline)
        self.assertEqual([point for point, _ in sized[0][4]], [counter.sizedTo // 40_000, 0])
        # It calls run() once: no host→guest call row.
        self.assertIn("wasmtime", benchmark.SINGLE_CALL_KINDS)
        _, rows = benchmark.instructionRows([benchmark.runnerNamed("wasmtime")], [guest(benchmark.CALLS_GUEST)],
                                            lambda runner, guest, iterations, invocations, extra=(): [*extra], {})
        self.assertEqual([row[1] for row in rows], ["micro-loop"])
        self.assertEqual(rows[0][4][0][1], ["-C", "parallel-compilation=n"])


    def test_only_compared_runners_share_iterations(self):
        # A ratio's two runners count a guest at one N; a runner no ratio compares (the reference engine, WAMR's
        # classic interpreter: information rows) counts at its own counter's, not at a sized counter's N, which
        # would cost it hours under callgrind.
        a = guest("shootout-a.wasm")
        baseline = {"isoline-compiled": {"shootout-a": 100_000}, "wasmtime": {"shootout-a": 40_000},
                    "isoline-reference": {"shootout-a": 1_000_000_000}}
        sized = benchmark.INSTRUCTION_COUNTERS["callgrind-jit"].sizedTo // 40_000
        compared = benchmark.comparedRunners(benchmark.runnerNamed("isoline-compiled"))
        self.assertTrue({"wasmtime", "wasmtime-guard-capped", "isoline-compiled-guard-capped",
                         "isoline-interpreter-tailcall", "wamr-contour"} <= compared)
        self.assertNotIn("isoline-reference", compared)
        self.assertNotIn("wamr-classic", compared)
        self.assertEqual(benchmark.comparedRunners(benchmark.runnerNamed("isoline-reference")), {"isoline-reference"})
        for name in ("isoline-reference", "wamr-classic"):
            self.assertEqual(benchmark.guestIterations(benchmark.runnerNamed(name), a, baseline),
                             benchmark.INSTRUCTION_ITERATIONS)
        # MSVC's rows are over its own WAMR: their counter's N, not Wasmtime's.
        self.assertEqual(benchmark.guestIterations(benchmark.runnerNamed("isoline-interpreter-switch-msvc"), a,
                                                   baseline), benchmark.INSTRUCTION_COUNTERS["perf"].iterations)
        # Every pair a ratio reads shares its N: each dispatch row with its baseline, each engine bar's two rows,
        # each cell bar's (the arm64 cells are decided by these counts).
        pairs = [(runner.name, runner.against) for runner in benchmark.RUNNERS
                 if {"blocking", "published"} & set(runner.roles)]
        pairs += [(bar.runner, bar.against) for bar in benchmark.ENGINE_BARS]
        pairs += [(bar.runner, bar.against) for gate in benchmark.CELL_GATES for bar in gate.bars]
        self.assertIn("wasmtime-p5b", benchmark.comparedRunners(benchmark.runnerNamed("isoline-compiled")))
        for first, second in pairs:
            self.assertEqual(benchmark.guestIterations(benchmark.runnerNamed(first), a, baseline),
                             benchmark.guestIterations(benchmark.runnerNamed(second), a, baseline), (first, second))
        self.assertEqual(benchmark.guestIterations(benchmark.runnerNamed("isoline-compiled-guard-capped"), a,
                                                   baseline), sized)
        _, rows = benchmark.instructionRows([benchmark.runnerNamed("isoline-reference"),
                                             benchmark.runnerNamed("isoline-compiled")], [a],
                                            lambda runner, guest, iterations, invocations, extra=(): [iterations],
                                            baseline)
        self.assertEqual({row[0].name: [point for point, _ in row[4]] for row in rows},
                         {"isoline-reference": [benchmark.INSTRUCTION_ITERATIONS, 0], "isoline-compiled": [sized, 0]})



def cellRun(ratios, machine="aarch64", spread=0.005, overInterpreter=0.5, gate="p5b-a"):
    """A benchmark.json of @p gate's cells as `run --cells` writes it: guest by guest, the compiled engine at
    ratios[guest] times wasmtime-p5b's time per iteration and @p overInterpreter times the fast interpreter's,
    every row with A/A @p spread (None: no A/A run). A guest @p ratios does not name was not measured."""
    kernels = {}
    for name, ratio in ratios.items():
        rows = {"isoline-compiled": 1e-3, "wasmtime-p5b": 1e-3 / ratio, "isoline-interpreter-tailcall":
                1e-3 / overInterpreter}
        kernels[name] = {"group": benchmark.guestGroupOf(name + ".wasm").name, "runners": {
            row: {"per_iteration": time, "iterations": 100, **({"aa_spread": spread} if spread is not None else {})}
            for row, time in rows.items()}}
    return {"date": "2026-12-12", "runs": 3, "kernels": kernels, "aa": {}, "failed": {},
            "provenance": {"machine": {"machine": machine}}}


def cellCounts(ratios, machine="aarch64", overInterpreter=0.5):
    """The instruction counts of the P5b cells as `instructions --cells GATE --json` writes them (writeCellCounts()):
    guest by guest, the compiled engine at ratios[guest] times wasmtime-p5b's count and @p overInterpreter times the
    fast interpreter's. A guest @p ratios does not name was not counted."""
    with tempfile.TemporaryDirectory() as directory:
        path = pathlib.Path(directory) / "counts.json"
        measured = {"isoline-compiled": {}, "wasmtime-p5b": {}, "isoline-interpreter-tailcall": {}}
        for name, ratio in ratios.items():
            measured["isoline-compiled"][name] = 1_000_000
            measured["wasmtime-p5b"][name] = round(1_000_000 / ratio)
            measured["isoline-interpreter-tailcall"][name] = round(1_000_000 / overInterpreter)
        benchmark.writeCellCounts(path, measured, machine=machine, date="2026-12-14")
        return json.loads(path.read_text())


class HostCallsTest(unittest.TestCase):
    """benchmark.py host-calls: the rows interleaved, their spreads, the ratio and a blocking row's verdict."""

    ROWS = (benchmark.HostCallRow("typed", "isoline", "typed", blocking=True),
            benchmark.HostCallRow(benchmark.HOST_CALLS_AGAINST, "wasmtime", "unchecked"))

    def measure(self, times, checksum=10):
        """measureHostCalls() of ROWS over @p times ({kind: each run's nanoseconds}), and the commands it ran."""
        commands = []
        left = {kind: iter(values) for kind, values in times.items()}

        class Executor:
            def run(self, command):
                commands.append(command)
                return f"{command[-2]} {next(left[command[-2]])} {checksum}\n"

        return benchmark.measureHostCalls(self.ROWS, "tree", 10, 2, Executor(), ("pin",)), commands

    def test_rows_interleave_and_a_blocking_row_is_held_to_the_bar(self):
        table, commands = self.measure({"typed": [6, 6, 6, 6], "unchecked": [8, 8, 8, 8]})
        self.assertEqual([command[2] for command in commands], ["typed", "unchecked"] * 4)
        self.assertEqual(commands[0], ["pin", str(pathlib.Path("tree") / "isoline"), "typed", "10"])
        self.assertAlmostEqual(table["typed"]["ratio"], 0.75)
        self.assertTrue(table["typed"]["met"])
        self.assertNotIn("met", table[benchmark.HOST_CALLS_AGAINST])

    def test_a_match_is_not_a_win(self):
        table, _ = self.measure({"typed": [8, 8, 8, 8], "unchecked": [8, 8, 8, 8]})
        self.assertFalse(table["typed"]["met"])
        # The other row's noise counts as much as its own.
        table, _ = self.measure({"typed": [7.8, 7.8, 7.8, 7.8], "unchecked": [7.8, 7.8, 8.2, 8.2]})
        self.assertFalse(table["typed"]["met"])

    def test_a_run_of_something_else_is_refused(self):
        with self.assertRaises(benchmark.Refused):
            self.measure({"typed": [6] * 4, "unchecked": [8] * 4}, checksum=9)


class GuestCallsTest(unittest.TestCase):
    """benchmark.py guest-calls: the guest→host rows (docs/design/typed-host-functions.md), timed as host-calls' are."""

    def test_every_row_is_held_against_a_row_of_its_own_benchmark(self):
        for table in benchmark.CALL_BENCHMARKS:
            names = {row.name for row in table.rows}
            for row in table.rows:
                self.assertIn(row.against, names, f"{table.command}: {row.name}")

    def test_guest_rows_run_the_guest_kinds_against_wasmtimes_unchecked_host_function(self):
        rows = {row.name: row for row in benchmark.GUEST_CALL_ROWS}
        self.assertEqual(benchmark.GUEST_CALLS_AGAINST, "wasmtime-guest-unchecked")
        self.assertEqual((rows["wasmtime-guest-unchecked"].runner, rows["wasmtime-guest-unchecked"].kind),
                         ("wasmtime-calls-runner", "guest-unchecked"))
        self.assertEqual(rows["isoline-guest-generic"].kind, "guest-generic")
        self.assertEqual(rows["isoline-guest-floor"].kind, "guest-floor")
        self.assertEqual(rows["isoline-guest-typed"].kind, "guest-typed")
        self.assertTrue(rows["isoline-guest-typed"].blocking)
        for row in benchmark.GUEST_CALL_ROWS:
            shape = next((shape for shape in benchmark.GUEST_CALL_SHAPES if row.name.endswith(f"-{shape}")), None)
            expected = f"{benchmark.GUEST_CALLS_AGAINST}-{shape}" if shape else benchmark.GUEST_CALLS_AGAINST
            self.assertEqual(row.against, expected, row.name)
        for shape in benchmark.GUEST_CALL_SHAPES:
            self.assertTrue(rows[f"isoline-guest-typed-{shape}"].blocking)

    def test_each_call_benchmark_is_a_command(self):
        self.assertEqual({table.command for table in benchmark.CALL_BENCHMARKS},
                         {"host-calls", "guest-calls", "nested-calls"})
        with mock.patch.object(benchmark, "measureHostCalls", return_value={}) as measure, \
                tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory) / "guest.json"
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(benchmark.main(["guest-calls", "--rounds", "1", "--json", str(path)]), 0)
            self.assertIs(measure.call_args.args[0], benchmark.GUEST_CALL_ROWS)
            self.assertIn("guest_calls", json.loads(path.read_text()))


class NestedCallsTest(unittest.TestCase):
    """benchmark.py nested-calls: guest to host to guest (#416, milestone 2), each depth held against Wasmtime's
    hop at that depth, timed as guest-calls' rows are, a row's checksum its hop count."""

    def test_each_depth_is_held_against_wasmtimes_hop_at_that_depth(self):
        rows = {row.name: row for row in benchmark.NESTED_CALL_ROWS}
        self.assertEqual(set(rows), {"isoline-nested-typed-1", "isoline-nested-typed-32",
                                     "isoline-nested-typed-store-1", "isoline-nested-generic-1",
                                     "isoline-nested-reentry-1", "isoline-nested-reentry-32",
                                     "isoline-nested-floor-1", "isoline-nested-floor-32",
                                     "wasmtime-nested-unchecked-1", "wasmtime-nested-unchecked-32"})
        for row in benchmark.NESTED_CALL_ROWS:
            depth = row.name.rsplit("-", 1)[1]
            self.assertEqual(row.against, f"wasmtime-nested-unchecked-{depth}", row.name)
            self.assertEqual(row.kind, row.name.split("-", 1)[1], row.name)
            self.assertEqual(row.runner, "wasmtime-calls-runner" if row.name.startswith("wasmtime-")
                             else "benchmarks/isoline-calls-runner", row.name)
            # The re-entry lane's rows are held to the bar; the others are published.
            self.assertEqual(row.blocking, row.name.startswith("isoline-nested-reentry-"), row.name)

    def measure(self, checksum):
        """measureHostCalls() of NESTED_CALL_ROWS, 320 hops a process, every runner printing @p checksum."""

        class Executor:
            def run(self, command):
                return f"{command[-2]} 50 {checksum}\n"

        return benchmark.measureHostCalls(benchmark.NESTED_CALL_ROWS, "tree", 320, 1, Executor())

    def test_a_runner_whose_checksum_is_its_hop_count_is_timed(self):
        table = self.measure(320)
        self.assertEqual(table["isoline-nested-typed-32"]["per_call"], 50)
        self.assertEqual(table["isoline-nested-typed-32"]["ratio"], 1.0)

    def test_a_runner_whose_checksum_is_not_its_hop_count_is_refused(self):
        # 10 calls of run's at depth 32 are 320 hops: a runner that made one hop per call of run's, or a call of
        # run's fewer, ran something else.
        for checksum in (10, 288, 321):
            with self.subTest(checksum=checksum), self.assertRaises(benchmark.Refused):
                self.measure(checksum)

    def test_calls_that_are_no_whole_number_of_runs_at_every_depth_are_refused(self):
        with mock.patch.object(benchmark, "measureHostCalls", return_value={}) as measure, \
                tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory) / "nested.json"
            with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                self.assertEqual(benchmark.main(["nested-calls", "--calls", "1000", "--json", str(path)]), 1)
                measure.assert_not_called()
                self.assertEqual(benchmark.main(["nested-calls", "--rounds", "1", "--json", str(path)]), 0)
            self.assertIs(measure.call_args.args[0], benchmark.NESTED_CALL_ROWS)
            self.assertEqual(measure.call_args.args[2] % (10 * benchmark.NESTED_CALLS_DEEP_DEPTH), 0)
            self.assertIn("nested_calls", json.loads(path.read_text()))


class CellGateTest(unittest.TestCase):
    """The cell gates (CELL_GATES): P5b's per-cell bar (D20) over the P5b-a cells, decided by callgrind instruction
    counts on Linux arm64 with the wall clock published beside them (the owner's ruling of 2026-12-14), its
    Wasmtime row with the lock's feature flags, its selection, gate and report."""

    gate = benchmark.cellGateNamed("p5b-a")
    cells = ("tailcall-threaded-interpreter", "tailcall-mutual", "callref-dispatch", "wide-bignum-mul")

    def gateStatus(self, counts, wallClock=None):
        """gate --cells p5b-a's exit status and output over @p counts (None: no counts file) and @p wallClock (None:
        no run)."""
        with tempfile.TemporaryDirectory() as directory:
            countsPath = pathlib.Path(directory) / "counts.json"
            runPath = pathlib.Path(directory) / "benchmark.json"
            if counts is not None:
                countsPath.write_text(json.dumps(counts))
            if wallClock is not None:
                runPath.write_text(json.dumps(wallClock))
            output = io.StringIO()
            with contextlib.redirect_stdout(output):
                status = benchmark.main(["gate", "--json", str(runPath), "--instructions", str(countsPath),
                                         "--cells", "p5b-a"])
        return status, output.getvalue()

    def test_arm64_cells_are_decided_by_instruction_counts(self):
        # The owner's ruling of 2026-12-14: every P5b cell gate decides its cells by callgrind instruction count,
        # on Linux arm64 (aarch64) alone; the wall clock is a metric of its own, published beside them. P20's GC
        # gates count on the reference machine, x86-64 (D13).
        self.assertEqual(set(benchmark.CELL_METRICS), {"instructions", "wall-clock"})
        for gate in benchmark.CELL_GATES:
            machines = ("x86_64",) if gate.name.startswith("p20") else ("aarch64",)
            self.assertEqual((gate.metric, gate.machines), ("instructions", machines), gate.name)
        self.assertEqual(benchmark.CELL_METRICS["instructions"].command, "instructions")

    def test_p5b_a_cells_are_committed_guests_every_bar_row_runs(self):
        # D20's P5b-a cells: the tail-call, typed-reference and wide-arithmetic kernels, each pinned in the guest
        # lock and run by both of each bar's rows; the bars are the Wasmtime bar and the floor, over no guard layout.
        self.assertEqual(self.gate.guests, self.cells)
        self.assertEqual(self.gate.runners, ("isoline-compiled", "wasmtime-p5b", "isoline-interpreter-tailcall"))
        committed = {g.name: g for g in benchmark.checkGuests()}
        for name in self.gate.guests:
            for runner in self.gate.runners:
                self.assertTrue(benchmark.runnerNamed(runner).runs(committed[name]), (runner, name))
        with self.assertRaises(benchmark.Refused):
            benchmark.cellGateNamed("p5b-z")

    def test_p5b_b_cells_are_committed_guests_every_bar_row_runs(self):
        # D20's P5b-b cells (#89): the throwing and the non-throwing exception kernels and the C++ exnref guest,
        # each pinned in the guest lock and run by both of each bar's rows.
        gate = benchmark.cellGateNamed("p5b-b")
        self.assertEqual(gate.guests, ("eh-deep-throw", "eh-no-throw", "eh-cxx-expressions"))
        committed = {g.name: g for g in benchmark.checkGuests()}
        for name in gate.guests:
            for runner in gate.runners:
                self.assertTrue(benchmark.runnerNamed(runner).runs(committed[name]), (runner, name))

    def test_wasmtime_p5b_row_adds_the_locks_feature_flags(self):
        # D20's baseline: the wasmtime row with wasmtime.flags.p5b-features of scripts/tools.lock, the flags' one
        # source, after the row's own arguments.
        commandOf = benchmark.commandFactory({}, pathlib.Path("/w/wasmtime"))
        g = guest("tailcall-mutual.wasm", "mvp,tail-call")
        path = str(benchmark.GUESTS / g.file)
        features = benchmark.readLock(benchmark.TOOLS_LOCK)["wasmtime.flags.p5b-features"].split()
        self.assertEqual(features[0], "-W")
        self.assertEqual(commandOf(benchmark.runnerNamed("wasmtime-p5b"), g, 5, 1),
                         [str(pathlib.Path("/w/wasmtime")), "run", *benchmark.runnerNamed("wasmtime").arguments,
                          *features, "-C", "cache=n", "--invoke", "run", path, "5"])
        with tempfile.TemporaryDirectory() as directory:
            lock = pathlib.Path(directory) / "tools.lock"
            lock.write_text("other = -x\n")
            with self.assertRaises(benchmark.Refused):
                benchmark.lockedFlags(benchmark.runnerNamed("wasmtime-p5b"), lock)

    def test_cells_select_their_rows_and_guests(self):
        # run --cells p5b-a takes the gate's rows and cells; --runners and --guests still override them.
        guests = [guest(name + ".wasm") for name in (*self.cells, "eh-no-throw", "shootout-fib2")]
        arguments = argparse.Namespace(runners="", guests="", cells="p5b-a")
        runners, chosen = benchmark.selected(arguments, guests)
        self.assertEqual([r.name for r in runners], list(self.gate.runners))
        self.assertEqual([g.name for g in chosen], list(self.cells))
        arguments = argparse.Namespace(runners="wasmtime", guests="tailcall", cells="p5b-a")
        runners, chosen = benchmark.selected(arguments, guests)
        self.assertEqual([r.name for r in runners], ["wasmtime"])
        self.assertEqual([g.name for g in chosen], ["tailcall-threaded-interpreter", "tailcall-mutual"])

    def test_every_cell_below_wasmtime_meets_the_gate(self):
        status, output = self.gateStatus(cellCounts(dict.fromkeys(self.cells, 0.9)))
        self.assertEqual(status, 0)
        self.assertEqual(output.count(": met"), 8)

    def test_a_count_at_wasmtime_misses_whatever_the_wall_clock(self):
        # Instruction counts are exact: no spread, and a ratio of 1.00 is not below 1.00. The wall clock decides
        # nothing: a cell met by count stays met when its time is behind, and is published beside it.
        ratios = dict.fromkeys(self.cells, 0.9)
        ratios["callref-dispatch"] = 1.0
        del ratios["wide-bignum-mul"]
        wallClock = cellRun(dict.fromkeys(self.cells, 1.2), spread=0.015)
        status, output = self.gateStatus(cellCounts(ratios), wallClock)
        self.assertEqual(status, benchmark.EXIT_MISSED)
        self.assertIn("wasmtime callref-dispatch: missed (1.0000; wall clock 1.2000 +1.5 % A/A, published)", output)
        self.assertIn("wasmtime tailcall-mutual: met (0.9000; wall clock 1.2000 +1.5 % A/A, published)", output)
        self.assertIn("wasmtime wide-bignum-mul: unmeasured (wide-bignum-mul was not counted on isoline-compiled "
                      "and wasmtime-p5b", output)

    def test_floor_is_held_per_cell(self):
        status, output = self.gateStatus(cellCounts(dict.fromkeys(self.cells, 0.9), overInterpreter=1.01))
        self.assertEqual(status, benchmark.EXIT_MISSED)
        self.assertIn("floor tailcall-mutual: missed", output)
        self.assertNotIn("wasmtime tailcall-mutual: missed", output)

    def test_unmeasured_cells_are_never_met(self):
        # An unmeasured cell fails the gate: no counts (a wall-clock run alone, however fast, decides nothing), a
        # guest not counted, or counts of a machine that does not decide the cell (Apple Silicon's arm64; x86-64's
        # cells are counted on the reference machine).
        met = dict.fromkeys(self.cells, 0.9)
        for counts, why in ((None, "no callgrind instruction count"), (cellCounts({}), "was not counted"),
                            (cellCounts(met, machine="arm64"), "measured on arm64"),
                            (cellCounts(met, machine="x86_64"), "measured on x86_64")):
            status, output = self.gateStatus(counts, cellRun(dict.fromkeys(self.cells, 0.5)))
            self.assertEqual(status, benchmark.EXIT_UNMEASURED, why)
            self.assertIn(why, output)
            self.assertNotIn(": met", output)

    def test_the_wall_clock_is_published_with_its_own_reasons(self):
        # The published wall clock keeps its A/A rule and its failures, as information beside the decided cell.
        failed = cellRun({})
        failed["failed"] = {"tailcall-mutual": "Refused: the runner crashed"}
        output = self.gateStatus(cellCounts(dict.fromkeys(self.cells, 0.9)), failed)[1]
        self.assertIn("wasmtime tailcall-mutual: met (0.9000; wall clock failed: Refused: the runner crashed, "
                      "published)", output)
        noisy = cellRun(dict.fromkeys(self.cells, 0.9), spread=0.02)
        status, output = self.gateStatus(cellCounts(dict.fromkeys(self.cells, 0.9)), noisy)
        self.assertEqual(status, 0)
        self.assertIn("A/A spread is 2 % or more, published", output)

    def test_report_writes_the_cells_into_their_own_block(self):
        # report --cells writes the gate's block alone, so that the run's report and the cells' share one document.
        begin, end = benchmark.reportMarkers("p5b-a")
        self.assertEqual((begin, end), ("<!-- benchmark:p5b-a:begin -->", "<!-- benchmark:p5b-a:end -->"))
        ratios = dict.fromkeys(self.cells, 0.9)
        ratios["wide-bignum-mul"] = 1.2
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory) / "benchmark.json"
            path.write_text(json.dumps(cellRun(dict.fromkeys(self.cells, 1.1))))
            counts = pathlib.Path(directory) / "counts.json"
            counts.write_text(json.dumps(cellCounts(ratios)))
            doc = pathlib.Path(directory) / "performance.md"
            doc.write_text(f"{benchmark.REPORT_BEGIN}\nrun\n{benchmark.REPORT_END}\n{begin}\nold\n{end}\n")
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(benchmark.main(["report", "--json", str(path), "--instructions", str(counts),
                                                 "--doc", str(doc), "--cells", "p5b-a"]), 0)
            text = doc.read_text()
        self.assertIn(f"{benchmark.REPORT_BEGIN}\nrun\n{benchmark.REPORT_END}", text)
        self.assertNotIn("old", text)
        self.assertIn("Callgrind instruction count counted 2026-12-14 on aarch64", text)
        self.assertIn("**P5b-a cells (D20)**", text)
        self.assertIn("decided by callgrind instruction count on aarch64 alone, wall clock published beside it", text)
        self.assertIn("7 met, 1 missed, 0 unmeasured", text)
        self.assertIn("| wide-bignum-mul | missed (1.2000) | met (0.5000) |", text)
        self.assertIn("| wide-bignum-mul | 1.1000 +0.5 % A/A | 0.5000 +0.5 % A/A |", text)
        self.assertIn("| wide-bignum-mul | 1'000'000 | 833'333 | 2'000'000 |", text)


class GcGroupTest(unittest.TestCase):
    """P20's gc group (D13, D14): its blocking rows, its columns and its cell gates."""

    # D14's ten blocking kernels, by name: what the gc group must hold.
    KERNELS = ("gc-binary-trees", "gc-linked-list", "gc-array-sum", "gc-casts", "gc-i31", "gc-array-copy",
               "gc-struct-fields", "gc-vtable-dispatch", "gc-packed-strings", "gc-large-retained-heap")

    def test_gc_group_has_blocking_rows(self):
        # Every D14 kernel is a committed guest of the gc group and a cell of both of P20's gates, whose bars are
        # D13's: the fast interpreter strictly below WAMR with GC (P20a) and the compiled engine at most Wasmtime
        # with GC (P20b); wasmtime-gc-null is published beside them, never a bar.
        self.assertEqual(set(benchmark.GC_KERNELS), set(self.KERNELS))
        committed = {g.name: g for g in benchmark.checkGuests()}
        for name in self.KERNELS:
            self.assertIn(name, committed)
            self.assertEqual(committed[name].group, "gc", name)
        interpreter = benchmark.cellGateNamed("p20a-gc")
        compiled = benchmark.cellGateNamed("p20b-gc")
        for gate in (interpreter, compiled):
            self.assertEqual(set(gate.guests), set(self.KERNELS), gate.name)
            self.assertNotIn("wasmtime-gc-null", gate.runners, gate.name)
        self.assertEqual(interpreter.runners, ("isoline-interpreter-tailcall", "wamr-gc"))
        self.assertEqual(compiled.runners, ("isoline-compiled", "wasmtime-gc"))
        self.assertEqual(benchmark.runnerNamed("wasmtime-gc").roles, ("baseline",))
        self.assertEqual(benchmark.runnerNamed("wamr-gc").roles, ("baseline",))
        self.assertEqual(benchmark.runnerNamed("wasmtime-gc-null").roles, ("information",))
        # Every column runs every kernel, the compiled engine's since P20b (its guard-page rows too); WAMR without
        # GC runs none.
        for name in ("isoline-interpreter-tailcall", "isoline-reference", "isoline-compiled",
                     "isoline-compiled-guard-parity", "isoline-compiled-guard-capped", "wasmtime-gc",
                     "wasmtime-gc-null", "wamr-gc"):
            for kernel in self.KERNELS:
                self.assertTrue(benchmark.runnerNamed(name).runs(committed[kernel]), (name, kernel))
        self.assertFalse(benchmark.runnerNamed("wamr-contour").runs(committed["gc-casts"]))

    def test_gc_columns_name_their_collector(self):
        # D13: the reference is Wasmtime's default collector, Collector::Auto's choice, which Task 0 measured to be
        # its copying collector, named so that the column does not move with the default; the null collector's
        # column is information. Both run with the wasmtime row's explicit bounds checks.
        commandOf = benchmark.commandFactory({}, pathlib.Path("/w/wasmtime"))
        g = guest("gc-casts.wasm", "mvp,reference-types,function-references,gc")
        for name, collector in (("wasmtime-gc", "collector=copying"), ("wasmtime-gc-null", "collector=null")):
            command = commandOf(benchmark.runnerNamed(name), g, 5, 1)
            self.assertEqual(command[2:2 + len(benchmark.WASMTIME_EXPLICIT)], list(benchmark.WASMTIME_EXPLICIT))
            self.assertIn(collector, command)
            self.assertIn("gc=y", command)


class ThreadsGroupTest(unittest.TestCase):
    """The threads group (D14): its rows, standings, commands and measurement, run as a dry run."""

    def test_every_row_has_its_kernel(self):
        for row in benchmark.THREADS_ROWS:
            self.assertTrue((benchmark.THREADS_SOURCES / f"{row.name}.wat").exists(), row.name)
            self.assertIn(row.metric, ("instructions", "wall-clock"))
            self.assertEqual(row.metric == "instructions", row.agents == 1, row.name)

    def test_contended_rows_are_published_only_and_two_agent_rows_block_with_their_bar(self):
        for name in ("isoline", "isoline-compiled", "isoline-compiled-llsc"):
            column = benchmark.threadsColumnNamed(name)
            standings = {row.name: benchmark.threadsStanding(row, column) for row in benchmark.THREADS_ROWS}
            self.assertEqual(standings["contended-counter"], "published-only", name)
            self.assertEqual(standings["spinlock-handoff"], "published-only", name)
            self.assertEqual(standings["wait-notify-pingpong"], "blocking", name)
            self.assertEqual(standings["spsc-ring"], "blocking", name)
            self.assertEqual(standings["atomic-counter"], "blocking", name)
        reference = benchmark.threadsColumnNamed("wasmtime-explicit")
        self.assertEqual(benchmark.threadsStanding(benchmark.THREADS_ROWS[0], reference), "reference")

    def test_every_bar_names_a_column_and_compiled_bars_are_wasmtime_with_explicit_checks(self):
        names = {column.name for column in benchmark.THREADS_COLUMNS}
        for column in benchmark.THREADS_COLUMNS:
            if column.bar:
                self.assertIn(column.bar, names, column.name)
                self.assertEqual(column.machines, benchmark.threadsColumnNamed(column.bar).machines, column.name)
        self.assertIn("signals-based-traps=n", benchmark.threadsColumnNamed("wasmtime-explicit").arguments)
        self.assertIn("cranelift.has_lse=false", benchmark.threadsColumnNamed("wasmtime-explicit-nolse").arguments)
        self.assertEqual(benchmark.threadsColumnNamed("isoline-compiled-llsc").arguments, ("compiled.llsc",))

    def test_spin_columns_are_their_participant_with_the_park_spin_and_its_bar(self):
        for name, participant in (("isoline-compiled", "compiled"), ("isoline-compiled-llsc", "compiled.llsc")):
            plain = benchmark.threadsColumnNamed(name)
            spinning = benchmark.threadsColumnNamed(f"{name}-spin256")
            self.assertEqual(spinning.arguments, (participant, "park-spin=256"))
            self.assertEqual((spinning.bar, spinning.machines), (plain.bar, plain.machines))
            self.assertEqual(spinning.rows, benchmark.THREADS_WAIT_ROWS)

    def test_spin_columns_measure_the_wait_rows_alone(self):
        with tempfile.TemporaryDirectory() as tree:
            plan = benchmark.threadsPlan(benchmark.THREADS_ROWS, benchmark.THREADS_COLUMNS, tree)
            spinRows = {cell["row"] for cell in plan if cell["column"].endswith("-spin256")}
            self.assertEqual(spinRows, set(benchmark.THREADS_WAIT_ROWS))
            plainRows = {cell["row"] for cell in plan if cell["column"] == "isoline-compiled"}
            self.assertEqual(plainRows, {row.name for row in benchmark.THREADS_ROWS})
            for name in benchmark.THREADS_WAIT_ROWS:
                self.assertIn(name, {row.name for row in benchmark.THREADS_ROWS})

    def test_wamr_kernels_define_their_memory_and_carry_an_auxiliary_stack(self):
        for row in benchmark.THREADS_ROWS:
            text = benchmark.wamrThreadsText((benchmark.THREADS_SOURCES / f"{row.name}.wat").read_text())
            self.assertNotIn('(import "env" "mem"', text, row.name)
            self.assertIn("$__stack_pointer", text, row.name)
            self.assertIn('(export "__heap_base"', text, row.name)
        self.assertIn(benchmark.WAMR_THREADS_MEMORY,
                      benchmark.wamrThreadsText((benchmark.THREADS_SOURCES / "atomic-counter.wat").read_text()))
        with self.assertRaises(benchmark.Refused):
            benchmark.wamrThreadsText("(module (global i32 (i32.const 0)))")

    def test_plan_skips_with_a_reason_and_forms_the_protocol(self):
        with tempfile.TemporaryDirectory() as tree:
            plan = benchmark.threadsPlan(benchmark.THREADS_ROWS, benchmark.THREADS_COLUMNS, tree)
            self.assertEqual(len(plan), sum(len(column.rows) or len(benchmark.THREADS_ROWS)
                                            for column in benchmark.THREADS_COLUMNS))
            for cell in plan:
                self.assertTrue(cell["skipped"], cell)  # nothing is built in an empty tree
                self.assertIsNone(cell["command"])
            (pathlib.Path(tree) / "wasmtime-threads-runner").write_text("")
            plan = benchmark.threadsPlan(benchmark.THREADS_ROWS, benchmark.THREADS_COLUMNS, tree)
            cells = {(cell["row"], cell["column"]): cell for cell in plan}
            ring = cells[("spsc-ring", "wasmtime")]
            self.assertIsNone(ring["skipped"])
            self.assertEqual(ring["command"][-3:], ["2", "0", str(benchmark.THREADS_DEADLINE_MS)])
            counter = cells[("atomic-counter", "wasmtime")]
            self.assertEqual(counter["command"][0], "valgrind")
            pinned = benchmark.threadsPlan(benchmark.THREADS_ROWS, benchmark.THREADS_COLUMNS, tree, core=6)
            pinnedCells = {(cell["row"], cell["column"]): cell for cell in pinned}
            self.assertEqual(pinnedCells[("atomic-counter", "wasmtime")]["command"][:3], ["taskset", "-c", "6"])
            self.assertEqual(pinnedCells[("spsc-ring", "wasmtime")]["command"], ring["command"])
            self.assertTrue(cells[("atomic-counter", "wamr")]["skipped"])

    def test_plan_passes_each_columns_arguments_and_skips_another_hosts_columns(self):
        with tempfile.TemporaryDirectory() as tree:
            (pathlib.Path(tree) / "wasmtime-threads-runner").write_text("")
            (pathlib.Path(tree) / "benchmarks").mkdir()
            (pathlib.Path(tree) / "benchmarks" / "isoline-threads-runner").write_text("")
            for machine, arm64 in (("x86_64", False), ("aarch64", True)):
                plan = benchmark.threadsPlan(benchmark.THREADS_ROWS, benchmark.THREADS_COLUMNS, tree,
                                             machine=machine)
                cells = {(cell["row"], cell["column"]): cell for cell in plan}
                compiled = cells[("spsc-ring", "isoline-compiled")]
                self.assertEqual(compiled["command"][-1], "compiled")
                self.assertEqual(compiled["bar"], "wasmtime-explicit")
                self.assertEqual(cells[("spsc-ring", "wasmtime-explicit")]["command"][-1], "signals-based-traps=n")
                self.assertEqual(cells[("spsc-ring", "wasmtime")]["command"][-1], str(benchmark.THREADS_DEADLINE_MS))
                for name in ("isoline-compiled-llsc", "wasmtime-explicit-nolse"):
                    self.assertEqual(cells[("spsc-ring", name)]["skipped"] is None, arm64, (machine, name))
                if arm64:
                    self.assertEqual(cells[("spsc-ring", "wasmtime-explicit-nolse")]["command"][-2:],
                                     ["signals-based-traps=n", "cranelift.has_lse=false"])
                    counter = cells[("atomic-counter", "isoline-compiled-llsc")]["command"]
                    self.assertEqual(counter[0], "valgrind")
                    self.assertEqual(counter[-1], "compiled.llsc")

    def test_measurement_takes_the_median_time_and_callgrind_count(self):
        plan = [
            {"row": "spsc-ring", "column": "wasmtime", "metric": "wall-clock", "skipped": None,
             "command": ["runner", "m.wasm", "2", "0", "600000"]},
            {"row": "atomic-counter", "column": "wasmtime", "metric": "instructions", "skipped": None,
             "command": ["valgrind", "--callgrind-out-file={out}", "runner"]},
            {"row": "atomic-counter", "column": "wamr", "metric": "instructions", "skipped": "no runner",
             "command": None},
        ]
        times = iter([3_000, 1_000, 2_000])
        commands = []

        def execute(command):
            commands.append(command)
            return f"agent 0 ok 1 2 3 4 5\nmemory 1 9\ntime {next(times, 0)}\n"

        measured = benchmark.measureThreads(plan, 3, execute, lambda path: "summary: 12345\n")
        self.assertAlmostEqual(measured[0]["value"], 2e-6)
        self.assertEqual(measured[1]["value"], 12345)
        self.assertNotIn("value", measured[2])
        self.assertNotIn("{out}", " ".join(commands[-1]))

    def test_table_takes_the_start_from_counts_and_judges_each_bar_by_p4s_rule(self):
        def cell(row, column, metric, value, bar=None, standing="blocking"):
            return {"row": row, "column": column, "agents": 1, "metric": metric, "standing": standing, "bar": bar,
                    "skipped": None, "value": value}

        def plan(compiled, wasmtime, ring, ringBar):
            return [cell("start", "isoline-compiled", "instructions", 1_000, standing="start"),
                    cell("start", "wasmtime-explicit", "instructions", 5_000, standing="start"),
                    cell("atomic-counter", "isoline-compiled", "instructions", compiled, "wasmtime-explicit"),
                    cell("atomic-counter", "wasmtime-explicit", "instructions", wasmtime, standing="reference"),
                    cell("spsc-ring", "isoline-compiled", "wall-clock", ring, "wasmtime-explicit"),
                    cell("spsc-ring", "wasmtime-explicit", "wall-clock", ringBar, standing="reference"),
                    {key: value for key, value in cell("atomic-counter", "wamr", "instructions", None).items()
                     if key != "value"} | {"skipped": "no runner"}]

        def compiledOf(table, row):
            return next(entry for entry in table if entry["row"] == row and entry["column"] == "isoline-compiled")

        passes = [plan(2_900, 7_000, 0.90, 1.0), plan(2_900, 7_000, 0.92, 1.0)]
        table = {(entry["row"], entry["column"]): entry for entry in benchmark.threadsTable(passes)}
        self.assertNotIn(("start", "isoline-compiled"), table)
        self.assertNotIn(("atomic-counter", "wamr"), table)
        counter = table[("atomic-counter", "isoline-compiled")]
        self.assertEqual(counter["value"], 1_900)
        self.assertEqual(table[("atomic-counter", "wasmtime-explicit")]["value"], 2_000)
        self.assertAlmostEqual(counter["ratio"], 0.95)
        self.assertTrue(counter["met"])
        ring = table[("spsc-ring", "isoline-compiled")]
        self.assertAlmostEqual(ring["value"], 0.91)
        self.assertAlmostEqual(ring["barSpread"], 0.02 / 0.91)
        self.assertTrue(ring["met"])
        # A ratio of exactly 1.00 misses, and the spread counts against the measured runner, never for it.
        even = benchmark.threadsTable([plan(3_000, 7_000, 1.0, 1.0)])
        self.assertFalse(compiledOf(even, "atomic-counter")["met"])
        noisy = benchmark.threadsTable([plan(2_900, 7_000, 0.95, 1.0), plan(2_900, 7_000, 1.03, 1.0)])
        self.assertAlmostEqual(compiledOf(noisy, "spsc-ring")["ratio"], 0.99)
        self.assertFalse(compiledOf(noisy, "spsc-ring")["met"])
        with self.assertRaises(benchmark.Refused):
            benchmark.threadsTable([plan(3_000, 7_000, 1.0, 1.0)[2:]])

    def test_dry_run_runs_nothing(self):
        with tempfile.TemporaryDirectory() as tree, contextlib.redirect_stdout(io.StringIO()) as printed:
            self.assertEqual(benchmark.main(["threads", "--dry-run", "--tree", tree, "--rows", "spsc-ring"]), 0)
        # Every column but the spin columns, which measure the wait rows alone.
        self.assertEqual(len(printed.getvalue().splitlines()),
                         sum(1 for column in benchmark.THREADS_COLUMNS if not column.rows))
        self.assertIn("skipped", printed.getvalue())

    def test_columns_select_and_an_unknown_one_is_refused(self):
        with tempfile.TemporaryDirectory() as tree, contextlib.redirect_stdout(io.StringIO()) as printed:
            self.assertEqual(benchmark.main(["threads", "--dry-run", "--tree", tree, "--rows", "spsc-ring",
                                             "--columns", "isoline-compiled,wasmtime-explicit"]), 0)
        self.assertEqual(len(printed.getvalue().splitlines()), 2)
        with tempfile.TemporaryDirectory() as tree, contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(benchmark.main(["threads", "--dry-run", "--tree", tree, "--columns", "nothing"]), 1)


def aaOf(first, second):
    """The A/A spread of two medians."""
    return abs(first - second) / ((first + second) / 2)


class TablesTest(unittest.TestCase):
    """The tables the methodology page shows (`tables`): every row of the harness, each once."""

    def test_every_runner_listed(self):
        rows = benchmark.runnersMarkdown().splitlines()[2:]
        self.assertEqual([row.split("`")[1] for row in rows], [runner.name for runner in benchmark.RUNNERS])

    def test_every_bar_listed_with_its_limit(self):
        rows = benchmark.barsMarkdown().splitlines()[2:]
        self.assertEqual(len(rows), len(benchmark.ENGINE_BARS))
        for row, bar in zip(rows, benchmark.ENGINE_BARS):
            self.assertIn(f"| {bar.title} |", row)
            self.assertIn(f"| {bar.limit:.2f} |", row)

    def test_command_prints_a_table(self):
        output = io.StringIO()
        with contextlib.redirect_stdout(output):
            self.assertEqual(benchmark.main(["tables", "bars"]), 0)
        self.assertEqual(output.getvalue(), benchmark.barsMarkdown() + "\n")


if __name__ == "__main__":
    unittest.main()
