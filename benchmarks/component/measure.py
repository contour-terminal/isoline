#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Measures the extension benchmark: Isoline's component calls against Contour's hand-written codec (plan P11
Task 23, docs/design/component-model.md "Measured against Contour's codec").

It follows P4's benchmark discipline (scripts/benchmark.py on feature/fast-interpreter): every number is a
difference of two whole-process runs of isoline-component-benchmark, at n = W + N iterations of the phase and
at n = W, so that the process start, the component's load, the calls the phase follows and the phase's own
first W calls cancel out. What is measured is the steady state, the cost a session pays per call once it runs:
the first calls also pay for what is set up once, which a session pays once, not per call.

- Instructions, the primary result: callgrind's instruction count at W + N less the one at W, over N, per call.
  It is deterministic, so it holds on a machine other work shares. N and W are each phase's row of
  ExtensionBenchmark.hpp's Phases: 1 000 loads, updates and renders of 120 x 1 after 100 of each. The paths,
  phases and engines are its tables, which the binary prints with `--list`.
- Wall time, secondary: t(W + N) and t(W) in alternating pairs on one pinned core (the least busy one unless
  --core names one), the paths interleaved within each round; the median of the paired differences over N per
  call. Every series runs twice (A/A); a spread of 2 % or more says the core was not quiet, and the report says
  so. N is calibrated so that t(W + N) - t(W) takes about --target seconds.

Every run of a phase prints its checksum; the paths must agree on it, or the run is refused.

Usage: python3 -I benchmarks/component/measure.py run [--tree out/clang-release] [--runs 10] [--core N]
                                                      [--target 0.5] [--json out/component-benchmark.json]
                                                      [--benchmark extension|async]
       python3 -I benchmarks/component/measure.py report [--json out/component-benchmark.json]
                                                         [--doc docs/design/component-model.md]
       python3 -I benchmarks/component/measure.py check [--tree out/clang-release]
                                                        [--baseline benchmarks/component/baseline-instructions.json]

