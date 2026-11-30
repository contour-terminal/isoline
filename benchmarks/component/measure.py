#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Measures the extension benchmark: Isoline's component calls against Contour's hand-written codec (plan P11
Task 23, docs/design/component-model.md "Measured against Contour's codec").

It follows P4's benchmark discipline (scripts/benchmark.py on feature/fast-interpreter): every number is a
difference of two whole-process runs of isoline-component-benchmark, at n = N iterations of the phase and at
n = 0, so that the process start, the component's load and the calls the phase follows cancel out.

- Instructions, the primary result: callgrind's instruction count at N less the one at 0, over N, per call. It
  is deterministic, so it holds on a machine other work shares. N is the plan's: one load, 1 000 updates,
  1 000 renders of 120 x 1. The paths, phases and engines are ExtensionBenchmark.hpp's tables, which the binary
  prints with `--list`.
- Wall time, secondary: t(N) and t(0) in alternating pairs on one pinned core (the least busy one unless
  --core names one), the paths interleaved within each round; the median of the paired differences over N per
  call. Every series runs twice (A/A); a spread of 2 % or more says the core was not quiet, and the report says
  so. N is calibrated so that t(N) - t(0) takes about --target seconds.

Every run of a phase prints its checksum; the paths must agree on it, or the run is refused.

Usage: python3 -I benchmarks/component/measure.py run [--tree out/clang-release] [--runs 10] [--core N]
                                                      [--target 0.5] [--json out/component-benchmark.json]
       python3 -I benchmarks/component/measure.py report [--json out/component-benchmark.json]
                                                         [--doc docs/design/component-model.md]
       python3 -I benchmarks/component/measure.py check [--tree out/clang-release]
                                                        [--baseline benchmarks/component/baseline-instructions.json]

`check` pins the instructions per call of the baseline's cells (engine, phase, path): it measures each as `run`
does and fails when one moved by more than the baseline's tolerance either way, so that a change which costs
instructions on the typed path, or saves them unrecorded, is seen; and when a phase misses the baseline's bar,
typed over hand-written at most its limit, the merge bar with a margin that leaves the cycles to measure, not
to decide by noise. The counts are a compiler's and an optimized
build's: a tree of another compiler, a tree not built Release, and a machine without valgrind skip it (exit
status 77).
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
# The exit status of a check that does not apply to the tree (CTest's SKIP_RETURN_CODE).
SKIPPED = 77
REPORT_BEGIN = "<!-- component-benchmark:begin -->"
REPORT_END = "<!-- component-benchmark:end -->"

# The path every ratio is over: Contour's codec.
BASELINE = "hand-written"
# The merge bar (owner's ruling, 2026-11-28): typed over hand-written at most this on every phase before P11
# merges. Task 23b's direct route (D7's rule) is what holds the typed path to it.
TYPED_LIMIT = 1.00
# The A/A spread a path's two medians may differ by before the report flags the core as not quiet.
AA_SPREAD_LIMIT = 0.02
# What each wall-time series' t(N) - t(0) is calibrated to, in seconds; the calibration's probe grows until its
# difference reaches CALIBRATION_SECONDS.
TARGET_SECONDS = 0.5
CALIBRATION_SECONDS = 0.05


class Refused(Exception):
    """A run misbehaved: it failed, or the paths disagree on a checksum."""


def commandOf(tree, path, engine, phase, iterations):
    return [str(tree / BINARY), path, engine, phase, str(iterations), str(GUEST)]


def tablesOf(tree):
    """ExtensionBenchmark.hpp's tables, as the binary lists them: {"paths": [name], "phases": [(name, N)],
    "engines": [name]}, each in the report's order."""
    tables = {"paths": [], "phases": [], "engines": []}
    for line in run([str(tree / BINARY), "--list"]).splitlines():
        kind, name, *rest = line.split()
        if kind == "phase":
            tables["phases"].append((name, int(rest[0])))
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
    """The median of t(N) - t(0) over the (t(N), t(0)) pairs."""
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


def perCallInstructions(atN, at0, iterations):
    """The instructions of one call: a run at N less one at 0, over N."""
    if atN < at0:
        raise Refused(f"the run at {iterations} counted fewer instructions ({atN}) than the one at 0 ({at0})")
    return (atN - at0) / iterations


