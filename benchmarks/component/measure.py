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
                                                      [--benchmark extension|async|context-slots]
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

`run --benchmark context-slots` measures what a component pays for the C stack pointer that wasi-sdk 34 keeps in
context slot 0 (issue #576, context-slots/README.md): five loops of a committed wasm32-wasip3 guest, run by the
tree's `isoline`, against the same loops as a core module and against the pinned Wasmtime. Times and counts are per
loop iteration, taken as above. The runners' checksums are compared at one count they share, the instruction count's
W + N, as each runner's timed runs have an N of their own. A runner whose program is absent skips its rows, a machine
without valgrind counts no instructions, and one without taskset (macOS) times unpinned: each says so. A run reports
the bars (CONTEXT_SLOT_BARS) and enforces none. It writes out/component-context-slots-benchmark.json unless --json
names another file.

`check` counts the same rows' instructions and holds every bar by them, as a time is no check's to judge on a shared
machine: `sin` and `malloc` at most 1.10 times the core module's, `get` and `getset` no more than Wasmtime's (without
Wasmtime it says that these two are not judged). A bar is enforced on the processors its row names, and reported on
the others: `getset` on arm64 alone, as x86-64's Wasmtime folds its access into one instruction. And it holds the
counts the baseline pins under contextSlots.instructions for the tree's processor, to within the tolerance or
CONTEXT_SLOT_PIN_SLACK: the loops run generated code alone, so neither the compiler nor its flags move them. For a
processor without pins it prints the measured counts as the JSON to pin.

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
import typing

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
CONTEXT_SLOTS = HERE / "context-slots"
ISOLINE_CLI = "src/isoline/cli/isoline"
DEFAULT_CONTEXT_SLOTS_JSON = ROOT / "out" / "component-context-slots-benchmark.json"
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
    """How far apart two medians of the same path are, relative to their mean: infinitely, where that is no time."""
    mean = (first + second) / 2
    return abs(first - second) / mean if mean > 0 else math.inf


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


def countedInstructions(commandAt, row, label, scratch, options=(), readChecksum=checksumOf):
    """The instructions per call of the runs commandAt(n) makes, at the row (N, W)'s W + N and W, and the checksum
    of its run at W + N, as readChecksum reads it from the output; label names their callgrind files in scratch,
    options are callgrind's further ones."""
    iterations, warmup = row
    totals = {}
    checksum = None
    more, fewer = countedRuns(iterations, warmup)
    for n in (more, fewer):
        out = scratch / f"{label}.{n}.callgrind"
        output = run(commandAt(n), ("valgrind", "--tool=callgrind", *options, f"--callgrind-out-file={out}"))
        totals[n] = callgrindInstructions(out.read_text())
        if n == more:
            checksum = readChecksum(output)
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
BASELINE_KEYS = ("architecture", "compiler", "releaseFlags", "tolerance", "bar", "instructions", "contextSlots")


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


def loadAverage():
    """The system's load average over the last minute, None where Python has none to give, as on Windows."""
    average = getattr(os, "getloadavg", None)
    return average()[0] if average else None


def idlestCore(seconds=2.0):
    """The core that was least busy over the next seconds, core 0 aside."""
    before = busyTimes()
    time.sleep(seconds)
    after = busyTimes()
    allowed = os.sched_getaffinity(0)
    candidates = [cpu for cpu in after if cpu != 0 and cpu in allowed]
    return min(candidates, key=lambda cpu: after[cpu] - before.get(cpu, 0))


def timed(command, core):
    """The seconds one run takes, pinned to core unless that is None, and its output."""
    prefix = () if core is None else ("taskset", "-c", str(core))
    start = time.perf_counter()
    output = run(command, prefix)
    return time.perf_counter() - start, output


def calibrate(commandAt, warmup, core, target, most=math.inf):
    """The N whose t(W + N) - t(W), of the runs commandAt(n) makes, takes about target seconds, or the one whose W + N
    is most, the largest n a run takes, where that is fewer."""
    def fastest(n, runs):
        return min(timed(commandAt(n), core)[0] for _ in range(runs))

    limit = most - warmup
    time0 = fastest(warmup, 3)
    probe = min(16, limit)
    while True:
        elapsed = fastest(warmup + probe, 1) - time0
        if elapsed >= CALIBRATION_SECONDS:
            # Again, as one run that a busy machine stalled would pass for a slow loop and give a far too small N.
            elapsed = min(elapsed, fastest(warmup + probe, 2) - time0)
        if elapsed >= CALIBRATION_SECONDS:
            return min(iterationsFor(elapsed / probe, target), limit)
        if probe == limit:
            return limit
        probe = min(probe * 4, limit)


def series(commandsAt, warmup, counts, core, runs):
    """{name: [(t(W + N), t(W))]} of commandsAt's {name: commandAt}: runs rounds, the names interleaved within each,
    the two runs alternating."""
    pairs = {name: [] for name in commandsAt}
    for index in range(runs):
        for name, commandAt in commandsAt.items():
            more, fewer = countedRuns(counts[name], warmup)
            # Alternately the longer run first and the shorter, so that neither always runs on a core the other
            # warmed.
            order = (more, fewer) if index % 2 == 0 else (fewer, more)
            elapsed = {n: timed(commandAt(n), core)[0] for n in order}
            pairs[name].append((elapsed[more], elapsed[fewer]))
    return pairs


def timeRows(commandsAt, warmup, core, runs, target, most=math.inf):
    """{name: {per_call, iterations, aa_spread}} of commandsAt's {name: commandAt}, timed against each other, no run at
    more than most iterations."""
    counts = {name: calibrate(commandAt, warmup, core, target, most) for name, commandAt in commandsAt.items()}
    first = series(commandsAt, warmup, counts, core, runs)
    second = series(commandsAt, warmup, counts, core, runs)
    rows = {}
    for name in commandsAt:
        median = pairedDifferenceMedian(first[name])
        repeat = pairedDifferenceMedian(second[name])
        rows[name] = {"iterations": counts[name], "per_call": median / counts[name],
                      "aa_spread": aaSpread(median, repeat)}
    return rows


def measureTimes(tree, tables, core, runs, target):
    """{engine: {phase: {path: {per_call, iterations, aa_spread}}}}."""
    times = {}
    for engine in tables["engines"]:
        for phase, _, warmup in tables["phases"]:
            commandsAt = {path: lambda n, path=path: commandOf(tree, path, engine, phase, n)
                          for path in tables["paths"]}
            rows = timeRows(commandsAt, warmup, core, runs, target)
            times.setdefault(engine, {})[phase] = rows
            for path, row in rows.items():
                print(f"time {engine} {phase} {path}: {row['per_call'] * 1e6:.2f} us per call "
                      f"(N={row['iterations']}, A/A {row['aa_spread'] * 100:.2f} %)", flush=True)
    return times


# ---- the context-slots benchmark (issue #576) -------------------------------------------------------------

class ContextSlotRunner(typing.NamedTuple):
    """One way to run a phase's loop: the program (a contextSlotPrograms() key), its options, the guest and the
    arguments after it, templates of {phase} and {n}. A counted run adds countedOptions to the program's own and
    callgrindOptions to callgrind's."""
    name: str
    program: str
    options: tuple
    guest: str
    arguments: tuple
    countedOptions: tuple = ()
    callgrindOptions: tuple = ()


# Every engine checks bounds explicitly, without guard pages, as each loop's code is then alike. Wasmtime under
# callgrind as scripts/benchmark.py counts it: its compiler on the calling thread (a pool's idle threads spin), its
# code checked as it is written.
ISOLINE_OPTIONS = ("run", "--no-cache", "--bounds", "explicit")
CONTEXT_SLOT_RUNNERS = (
    ContextSlotRunner("isoline-component", "isoline", ISOLINE_OPTIONS, "component.wasm", ("{phase}", "{n}")),
    ContextSlotRunner("isoline-core", "isoline", ISOLINE_OPTIONS, "core.wasm", ("--invoke", "loop_{phase}", "{n}")),
    ContextSlotRunner("wasmtime-component", "wasmtime",
                      ("run", "-W", "component-model-async=y,timeout=86400s", "-S", "p3=y",
                       "-O", "memory-reservation=0", "-O", "memory-guard-size=0"),
                      "component.wasm", ("{phase}", "{n}"),
                      countedOptions=("-C", "parallel-compilation=n"),
                      callgrindOptions=("--smc-check=all-non-file",)),
)
# (phase, N, W, the guests that have its loop). N is the instruction count's; the wall times calibrate their own. W
# passes the first 7 069 iterations of sin's loop, whose small arguments take libm's shorter paths.
EVERY_GUEST = ("component.wasm", "core.wasm")
CONTEXT_SLOT_PHASES = (
    ("get", 50_000, 10_000, ("component.wasm",)),
    ("getset", 50_000, 10_000, ("component.wasm",)),
    ("sqrt", 50_000, 10_000, EVERY_GUEST),
    ("sin", 50_000, 10_000, EVERY_GUEST),
    ("malloc", 50_000, 10_000, EVERY_GUEST),
)
# The most iterations a run takes: the loops count in an int, and `isoline run --invoke` wraps a larger number to a
# negative one, whose loop runs no iteration and still succeeds.
CONTEXT_SLOT_MOST = 2**31 - 1
# The processors a bar may be enforced on and the baseline may pin counts for, as architectureOf() names Linux's: those
# with a code generator.
CONTEXT_SLOT_PROCESSORS = ("aarch64", "x86_64")
# The runner every bar judges.
CONTEXT_SLOT_JUDGED = "isoline-component"


class ContextSlotBar(typing.NamedTuple):
    """A phase's bar: CONTEXT_SLOT_JUDGED's time is at most limit times the runner over's; where ties, limit plus the
    larger of the two rows' A/A spreads, and its instructions are no more than over's. `check` judges instructions
    alone: no more than over's where ties, else at most limit times over's; it fails above that on the processors
    enforcedOn names, and reports the bar on any other."""
    phase: str
    over: str
    limit: float
    ties: bool
    enforcedOn: tuple


# The bars ("Measuring" of docs/superpowers/specs/2026-12-29-context-slot-intrinsics-design.md, "Bars" of
# 2026-12-30-back-edge-poll-design.md): a bare access ties with Wasmtime's, and a libc call that keeps a stack frame
# comes within 10 % of the core module's. sqrt, which keeps none, is the control. A tie, as the loop around the access
# polls in as many instructions as Wasmtime's does, and takes the same time: two equal times differ by the
# measurement's spread, either way. That is arm64's. On x86-64 getset takes 9 instructions against Wasmtime's 7, which
# makes the read, the change and the write one xor of memory; get takes 8 in both. Isoline has no such fold: in what
# wasi-sdk generates, the new stack pointer is kept in a local as well, so only this loop would gain.
CONTEXT_SLOT_BARS = (
    ContextSlotBar("get", "wasmtime-component", 1.00, True, CONTEXT_SLOT_PROCESSORS),
    ContextSlotBar("getset", "wasmtime-component", 1.00, True, ("aarch64",)),
    ContextSlotBar("sin", "isoline-core", 1.10, False, CONTEXT_SLOT_PROCESSORS),
    ContextSlotBar("malloc", "isoline-core", 1.10, False, CONTEXT_SLOT_PROCESSORS),
)
# The runners whose counts are pinned: Isoline's own, as Wasmtime's are not this tree's to hold.
CONTEXT_SLOT_PINNED = ("isoline-component", "isoline-core")
# How far a count may be from its pin where the tolerance allows less: half an instruction, as a loop has whole ones,
# and a program's start varies by some thousands of them between two processes.
CONTEXT_SLOT_PIN_SLACK = 0.5


def wasmtimePath():
    """The pinned Wasmtime where scripts/fetch-tools.py has fetched it before, else None: a run downloads nothing."""
    completed = subprocess.run([sys.executable, "-I", str(ROOT / "scripts" / "fetch-tools.py"), "--tool", "wasmtime",
                                "--cached"], capture_output=True, text=True)
    return completed.stdout.strip() or None


def contextSlotPrograms(tree):
    """{program: its path, or None where it is absent}."""
    isoline = tree / ISOLINE_CLI
    return {"isoline": str(isoline) if isoline.is_file() else None, "wasmtime": wasmtimePath()}


def contextSlotRunnersPresent(programs):
    """The runners whose program is present; a message names each other one."""
    present = []
    for runner in CONTEXT_SLOT_RUNNERS:
        if programs[runner.program]:
            present.append(runner)
        else:
            hint = " (scripts/fetch-tools.py --tool wasmtime fetches it)" if runner.program == "wasmtime" else ""
            print(f"context-slots: {runner.name} skipped: no {runner.program}{hint}", flush=True)
    return present


def contextSlotRunnersOf(phase, runners):
    """Those of runners whose guest has the phase's loop."""
    guests = next(guests for name, _, _, guests in CONTEXT_SLOT_PHASES if name == phase)
    return [runner for runner in runners if runner.guest in guests]


def contextSlotCommandOf(programs, runner, phase, iterations, counted=False):
    options = (*runner.options, *(runner.countedOptions if counted else ()))
    arguments = [argument.format(phase=phase, n=iterations) for argument in runner.arguments]
    return [programs[runner.program], *options, str(CONTEXT_SLOTS / runner.guest), *arguments]


def contextSlotChecksum(output):
    """A run's result as a number: the component prints it as "checksum <number>", `isoline run --invoke` alone, and
    each spells a double its own way."""
    try:
        return float(output.split()[-1])
    except (IndexError, ValueError):
        raise Refused(f"no checksum in {output!r}") from None


def requireAgreement(phase, checksums):
    """Refused unless the phase's {runner: checksum}, all of one count of iterations, are alike."""
    if len(set(checksums.values())) > 1:
        raise Refused(f"the runners disagree on {phase}'s checksum: {checksums}")


def agreeOnContextSlots(programs, runners):
    """Refuses a phase whose runners disagree on its result at the instruction count's W + N, for a run that counts no
    instructions: measureContextSlotInstructions() compares them itself."""
    for phase, iterations, warmup, _ in CONTEXT_SLOT_PHASES:
        more, _ = countedRuns(iterations, warmup)
        checksums = {runner.name: contextSlotChecksum(run(contextSlotCommandOf(programs, runner, phase, more)))
                     for runner in contextSlotRunnersOf(phase, runners)}
        requireAgreement(phase, checksums)


def measureContextSlotInstructions(programs, runners, scratch):
    """{phase: {runner: instructions per iteration}}, refusing a phase the runners disagree on."""
    counts = {}
    for phase, iterations, warmup, _ in CONTEXT_SLOT_PHASES:
        checksums = {}
        for runner in contextSlotRunnersOf(phase, runners):
            def commandAt(n, runner=runner):
                return contextSlotCommandOf(programs, runner, phase, n, counted=True)
            count, checksums[runner.name] = countedInstructions(
                commandAt, (iterations, warmup), f"context-slots.{phase}.{runner.name}", scratch,
                options=runner.callgrindOptions, readChecksum=contextSlotChecksum)
            counts.setdefault(phase, {})[runner.name] = count
            print(f"instructions {phase} {runner.name}: {count:.1f} per iteration", flush=True)
        requireAgreement(phase, checksums)
    return counts


def measureContextSlotTimes(programs, runners, core, runs, target):
    """{phase: {runner: {per_call, iterations, aa_spread}}}, a call being one iteration."""
    times = {}
    for phase, _, warmup, _ in CONTEXT_SLOT_PHASES:
        commandsAt = {runner.name: lambda n, runner=runner: contextSlotCommandOf(programs, runner, phase, n)
                      for runner in contextSlotRunnersOf(phase, runners)}
        times[phase] = timeRows(commandsAt, warmup, core, runs, target, most=CONTEXT_SLOT_MOST)
        for name, row in times[phase].items():
            print(f"time {phase} {name}: {row['per_call'] * 1e9:.2f} ns per iteration (N={row['iterations']}, "
                  f"A/A {row['aa_spread'] * 100:.2f} %)", flush=True)
    return times


def noMoreInstructions(counts):
    """Whether the first of the two counts is no more than the second, in whole instructions, as a program's start
    varies by some thousands of them between two processes."""
    return round(counts[0]) <= round(counts[1])


def contextSlotVerdicts(times, instructions):
    """[(bar, verdict, what was measured)] for CONTEXT_SLOT_BARS, over {phase: {runner: {per_call, aa_spread}}} and
    {phase: {runner: instructions}}, either None where it was not measured. "missed" is a part that does not hold,
    "held" is every part measured and holding, and "open" is the rest. A time that is not above zero is noise, and
    counts as not measured; so does a tie's whose spread is AA_SPREAD_LIMIT or more, which would excuse anything."""
    def both(measured, bar):
        cells = (measured or {}).get(bar.phase, {})
        if not {CONTEXT_SLOT_JUDGED, bar.over} <= cells.keys():
            return None
        return cells[CONTEXT_SLOT_JUDGED], cells[bar.over]

    verdicts = []
    for bar in CONTEXT_SLOT_BARS:
        rows = both(times, bar)
        if rows and min(row["per_call"] for row in rows) <= 0:
            rows = None
        if not rows:
            parts = [None]
            found = ["time not measured"]
        else:
            quotient = rows[0]["per_call"] / rows[1]["per_call"]
            spread = max(row["aa_spread"] for row in rows) if bar.ties else 0.0
            quiet = spread < AA_SPREAD_LIMIT
            parts = [quotient <= bar.limit + spread if quiet else None]
            found = [f"time {quotient:.3f} of {bar.over}'s"
                     + (f", A/A spread {spread:.3f}{'' if quiet else ': not quiet, not judged'}" if bar.ties else "")]
        if bar.ties:
            counts = both(instructions, bar)
            parts.append(counts and noMoreInstructions(counts))
            found.append(f"{counts[0]:.1f} instructions against {counts[1]:.1f}" if counts
                         else "instructions not counted")
        verdict = "missed" if False in parts else "open" if None in parts else "held"
        verdicts.append((bar, verdict, ", ".join(found)))
    return verdicts


def contextSlotBarLines(times, instructions):
    """The report's line on each bar."""
    return [f"{bar.phase}: {verdict}: {found} (the bar: at most {bar.limit:.2f}"
            f"{' plus the spread, no more instructions' if bar.ties else ''})."
            for bar, verdict, found in contextSlotVerdicts(times, instructions)]


def contextSlotReportMarkdown(result):
    """The context-slots report: time and, where counted, instructions per iteration of every phase on every runner,
    and the bars' verdicts, which it reports and does not enforce."""
    runners = result["tables"]["runners"]
    pinned = "not pinned" if result["core"] is None else f"pinned to core {result['core']}"
    before, after = result["load"]
    load = "not known" if None in (before, after) else f"{before:.1f} before and {after:.1f} after"
    lines = [f"Measured on {result['machine']} with {result['tree']}; wall time {pinned}, {result['runs']} pairs per "
             f"series, twice (A/A), load average {load}.", ""]
    lines += ["| loop | " + " | ".join(runners) + " | worst A/A |", "|---|" + "---:|" * (len(runners) + 1)]
    for phase, rows in result["times"].items():
        cells = " | ".join(f"{rows[name]['per_call'] * 1e9:.2f} ns" if name in rows else "" for name in runners)
        worst = max(row["aa_spread"] for row in rows.values())
        flag = "" if worst < AA_SPREAD_LIMIT else " (not quiet)"
        lines.append(f"| {phase} | {cells} | {worst * 100:.2f} %{flag} |")
    lines += ["", "Wall time per iteration (median of t(W + N) − t(W) over N, N calibrated per runner).", ""]
    if result["instructions"]:
        lines += ["| loop | " + " | ".join(runners) + " |", "|---|" + "---:|" * len(runners)]
        for phase, counts in result["instructions"].items():
            cells = " | ".join(f"{counts[name]:,.1f}" if name in counts else "" for name in runners)
            lines.append(f"| {phase} | {cells} |")
        lines += ["", f"Instructions per iteration (callgrind {result['valgrind']}, W + N iterations less W, over N).",
                  ""]
    lines += [f"- {line}" for line in contextSlotBarLines(result["times"], result["instructions"])]
    return "\n".join(lines) + "\n"


def runContextSlots(arguments):
    tree = pathlib.Path(arguments.tree).resolve()
    scratch = ROOT / "out" / "component-benchmark-callgrind"
    scratch.mkdir(parents=True, exist_ok=True)
    programs = contextSlotPrograms(tree)
    if not programs["isoline"]:
        raise Refused(f"{tree} has no {ISOLINE_CLI}")
    runners = contextSlotRunnersPresent(programs)
    valgrind = instructions = None
    if shutil.which("valgrind"):
        valgrind = subprocess.run(["valgrind", "--version"], capture_output=True, text=True).stdout.strip()
        instructions = measureContextSlotInstructions(programs, runners, scratch)
    else:
        print("context-slots: instructions not counted: no valgrind", flush=True)
        agreeOnContextSlots(programs, runners)
    core = arguments.core
    if core is None and shutil.which("taskset"):
        core = idlestCore()
    print("wall time not pinned: no taskset" if core is None else f"wall time pinned to core {core}", flush=True)
    before = loadAverage()
    times = measureContextSlotTimes(programs, runners, core, arguments.runs, arguments.target)
    result = {"machine": f"{platform.machine()} {platform.processor() or platform.system()}",
              "tree": tree.name, "valgrind": valgrind, "core": core, "runs": arguments.runs,
              "load": [before, loadAverage()], "tables": {"runners": [runner.name for runner in runners]},
              "instructions": instructions, "times": times}
    pathlib.Path(arguments.json or DEFAULT_CONTEXT_SLOTS_JSON).write_text(json.dumps(result, indent=2) + "\n")
    print(contextSlotReportMarkdown(result))
    return 0


def contextSlotCountVerdicts(instructions):
    """[(bar, ratio, "held" or "missed")] of the bars, by instructions, {phase: {runner: count}}: no more than over's in
    whole instructions where the bar ties, else at most its limit. A bar over a runner that was not counted has no
    ratio, and is "not judged"."""
    verdicts = []
    for bar in CONTEXT_SLOT_BARS:
        cells = instructions[bar.phase]
        if bar.over not in cells:
            verdicts.append((bar, None, "not judged"))
            continue
        counts = cells[CONTEXT_SLOT_JUDGED], cells[bar.over]
        quotient = counts[0] / counts[1]
        holds = noMoreInstructions(counts) if bar.ties else quotient <= bar.limit
        verdicts.append((bar, quotient, "held" if holds else "missed"))
    return verdicts


def movedContextSlots(pins, instructions, tolerance):
    """[(phase, runner, pinned, measured)] of the counts further from their pins than the tolerance and
    CONTEXT_SLOT_PIN_SLACK allow."""
    return [(phase, runner, pinned, instructions[phase][runner])
            for phase, runners in pins.items() for runner, pinned in runners.items()
            if abs(instructions[phase][runner] - pinned) > max(tolerance * pinned, CONTEXT_SLOT_PIN_SLACK)]


def contextSlotPinsOf(instructions):
    """The counts to pin, as the baseline spells them."""
    return {phase: {runner: round(counts[runner], 1) for runner in CONTEXT_SLOT_PINNED if runner in counts}
            for phase, counts in instructions.items()}


def contextSlotPins(baseline, architecture, instructions):
    """The baseline's pins for the processor, None where it has none. Refused where it names a processor there is no
    code for, or where its pins are not of the very cells contextSlotPinsOf() gives: a pin that is missing, or whose
    name is misspelt, would hold nothing and say nothing."""
    pinned = baseline["contextSlots"].get("instructions")
    if pinned is None:
        raise Refused("the baseline's contextSlots names no instructions")
    unknown = sorted(set(pinned) - set(CONTEXT_SLOT_PROCESSORS))
    if unknown:
        raise Refused(f"the baseline's contextSlots names processors other than {', '.join(CONTEXT_SLOT_PROCESSORS)}: "
                      f"{', '.join(unknown)}")
    if architecture not in pinned:
        return None

    def cellsOf(counts):
        return {(phase, runner) for phase, runners in counts.items() for runner in runners or [""]}
    pins = pinned[architecture]
    mismatched = sorted(cellsOf(pins) ^ cellsOf(contextSlotPinsOf(instructions)))
    if mismatched:
        raise Refused(f"the baseline's contextSlots pins for {architecture} are not of the measured cells: missing or "
                      f"unknown are {', '.join(' '.join(cell).strip() for cell in mismatched)}; measured: "
                      f"{json.dumps(contextSlotPinsOf(instructions))}")
    return pins


def checkContextSlots(tree, scratch, baseline):
    """Counts the context-slots rows' instructions, and holds them to the bars and to the pins of the tree's
    processor; how many it found missed or moved."""
    programs = contextSlotPrograms(tree)
    if not programs["isoline"]:
        raise Refused(f"{tree} has no {ISOLINE_CLI}")
    runners = contextSlotRunnersPresent(programs)
    instructions = measureContextSlotInstructions(programs, runners, scratch)
    architecture = architectureOf(tree)
    findings = 0
    for bar, quotient, verdict in contextSlotCountVerdicts(instructions):
        enforced = architecture in bar.enforcedOn
        missed = enforced and verdict == "missed"
        findings += missed
        found = (f"no count of {bar.over}" if quotient is None
                 else f"{CONTEXT_SLOT_JUDGED} / {bar.over} {quotient:.3f} in instructions")
        print(f"measure.py check: context-slots, {'enforced' if enforced else 'reported'}: {bar.phase}: {verdict}: "
              f"{found} (the bar: at most {bar.limit:.2f}{', in whole instructions' if bar.ties else ''})",
              file=sys.stderr if missed else sys.stdout)
    pins = contextSlotPins(baseline, architecture, instructions)
    if pins is None:
        print(f"measure.py check: context-slots: no counts are pinned for {architecture}; measured: "
              f"{json.dumps(contextSlotPinsOf(instructions))}")
        return findings
    moved = movedContextSlots(pins, instructions, baseline["tolerance"])
    for phase, runner, pinned, count in moved:
        print(f"measure.py check: context-slots {phase} {runner}: {count:.1f} instructions per iteration, pinned at "
              f"{pinned}: update the baseline's contextSlots with the cause", file=sys.stderr)
    return findings + len(moved)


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


# What `run --benchmark` runs, by name; the extension benchmark is the default.
BENCHMARKS = {"extension": runExtension, "async": runAsync, "context-slots": runContextSlots}
# The report of each benchmark's json, by the key of its tables that no other has.
REPORTS = {"paths": reportMarkdown, "scenarios": asyncReportMarkdown, "runners": contextSlotReportMarkdown}


def commandRun(arguments):
    return BENCHMARKS[arguments.benchmark](arguments)


def commandReport(arguments):
    result = json.loads(pathlib.Path(arguments.json).read_text())
    report = next(report for key, report in REPORTS.items() if key in result["tables"])
    if report is not reportMarkdown and arguments.doc:
        raise Refused("the doc's block is the extension benchmark's table: the async and context-slots benchmarks' "
                      "json is not written into it")
    markdown = report(result)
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
    contextSlotFindings = checkContextSlots(tree, scratch, baseline)
    return 1 if moved or missed or contextSlotFindings else 0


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