`check` pins the instructions per call of the baseline's cells (engine, phase, path): it measures each as `run`
does and fails when one moved by more than the baseline's tolerance either way, so that a change which costs
instructions on the typed path, or saves them unrecorded, is seen; and when a phase misses the baseline's bar,
typed over hand-written at most its limit, the merge bar with a margin that leaves the cycles to measure, not
to decide by noise. Both need an optimized build measured by callgrind: a tree not built Release, a cross
build and a machine without valgrind skip the check (exit status 77). The pinned counts are one processor's
code, by one compiler at one set of Release flags, as well: a Release tree for another processor (the pins
are CI's Linux arm64 lane's), of another compiler, or of other flags (clang-cet's -O2 with assertions), skips
only them, and still checks the bar.

`run --benchmark async` measures the async call benchmark instead (P12 D20, AsyncCallBenchmark.hpp): the
instructions per call of each scenario on each engine, as above (its scenarios must agree on the checksum), and
the async export's over the sync export's, called with callAsync() (flagged above 2) and with call() (the
same without the embedder's per-call bookkeeping); it reports and gates nothing, and writes
out/component-async-benchmark.json unless --json names another file. `report --json` of that file prints its table.

Beside the steady state, `run` and `check` report load's first call, (I(1) - I(0)) / 1 with no warm-up: what
a session's first load pays, the one-time set-up included, which the bar does not judge.
"""

import argparse
import json
import math
import os
import pathlib
import platform
import re
import shutil
import statistics
import subprocess
import sys
import time

HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parent.parent
GUEST = ROOT / "tests" / "component" / "extension" / "guest.wasm"
BINARY = "benchmarks/component/isoline-component-benchmark"
DEFAULT_TREE = ROOT / "out" / "clang-release"
DEFAULT_JSON = ROOT / "out" / "component-benchmark.json"
DEFAULT_DOC = ROOT / "docs" / "design" / "component-model.md"
DEFAULT_BASELINE = HERE / "baseline-instructions.json"
ASYNC_BINARY = "benchmarks/component/isoline-component-async-benchmark"
DEFAULT_ASYNC_JSON = ROOT / "out" / "component-async-benchmark.json"
# The exit status of a check that does not apply to the tree (CTest's SKIP_RETURN_CODE).
SKIPPED = 77
REPORT_BEGIN = "<!-- component-benchmark:begin -->"
REPORT_END = "<!-- component-benchmark:end -->"

# The path every ratio is over: Contour's codec.
BASELINE = "hand-written"
# The phase whose first call is reported beside the steady state, and its row (N, W): one call, no warm-up.
ONE_CALL_PHASE = "load"
ONE_CALL_ROW = (1, 0)
# The merge bar (owner's ruling, 2026-11-28): typed over hand-written at most this on every phase before P11
# merges. Task 23b's direct route (D7's rule) is what holds the typed path to it.
TYPED_LIMIT = 1.00
# The A/A spread a path's two medians may differ by before the report flags the core as not quiet.
AA_SPREAD_LIMIT = 0.02
# P12 D20: an async call to an async export that returns at once within 2x a sync call of the same signature,
# reported and flagged above it, not gated. Each row is a ratio: (scenario, the scenario it is divided by, the
# limit it is flagged above or None). The first is D20's, with the embedder's per-call bookkeeping of
# callAsync() in it; the second is the same export called with call(), the lift's cost without it, to tell
# the two apart: reported, never flagged.
ASYNC_RATIOS = (
    ("async-export-returns-at-once", "sync-export", 2.0),
    ("async-export-called-directly", "sync-export", None),
)
# What each wall-time series' t(W + N) - t(W) is calibrated to, in seconds; the calibration's probe grows until
# its difference reaches CALIBRATION_SECONDS.
TARGET_SECONDS = 0.5
CALIBRATION_SECONDS = 0.05


class Refused(Exception):
    """A run misbehaved: it failed, or the paths disagree on a checksum."""


def commandOf(tree, path, engine, phase, iterations):
    return [str(tree / BINARY), path, engine, phase, str(iterations), str(GUEST)]


def tablesOf(tree):
    """ExtensionBenchmark.hpp's tables, as the binary lists them: {"paths": [name], "phases": [(name, N, W)],
    "engines": [name]}, each in the report's order."""
    return tablesFrom(run([str(tree / BINARY), "--list"]))


def tablesFrom(listing):
    """tablesOf() of the binary's `--list` output."""
    tables = {"paths": [], "phases": [], "engines": []}
    for line in listing.splitlines():
        kind, name, *rest = line.split()
        if kind == "phase":
            tables["phases"].append((name, int(rest[0]), int(rest[1])))
        else:
            tables[f"{kind}s"].append(name)
    return tables


def checksumOf(output):
    """The checksum line of a run's output."""
    for line in output.splitlines():
        if line.startswith("checksum "):
            return line.split()[1]
    raise Refused(f"no checksum in {output!r}")


def run(command, prefix=()):
    """Runs a command; its stdout, or Refused with its stderr."""
    completed = subprocess.run([*prefix, *command], capture_output=True, text=True)
    if completed.returncode != 0:
        raise Refused(f"{' '.join(command)} failed: {completed.stderr.strip()}")
    return completed.stdout


# ---- the statistics (P4's) -------------------------------------------------------------------------------

def pairedDifferenceMedian(pairs):
    """The median of t(W + N) - t(W) over the (t(W + N), t(W)) pairs."""
    return statistics.median(timeN - time0 for timeN, time0 in pairs)


def aaSpread(first, second):
    """How far apart two medians of the same path are, relative to their mean."""
    mean = (first + second) / 2
    return abs(first - second) / mean if mean > 0 else 0.0


def iterationsFor(perIteration, target):
    """The N whose time per iteration perIteration (seconds) reaches target: at least 1."""
    return max(1, math.ceil(round(target / perIteration, 9)))


# ---- callgrind -------------------------------------------------------------------------------------------

def callgrindInstructions(output):
    """The instruction count of a callgrind output file's summary line."""
    for line in output.splitlines():
        if line.startswith("summary:") or line.startswith("totals:"):
            return int(line.split()[1])
    raise Refused("callgrind wrote no summary line")


def countedRuns(iterations, warmup):
    """The two runs a per-call count is the difference of: (W + N, W), the warm-up in both."""
    return warmup + iterations, warmup


def perCallInstructions(atMore, atFewer, iterations, warmup):
    """The instructions of one call: a run at W + N less one at W, over N."""
    more, fewer = countedRuns(iterations, warmup)
    if atMore < atFewer:
        raise Refused(f"the run at {more} counted fewer instructions ({atMore}) than the one at {fewer} ({atFewer})")
    return (atMore - atFewer) / iterations


def countedInstructions(commandAt, row, label, scratch):
    """The instructions per call of the runs commandAt(n) makes, at the row (N, W)'s W + N and W, and the checksum
    of its run at W + N; label names their callgrind files in scratch."""
    iterations, warmup = row
    totals = {}
    checksum = None
    more, fewer = countedRuns(iterations, warmup)
    for n in (more, fewer):
        out = scratch / f"{label}.{n}.callgrind"
        output = run(commandAt(n), ("valgrind", "--tool=callgrind", f"--callgrind-out-file={out}"))
        totals[n] = callgrindInstructions(out.read_text())
        if n == more:
            checksum = checksumOf(output)
    return perCallInstructions(totals[more], totals[fewer], iterations, warmup), checksum


def cellInstructions(tree, engine, phase, row, path, scratch):
    """The instructions per call of one cell, its phase's row (N, W), and the checksum of its run at W + N."""
    return countedInstructions(lambda n: commandOf(tree, path, engine, phase, n), row, f"{engine}.{phase}.{path}",
                               scratch)


def measureCells(tree, tables, cells, scratch):
    """{engine: {phase: {path: instructions per call}}} for cells, of the same shape, refusing a phase the paths
    disagree on."""
    rowOf = {name: (iterations, warmup) for name, iterations, warmup in tables["phases"]}
    counts = {}
    for engine, phases in cells.items():
        for phase, paths in phases.items():
            checksums = {}
            for path in paths:
                count, checksums[path] = cellInstructions(tree, engine, phase, rowOf[phase], path, scratch)
                counts.setdefault(engine, {}).setdefault(phase, {})[path] = count
                print(f"instructions {engine} {phase} {path}: {count:.0f} per call", flush=True)
            if len(set(checksums.values())) > 1:
                raise Refused(f"the paths disagree on {phase}'s checksum: {checksums}")
    return counts


def oneCallInstructions(tree, engine, paths, scratch):
    """{path: instructions} of ONE_CALL_PHASE's first call on engine, refusing a phase the paths disagree on."""
    counts = {}
    checksums = {}
    for path in paths:
        counts[path], checksums[path] = cellInstructions(tree, engine, ONE_CALL_PHASE, ONE_CALL_ROW, path, scratch)
    if len(set(checksums.values())) > 1:
        raise Refused(f"the paths disagree on {ONE_CALL_PHASE}'s first call's checksum: {checksums}")
    return counts


def oneCallLine(engine, counts):
    """The report's line on ONE_CALL_PHASE's first call on engine: typed over hand-written, not judged."""
    return (f"{ONE_CALL_PHASE}'s first call on {engine} (I(1) − I(0), the one-time set-up included, not judged by "
            f"the bar): typed {counts['typed']:,.0f}, hand-written {counts[BASELINE]:,.0f}, "
            f"typed / hand-written {ratio(counts, 'typed'):.3f}.")


def measureInstructions(tree, tables, scratch):
    """{engine: {phase: {path: instructions per call}}} for every cell of the tables."""
    cells = {engine: {phase: tables["paths"] for phase, *_ in tables["phases"]} for engine in tables["engines"]}
    return measureCells(tree, tables, cells, scratch)


# ---- the async call benchmark (P12 D20) -------------------------------------------------------------------

def asyncCommandOf(tree, scenario, engine, iterations):
    return [str(tree / ASYNC_BINARY), scenario, engine, str(iterations)]


def asyncTablesFrom(listing):
    """AsyncCallBenchmark.hpp's tables, as isoline-component-async-benchmark's `--list` prints them:
    {"scenarios": [(name, N, W)], "engines": [name]}, each in the report's order."""
    tables = {"scenarios": [], "engines": []}
    for line in listing.splitlines():
        kind, name, *rest = line.split()
        if kind == "scenario":
            tables["scenarios"].append((name, int(rest[0]), int(rest[1])))
        else:
            tables["engines"].append(name)
    return tables


def measureAsync(tree, tables, scratch):
    """{engine: {scenario: instructions per call}} for every cell of the tables, refusing an engine whose
    scenarios disagree on the checksum: each call returns the same value, whatever its shape."""
    counts = {}
    for engine in tables["engines"]:
        checksums = {}
        for scenario, iterations, warmup in tables["scenarios"]:
            def commandAt(n, scenario=scenario):
                return asyncCommandOf(tree, scenario, engine, n)
            count, checksums[scenario] = countedInstructions(commandAt, (iterations, warmup),
                                                             f"async.{engine}.{scenario}", scratch)
            counts.setdefault(engine, {})[scenario] = count
            print(f"instructions {engine} {scenario}: {count:.0f} per call", flush=True)
        if len(set(checksums.values())) > 1:
            raise Refused(f"the scenarios disagree on {engine}'s checksum: {checksums}")
    return counts


def asyncRatios(counts):
    """ASYNC_RATIOS' quotients of one engine's {scenario: instructions per call}, in their order."""
    return [counts[scenario] / counts[over] if counts[over] > 0 else float("inf")
            for scenario, over, _ in ASYNC_RATIOS]


def asyncReportMarkdown(result):
    """The async report: instructions per call of every scenario on every engine, and ASYNC_RATIOS' quotients,
    flagged above their limits. It reports, and judges nothing (D20)."""
    scenarios = [name for name, *_ in result["tables"]["scenarios"]]
    iterations, warmup = result["tables"]["scenarios"][0][1:]
    lines = [f"Measured on {result['machine']} with {result['tree']}, callgrind {result['valgrind']}.", ""]
    lines += ["| engine | " + " | ".join(scenarios) + " | " + " | ".join(f"{name} / {over}" for name, over, _ in
                                                                         ASYNC_RATIOS) + " |",
              "|---|" + "---:|" * (len(scenarios) + len(ASYNC_RATIOS))]
    for engine, counts in result["instructions"].items():
        cells = " | ".join(f"{counts[name]:,.0f}" for name in scenarios)
        quotients = " | ".join(f"{quotient:.2f}" + (f" (above {limit:.1f})" if limit and quotient > limit else "")
                               for quotient, (_, _, limit) in zip(asyncRatios(counts), ASYNC_RATIOS))
        lines.append(f"| {engine} | {cells} | {quotients} |")
    scenario, over, limit = ASYNC_RATIOS[0]
    lines += ["", f"Instructions per call (callgrind, W + N calls less W, over N; N = {iterations:,}, "
              f"W = {warmup:,}). D20 wants {scenario} within {limit:.0f}x {over}: reported, not gated. "
              f"{ASYNC_RATIOS[1][0]} is the same export without callAsync()'s bookkeeping."]
    return "\n".join(lines) + "\n"


def runAsync(arguments):
    tree = pathlib.Path(arguments.tree).resolve()
    scratch = ROOT / "out" / "component-benchmark-callgrind"
    scratch.mkdir(parents=True, exist_ok=True)
    tables = asyncTablesFrom(run([str(tree / ASYNC_BINARY), "--list"]))
    instructions = measureAsync(tree, tables, scratch)
    valgrind = subprocess.run(["valgrind", "--version"], capture_output=True, text=True).stdout.strip()
    result = {"machine": f"{platform.machine()} {platform.processor() or platform.system()}",
              "tree": tree.name, "valgrind": valgrind, "tables": tables, "instructions": instructions}
    pathlib.Path(arguments.json or DEFAULT_ASYNC_JSON).write_text(json.dumps(result, indent=2) + "\n")
    print(asyncReportMarkdown(result))
    return 0


# ---- the pinned counts -----------------------------------------------------------------------------------

def compilerOf(tree):
    """The tree's C++ compiler as the baseline names it, "<CMake compiler id> <major version>"."""
    for found in sorted((tree / "CMakeFiles").glob("*/CMakeCXXCompiler.cmake")):
        text = found.read_text()
        named = re.search(r'set\(CMAKE_CXX_COMPILER_ID "([^"]*)"\)', text)
        version = re.search(r'set\(CMAKE_CXX_COMPILER_VERSION "(\d+)', text)
        if named and version:
            return f"{named.group(1)} {version.group(1)}"
    raise Refused(f"{tree} names no C++ compiler (CMakeFiles/*/CMakeCXXCompiler.cmake)")


def crossCompiled(tree):
    """Whether the tree is a cross build (CMakeFiles/*/CMakeSystem.cmake), whose binaries do not run here."""
    for found in sorted((tree / "CMakeFiles").glob("*/CMakeSystem.cmake")):
        if re.search(r'set\(CMAKE_CROSSCOMPILING "TRUE"\)', found.read_text()):
            return True
    return False


def architectureOf(tree):
    """The processor the tree builds for (CMakeFiles/*/CMakeSystem.cmake's CMAKE_SYSTEM_PROCESSOR), as the baseline
    names it: `x86_64`, `aarch64`."""
    for found in sorted((tree / "CMakeFiles").glob("*/CMakeSystem.cmake")):
        named = re.search(r'set\(CMAKE_SYSTEM_PROCESSOR "([^"]*)"\)', found.read_text())
        if named:
            return named.group(1)
    raise Refused(f"{tree} names no processor (CMakeFiles/*/CMakeSystem.cmake)")


def buildTypeOf(tree):
    """The tree's CMAKE_BUILD_TYPE, empty for none."""
    cache = (tree / "CMakeCache.txt").read_text()
    typed = re.search(r"^CMAKE_BUILD_TYPE:\w+=(.*)$", cache, re.M)
    return typed.group(1).strip() if typed else ""


def skipReason(buildType, valgrind, cross=False):
    """Why the check does not apply to a tree at all, or None when it does."""
    if valgrind is None:
        return "no valgrind"
    if cross:
        return "the tree is a cross build"
    if buildType != "Release":
        return f"the tree is built {buildType or 'without a build type'}, the counts are a Release build's"
    return None


def releaseFlagsOf(tree):
    """The tree's CMAKE_CXX_FLAGS_RELEASE, whitespace collapsed; empty for none."""
    cache = (tree / "CMakeCache.txt").read_text()
    flags = re.search(r"^CMAKE_CXX_FLAGS_RELEASE:\w+=(.*)$", cache, re.M)
    return " ".join(flags.group(1).split()) if flags else ""


# What a baseline file names: a --baseline file from before one of them is refused, not a KeyError.
BASELINE_KEYS = ("architecture", "compiler", "releaseFlags", "tolerance", "bar", "instructions")


def requireKeys(baseline):
    """Refused unless the baseline names every BASELINE_KEYS key."""
    for key in BASELINE_KEYS:
        if key not in baseline:
            raise Refused(f"the baseline names no {key}: add it, or regenerate the file")


def pinsSkipReason(baseline, compiler, releaseFlags, architecture):
    """Why the pinned counts do not apply to a tree the check runs on, or None when they do: the bar still does.
    The counts are one compiler's under one set of Release flags (clang-cet's -O2 with assertions is not it), for
    one processor: callgrind counts the instructions the compiler chose for it, which another processor's code
    does not match (CI's Linux arm64 lane, the one with valgrind, measures them)."""
    requireKeys(baseline)
    if architecture != baseline["architecture"]:
        return f"the tree is built for {architecture}, the counts are {baseline['architecture']}'s"
    if compiler != baseline["compiler"]:
        return f"the tree's compiler is {compiler}, the counts are {baseline['compiler']}'s"
    if releaseFlags != baseline["releaseFlags"]:
        return f"the tree's Release flags are '{releaseFlags}', the counts are '{baseline['releaseFlags']}''s"
    return None


def movedCells(baseline, measured):
    """The cells whose count moved by more than the baseline's tolerance either way:
    [(engine, phase, path, pinned, measured)]."""
    tolerance = baseline["tolerance"]
    moved = []
    for engine, phases in baseline["instructions"].items():
        for phase, paths in phases.items():
            for path, pinned in paths.items():
                count = measured[engine][phase][path]
                if abs(count - pinned) > tolerance * pinned:
                    moved.append((engine, phase, path, pinned, count))
    return moved


# ---- wall time -------------------------------------------------------------------------------------------

def busyTimes():
    """{cpu: busy jiffies} from /proc/stat."""
    times = {}
    for line in pathlib.Path("/proc/stat").read_text().splitlines():
        fields = line.split()
        if fields[0].startswith("cpu") and fields[0] != "cpu":
            values = [int(value) for value in fields[1:]]
            times[int(fields[0][3:])] = sum(values) - values[3] - values[4]
    return times


def idlestCore(seconds=2.0):
    """The core that was least busy over the next seconds, core 0 aside."""
    before = busyTimes()
    time.sleep(seconds)
    after = busyTimes()
    allowed = os.sched_getaffinity(0)
    candidates = [cpu for cpu in after if cpu != 0 and cpu in allowed]
    return min(candidates, key=lambda cpu: after[cpu] - before.get(cpu, 0))


def timed(command, core):
    """The seconds one pinned run takes, and its output."""
    start = time.perf_counter()
    output = run(command, ("taskset", "-c", str(core)))
    return time.perf_counter() - start, output


def calibrate(tree, path, engine, phase, warmup, core, target):
    """The N whose t(W + N) - t(W) takes about target seconds."""
    time0 = min(timed(commandOf(tree, path, engine, phase, warmup), core)[0] for _ in range(3))
    probe = 16
    while True:
        elapsed = timed(commandOf(tree, path, engine, phase, warmup + probe), core)[0] - time0
        if elapsed >= CALIBRATION_SECONDS:
            return iterationsFor(elapsed / probe, target)
        probe *= 4


def series(tree, tables, engine, phase, warmup, counts, core, runs):
    """{path: [(t(W + N), t(W))]}: runs rounds, the paths interleaved within each, the two runs alternating."""
    pairs = {path: [] for path in tables["paths"]}
    for index in range(runs):
        for path in tables["paths"]:
            more, fewer = countedRuns(counts[path], warmup)
            # Alternately the longer run first and the shorter, so that neither always runs on a core the other
            # warmed.
            order = (more, fewer) if index % 2 == 0 else (fewer, more)
            elapsed = {n: timed(commandOf(tree, path, engine, phase, n), core)[0] for n in order}
            pairs[path].append((elapsed[more], elapsed[fewer]))
    return pairs


def measureTimes(tree, tables, core, runs, target):
    """{engine: {phase: {path: {per_call, iterations, aa_spread}}}}."""
    times = {}
    for engine in tables["engines"]:
        for phase, _, warmup in tables["phases"]:
            counts = {path: calibrate(tree, path, engine, phase, warmup, core, target) for path in tables["paths"]}
            first = series(tree, tables, engine, phase, warmup, counts, core, runs)
            second = series(tree, tables, engine, phase, warmup, counts, core, runs)
            for path in tables["paths"]:
                median = pairedDifferenceMedian(first[path])
                repeat = pairedDifferenceMedian(second[path])
                row = {"iterations": counts[path], "per_call": median / counts[path],
                       "aa_spread": aaSpread(median, repeat)}
                times.setdefault(engine, {}).setdefault(phase, {})[path] = row
                print(f"time {engine} {phase} {path}: {row['per_call'] * 1e6:.2f} us per call "
                      f"(N={counts[path]}, A/A {row['aa_spread'] * 100:.2f} %)", flush=True)
    return times


# ---- the report ------------------------------------------------------------------------------------------

def ratio(values, path):
    return values[path] / values[BASELINE] if values[BASELINE] > 0 else float("inf")


def reportMarkdown(result):
    """The report's tables: instructions per call and their ratios over the hand-written codec, wall time per
    call with its A/A spread, and the merge bar's verdict."""
    paths = result["tables"]["paths"]
    phases = result["tables"]["phases"]
    lines = [f"Measured on {result['machine']} with {result['tree']}, callgrind {result['valgrind']}; wall time "
             f"pinned to core {result['core']}, {result['runs']} pairs per series, twice (A/A).", ""]
    lines += ["| engine | phase | N | " + " | ".join(paths) + " | dynamic / hand-written | typed / hand-written |",
              "|---|---|---:|" + "---:|" * len(paths) + "---:|---:|"]
    for engine, measured in result["instructions"].items():
        for phase, iterations, *_ in phases:
            values = measured[phase]
            cells = " | ".join(f"{values[path]:,.0f}" for path in paths)
            lines.append(f"| {engine} | {phase} | {iterations:,} | {cells} | {ratio(values, 'dynamic'):.2f} | "
                         f"{ratio(values, 'typed'):.2f} |")
    lines += ["", "Instructions per call (callgrind, W + N calls less W, over N; W the phase's warm-up).", ""]
    lines += ["| engine | phase | " + " | ".join(paths) + " | worst A/A |", "|---|---|" + "---:|" * len(paths) + "---:|"]
    for engine, measured in result["times"].items():
        for phase, *_ in phases:
            rows = measured[phase]
            cells = " | ".join(f"{rows[path]['per_call'] * 1e6:.2f} µs" for path in paths)
            worst = max(row["aa_spread"] for row in rows.values())
            flag = "" if worst < AA_SPREAD_LIMIT else " (not quiet)"
            lines.append(f"| {engine} | {phase} | {cells} | {worst * 100:.2f} %{flag} |")
    lines += ["", "Wall time per call (median of t(W + N) − t(W) over N, N calibrated per path).", ""]
    for engine, measured in result["instructions"].items():
        above = [f"{phase} {ratio(measured[phase], 'typed'):.3f}" for phase, *_ in phases
                 if ratio(measured[phase], "typed") > TYPED_LIMIT]
        verdict = ("every phase within it" if not above
                   else "above it: " + ", ".join(above) + " (the causes are named below the block)")
        # Instructions alone: cycles are measured apart, across layouts, and judged in the doc's "The merge
        # bar" section, so this line never reads as the whole bar met.
        lines.append(f"The merge bar on {engine}, in instructions: typed / hand-written at most "
                     f"{TYPED_LIMIT:.2f}; {verdict}. Cycles are judged apart (The merge bar, below).")
    for engine, counts in result.get("one_call", {}).items():
        lines += ["", oneCallLine(engine, counts)]
    return "\n".join(lines) + "\n"


def writeReport(doc, markdown):
    """Replaces the block between REPORT_BEGIN and REPORT_END in doc with markdown."""
    text = doc.read_text()
    begin = text.index(REPORT_BEGIN) + len(REPORT_BEGIN)
    end = text.index(REPORT_END)
    doc.write_text(text[:begin] + "\n" + markdown + text[end:])


def runExtension(arguments):
    tree = pathlib.Path(arguments.tree).resolve()
    scratch = ROOT / "out" / "component-benchmark-callgrind"
    scratch.mkdir(parents=True, exist_ok=True)
    tables = tablesOf(tree)
    instructions = measureInstructions(tree, tables, scratch)
    oneCall = {engine: oneCallInstructions(tree, engine, tables["paths"], scratch) for engine in tables["engines"]}
    core = arguments.core if arguments.core is not None else idlestCore()
    print(f"wall time pinned to core {core}", flush=True)
    times = measureTimes(tree, tables, core, arguments.runs, arguments.target)
    valgrind = subprocess.run(["valgrind", "--version"], capture_output=True, text=True).stdout.strip()
    result = {"machine": f"{platform.machine()} {platform.processor() or platform.system()}",
              "tree": tree.name, "valgrind": valgrind, "core": core, "runs": arguments.runs, "tables": tables,
              "instructions": instructions, "one_call": oneCall, "times": times}
    pathlib.Path(arguments.json or DEFAULT_JSON).write_text(json.dumps(result, indent=2) + "\n")
    print(reportMarkdown(result))
    return 0


# What `run --benchmark` runs, by name: the extension benchmark (the default) or the async call benchmark.
BENCHMARKS = {"extension": runExtension, "async": runAsync}


def commandRun(arguments):
    return BENCHMARKS[arguments.benchmark](arguments)


def commandReport(arguments):
    result = json.loads(pathlib.Path(arguments.json).read_text())
    isAsync = "scenarios" in result["tables"]
    if isAsync and arguments.doc:
        raise Refused("the doc's block is the extension benchmark's table: the async benchmark's json "
                      "is not written into it")
    markdown = asyncReportMarkdown(result) if isAsync else reportMarkdown(result)
    if arguments.doc:
        writeReport(pathlib.Path(arguments.doc), markdown)
    print(markdown)
    return 0


def barFindings(baseline, measured):
    """The cells that miss the baseline's bar, its path over the path it is measured against at most its limit:
    [(engine, phase, ratio)], for every engine and phase that pins both paths."""
    bar = baseline["bar"]
    found = []
    for engine, phases in baseline["instructions"].items():
        for phase, paths in phases.items():
            if bar["path"] in paths and bar["over"] in paths:
                counts = measured[engine][phase]
                quotient = counts[bar["path"]] / counts[bar["over"]]
                if quotient > bar["limit"]:
                    found.append((engine, phase, quotient))
    return found


def commandCheck(arguments):
    tree = pathlib.Path(arguments.tree).resolve()
    baseline = json.loads(pathlib.Path(arguments.baseline).read_text())
    requireKeys(baseline)
    reason = skipReason(buildTypeOf(tree), shutil.which("valgrind"), crossCompiled(tree))
    if reason:
        print(f"measure.py check: skipped: {reason}")
        return SKIPPED
    scratch = tree / "component-benchmark-callgrind"
    scratch.mkdir(parents=True, exist_ok=True)
    measured = measureCells(tree, tablesOf(tree), baseline["instructions"], scratch)
    pinsReason = pinsSkipReason(baseline, compilerOf(tree), releaseFlagsOf(tree), architectureOf(tree))
    if pinsReason:
        print(f"measure.py check: pinned counts skipped: {pinsReason}; the bar is checked")
    moved = [] if pinsReason else movedCells(baseline, measured)
    for engine, phase, path, pinned, count in moved:
        print(f"measure.py check: {engine} {phase} {path}: {count:.1f} instructions per call, pinned at {pinned} "
              f"(± {baseline['tolerance'] * 100:.1f} %): update {arguments.baseline} with the cause", file=sys.stderr)
    missed = barFindings(baseline, measured)
    bar = baseline["bar"]
    for engine, phase, quotient in missed:
        print(f"measure.py check: {engine} {phase}: {bar['path']} / {bar['over']} {quotient:.4f}, above the bar's "
              f"{bar['limit']:.2f}", file=sys.stderr)
    for engine, phases in baseline["instructions"].items():
        paths = phases.get(ONE_CALL_PHASE, {})
        if "typed" in paths and BASELINE in paths:
            print(f"measure.py check: {oneCallLine(engine, oneCallInstructions(tree, engine, list(paths), scratch))}")
    return 1 if moved or missed else 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    commands = parser.add_subparsers(dest="command", required=True)
    runParser = commands.add_parser("run")
    runParser.add_argument("--tree", default=str(DEFAULT_TREE))
    runParser.add_argument("--runs", type=int, default=10)
    runParser.add_argument("--core", type=int)
    runParser.add_argument("--target", type=float, default=TARGET_SECONDS)
    runParser.add_argument("--benchmark", choices=list(BENCHMARKS), default="extension")
    runParser.add_argument("--json")
    reportParser = commands.add_parser("report")
    reportParser.add_argument("--json", default=str(DEFAULT_JSON))
    reportParser.add_argument("--doc", nargs="?", const=str(DEFAULT_DOC))
    checkParser = commands.add_parser("check")
    checkParser.add_argument("--tree", default=str(DEFAULT_TREE))
    checkParser.add_argument("--baseline", default=str(DEFAULT_BASELINE))
    arguments = parser.parse_args(argv)
    try:
        return {"run": commandRun, "report": commandReport, "check": commandCheck}[arguments.command](arguments)
    except Refused as refusal:
        print(f"measure.py: {refusal}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