def cellInstructions(tree, engine, phase, iterations, path, scratch):
    """The instructions per call of one cell, and the checksum of its run at N."""
    totals = {}
    checksum = None
    for n in (iterations, 0):
        out = scratch / f"{engine}.{phase}.{path}.{n}.callgrind"
        output = run(commandOf(tree, path, engine, phase, n),
                     ("valgrind", "--tool=callgrind", f"--callgrind-out-file={out}"))
        totals[n] = callgrindInstructions(out.read_text())
        if n == iterations:
            checksum = checksumOf(output)
    return perCallInstructions(totals[iterations], totals[0], iterations), checksum


def measureCells(tree, tables, cells, scratch):
    """{engine: {phase: {path: instructions per call}}} for cells, of the same shape, refusing a phase the paths
    disagree on."""
    iterationsOf = dict(tables["phases"])
    counts = {}
    for engine, phases in cells.items():
        for phase, paths in phases.items():
            checksums = {}
            for path in paths:
                count, checksums[path] = cellInstructions(tree, engine, phase, iterationsOf[phase], path, scratch)
                counts.setdefault(engine, {}).setdefault(phase, {})[path] = count
                print(f"instructions {engine} {phase} {path}: {count:.0f} per call", flush=True)
            if len(set(checksums.values())) > 1:
                raise Refused(f"the paths disagree on {phase}'s checksum: {checksums}")
    return counts


def measureInstructions(tree, tables, scratch):
    """{engine: {phase: {path: instructions per call}}} for every cell of the tables."""
    cells = {engine: {phase: tables["paths"] for phase, _ in tables["phases"]} for engine in tables["engines"]}
    return measureCells(tree, tables, cells, scratch)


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


def buildTypeOf(tree):
    """The tree's CMAKE_BUILD_TYPE, empty for none."""
    cache = (tree / "CMakeCache.txt").read_text()
    typed = re.search(r"^CMAKE_BUILD_TYPE:\w+=(.*)$", cache, re.M)
    return typed.group(1).strip() if typed else ""


def skipReason(baseline, compiler, buildType, valgrind, cross=False):
    """Why the check does not apply to a tree, or None when it does."""
    if valgrind is None:
        return "no valgrind"
    if cross:
        return "the tree is a cross build"
    if buildType != "Release":
        return f"the tree is built {buildType or 'without a build type'}, the counts are a Release build's"
    if compiler != baseline["compiler"]:
        return f"the tree's compiler is {compiler}, the counts are {baseline['compiler']}'s"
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


def calibrate(tree, path, engine, phase, core, target):
    """The N whose t(N) - t(0) takes about target seconds."""
    time0 = min(timed(commandOf(tree, path, engine, phase, 0), core)[0] for _ in range(3))
    probe = 16
    while True:
        elapsed = timed(commandOf(tree, path, engine, phase, probe), core)[0] - time0
        if elapsed >= CALIBRATION_SECONDS:
            return iterationsFor(elapsed / probe, target)
        probe *= 4


def series(tree, tables, engine, phase, counts, core, runs):
    """{path: [(t(N), t(0))]}: runs rounds, the paths interleaved within each, t(N) and t(0) alternating."""
    pairs = {path: [] for path in tables["paths"]}
    for index in range(runs):
        for path in tables["paths"]:
            # Alternately t(N) first and t(0) first, so that neither always runs on a core the other warmed.
            order = (counts[path], 0) if index % 2 == 0 else (0, counts[path])
            elapsed = {n: timed(commandOf(tree, path, engine, phase, n), core)[0] for n in order}
            pairs[path].append((elapsed[counts[path]], elapsed[0]))
    return pairs


def measureTimes(tree, tables, core, runs, target):
    """{engine: {phase: {path: {per_call, iterations, aa_spread}}}}."""
    times = {}
    for engine in tables["engines"]:
        for phase, _ in tables["phases"]:
            counts = {path: calibrate(tree, path, engine, phase, core, target) for path in tables["paths"]}
            first = series(tree, tables, engine, phase, counts, core, runs)
            second = series(tree, tables, engine, phase, counts, core, runs)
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
        for phase, iterations in phases:
            values = measured[phase]
            cells = " | ".join(f"{values[path]:,.0f}" for path in paths)
            lines.append(f"| {engine} | {phase} | {iterations:,} | {cells} | {ratio(values, 'dynamic'):.2f} | "
                         f"{ratio(values, 'typed'):.2f} |")
    lines += ["", "Instructions per call (callgrind, N calls less none, over N).", ""]
    lines += ["| engine | phase | " + " | ".join(paths) + " | worst A/A |", "|---|---|" + "---:|" * len(paths) + "---:|"]
    for engine, measured in result["times"].items():
        for phase, _ in phases:
            rows = measured[phase]
            cells = " | ".join(f"{rows[path]['per_call'] * 1e6:.2f} µs" for path in paths)
            worst = max(row["aa_spread"] for row in rows.values())
            flag = "" if worst < AA_SPREAD_LIMIT else " (not quiet)"
            lines.append(f"| {engine} | {phase} | {cells} | {worst * 100:.2f} %{flag} |")
    lines += ["", "Wall time per call (median of t(N) − t(0) over N, N calibrated per path).", ""]
    for engine, measured in result["instructions"].items():
        above = [f"{phase} {ratio(measured[phase], 'typed'):.3f}" for phase, _ in phases
                 if ratio(measured[phase], "typed") > TYPED_LIMIT]
        verdict = ("every phase within it" if not above
                   else "above it: " + ", ".join(above) + " (the causes are named below the block)")
        # Instructions alone: cycles are measured apart, across layouts, and judged in the doc's "The merge
        # bar" section, so this line never reads as the whole bar met.
        lines.append(f"The merge bar on {engine}, in instructions: typed / hand-written at most "
                     f"{TYPED_LIMIT:.2f}; {verdict}. Cycles are judged apart (The merge bar, below).")
    return "\n".join(lines) + "\n"


def writeReport(doc, markdown):
    """Replaces the block between REPORT_BEGIN and REPORT_END in doc with markdown."""
    text = doc.read_text()
    begin = text.index(REPORT_BEGIN) + len(REPORT_BEGIN)
    end = text.index(REPORT_END)
    doc.write_text(text[:begin] + "\n" + markdown + text[end:])


def commandRun(arguments):
    tree = pathlib.Path(arguments.tree).resolve()
    scratch = ROOT / "out" / "component-benchmark-callgrind"
    scratch.mkdir(parents=True, exist_ok=True)
    tables = tablesOf(tree)
    instructions = measureInstructions(tree, tables, scratch)
    core = arguments.core if arguments.core is not None else idlestCore()
    print(f"wall time pinned to core {core}", flush=True)
    times = measureTimes(tree, tables, core, arguments.runs, arguments.target)
    valgrind = subprocess.run(["valgrind", "--version"], capture_output=True, text=True).stdout.strip()
    result = {"machine": f"{platform.machine()} {platform.processor() or platform.system()}",
              "tree": tree.name, "valgrind": valgrind, "core": core, "runs": arguments.runs, "tables": tables,
              "instructions": instructions, "times": times}
    pathlib.Path(arguments.json).write_text(json.dumps(result, indent=2) + "\n")
    print(reportMarkdown(result))
    return 0


def commandReport(arguments):
    result = json.loads(pathlib.Path(arguments.json).read_text())
    markdown = reportMarkdown(result)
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
    reason = skipReason(baseline, compilerOf(tree), buildTypeOf(tree), shutil.which("valgrind"),
                        crossCompiled(tree))
    if reason:
        print(f"measure.py check: skipped: {reason}")
        return SKIPPED
    scratch = tree / "component-benchmark-callgrind"
    scratch.mkdir(parents=True, exist_ok=True)
    measured = measureCells(tree, tablesOf(tree), baseline["instructions"], scratch)
    moved = movedCells(baseline, measured)
    for engine, phase, path, pinned, count in moved:
        print(f"measure.py check: {engine} {phase} {path}: {count:.1f} instructions per call, pinned at {pinned} "
              f"(± {baseline['tolerance'] * 100:.1f} %): update {arguments.baseline} with the cause", file=sys.stderr)
    missed = barFindings(baseline, measured)
    bar = baseline["bar"]
    for engine, phase, quotient in missed:
        print(f"measure.py check: {engine} {phase}: {bar['path']} / {bar['over']} {quotient:.4f}, above the bar's "
              f"{bar['limit']:.2f}", file=sys.stderr)
    return 1 if moved or missed else 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    commands = parser.add_subparsers(dest="command", required=True)
    runParser = commands.add_parser("run")
    runParser.add_argument("--tree", default=str(DEFAULT_TREE))
    runParser.add_argument("--runs", type=int, default=10)
    runParser.add_argument("--core", type=int)
    runParser.add_argument("--target", type=float, default=TARGET_SECONDS)
    runParser.add_argument("--json", default=str(DEFAULT_JSON))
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
