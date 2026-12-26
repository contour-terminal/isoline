#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Times Isoline's engines against Contour's WAMR and Wasmtime, and reports it (docs/performance.md).

The runners are a table (RUNNERS): every Isoline engine and dispatch through isoline-benchmark (the compiled
engine given the host CPU's features), Contour's WAMR, its classic interpreter and WAMR's defaults through
isoline-benchmark-wamr, and the pinned Wasmtime.
Each runs a guest of benchmarks/guests (pinned in benchmarks/guests.lock) as a whole process, timed by this script's own monotonic
clock around it: at n = N and at n = 0 iterations, in alternating pairs on a pinned core, the runners
interleaved within each round, and the median of the paired differences t(N) - t(0) over N is the kernel's
time per iteration, which every table and ratio uses. Each runner has its own N, calibrated so that its
t(N) - t(0) takes about a second, or pinned from a committed file (--pinned-n). t(0) (load, lowering,
instantiation and process start) is published as the cold-start row. Every series is run twice (A/A); a
spread of 2 % or more between the two medians says the machine was not quiet, and the run is to be repeated
(exit status 3). A run keeps its raw samples on disk as it measures (SampleLog, beside --json), and a run in
which a guest failed or a verdict raised still writes its benchmark.json, and exits with status 4: nothing
measured is lost. A time per iteration that is not positive (t(N) - t(0) lost in the noise of a process start)
is an invalid cell, missed, kept out of the geomean, and to be measured again.

`combine` takes lanes, runs of disjoint rows measured at once on cores of their own (one shipped row and its
baseline on one core), and computes the bar over them, the round trip (`calls`, interleaved, with its own A/A)
included.

The bar (the owner's ruling, Task 19b): every blocking row, the dispatch a build ships (tail calls under Clang
and GCC 15+, the threaded dispatch under GCC 14; RUNNERS), is strictly below 1.00 over wamr-contour on each of
the 19 shootout guests, a cell counting only where its ratio plus its A/A spread is; and so is its host→guest
round trip. The other dispatch rows are published only. The micro-kernels are reported apart, and the SIMD
guest has no WAMR column. The JavaScript guests (QuickJS running Splay, Richards and a JSON round trip)
are information only, run where --guests names them (`--guests javascript`), and counted by cachegrind (GUEST_GROUPS).
The engine bars are a table too (ENGINE_BARS, decided by BAR_RULES): the compiled engine's floor, its shootout
geomean over the fast interpreter's at or below 1.00, and the Wasmtime bar, P4's rule over Wasmtime (the owner's
ruling, Task 19); both block. Guard pages (P7) are held to explicit checks, each published layout's shootout
geomean at or below 1.00 (blocking), and to Wasmtime with the same layout (published; P9 makes the capped one
Contour's gate). `faults` times the first fault of a process, from the call to its trap returned: a cold row.
P5b's cells are gated one by one (CELL_GATES, D20): with --cells, `instructions --json` counts a gate's cells on its
rows and `run` times them, `gate` holds each cell to its bars by P4's rule on the gate's metric (CELL_METRICS: on
arm64 the instruction counts, the wall clock published beside them; an unmeasured cell, or one measured on a
machine whose measurement does not decide it, is not met), and `report` writes the gate's own block of the
document.

Every C and C++ build of the runners takes the one flag table (FLAG_TABLE), recorded in benchmark.json with
the compilers' versions; `build` configures the trees with it.
`build` stamps each tree with the commit it was built from and whether the checkout was dirty (STAMP_FILE);
`run` refuses a tree whose stamp is not the checkout's, and records the source and every tree's stamp.

Usage: python3 -I scripts/benchmark.py build [--jobs N] [--pace-scheduler HOST:PORT]
       python3 -I scripts/benchmark.py run [--runners a,b,...] [--guests a,b,...] [--cells GATE] [--runs 10]
                                           [--core 2]
                                           [--target-seconds 1.0] [--iterations N | --pinned-n FILE]
                                           [--write-pinned-n FILE] [--no-aa] [--tree BUILD=DIR ...]
                                           [--json out/benchmark.json]
       python3 -I scripts/benchmark.py calls [--runners a,b,...] [--invocations 100000] [--rounds 10] [--core 2]
                                             [--no-aa] [--tree BUILD=DIR ...] [--json out/benchmark.json]
       python3 -I scripts/benchmark.py faults [--runners a,b,...] [--rounds 30] [--core 2] [--tree BUILD=DIR ...]
                                              [--json out/benchmark.json]
       python3 -I scripts/benchmark.py combine LANE.json... [--json out/benchmark-combined.json]
       python3 -I scripts/benchmark.py instructions (--update | --compare | --matrix | --json FILE) [--cells GATE]
                                                    [--tree BUILD=DIR ...]
       python3 -I scripts/benchmark.py merge BASE.json RERUN.json... [--json out/benchmark.json]
       python3 -I scripts/benchmark.py report [--json out/benchmark.json] [--doc docs/performance.md]
                                              [--cells GATE [--instructions FILE]]
       python3 -I scripts/benchmark.py gate [--json out/benchmark.json] [--cells GATE [--instructions FILE]]
       python3 -I scripts/benchmark.py threads [--rows a,b,...] [--columns a,b,...] [--runs 10] [--core N]
                                               [--passes 2] [--tree out/clang-release] [--dry-run]
                                               [--json out/benchmark-threads.json]

`threads` runs the threads kernels (THREADS_ROWS, benchmarks/sources/threads) through each column's runner, a
subprocess speaking the threads protocol (tests/differential/WasmtimeThreadsRunner.hpp); a column without one, or
whose host is not this one, is skipped with its reason (THREADS_COLUMNS). Each column names the one its bar is
taken over: the interpreter's WAMR (P21a), the compiled engine's Wasmtime with explicit bounds checks, and on
arm64 the LL/SC column's Wasmtime without LSE (P21b, D13).
"""

import argparse
import concurrent.futures
import copy
import dataclasses
import functools
import hashlib
import json
import math
import os
import pathlib
import platform
import shlex
import statistics
import subprocess
import sys
import tempfile
import time
import typing

SCRIPTS = pathlib.Path(__file__).resolve().parent
ROOT = SCRIPTS.parent
BENCHMARKS = ROOT / "benchmarks"
GUESTS = BENCHMARKS / "guests"
GUESTS_LOCK = BENCHMARKS / "guests.lock"
WAMR_PATCHES_LOCK = BENCHMARKS / "wamr" / "patches.lock"
WAMR_PATCHES = BENCHMARKS / "wamr" / "patches"
TOOLS_LOCK = SCRIPTS / "tools.lock"
INSTRUCTIONS_BASELINE = BENCHMARKS / "baseline-instructions.json"
DEFAULT_JSON = ROOT / "out" / "benchmark.json"
DEFAULT_DOC = ROOT / "docs" / "performance.md"
REPORT_BEGIN = "<!-- benchmark:begin -->"
REPORT_END = "<!-- benchmark:end -->"


@dataclasses.dataclass(frozen=True)
class Flag:
    """One flag of every C and C++ build of the runners: where it goes (compile, link or both), the machines
    it applies to (empty: every one, as platform.machine() names them), why, and the compiler family whose
    builds take it (gnu: GCC and Clang; msvc: cl.exe)."""
    flag: str
    stage: str
    machines: tuple
    reason: str
    family: str = "gnu"


# The flag table: the one set of flags every runner's C and C++ code is built with, Isoline's and WAMR's alike,
# so that neither gains from a flag the other lacks. The release optimization flags, with LTO off on both and
# nothing aimed at the building machine (no -march=native), so the binaries are what a distribution would
# ship; then Contour's production hardening (cmake/ProductionBuild.cmake at Contour 8c3afaa0c, the rows of a
# Linux build), which Contour's WAMR is built with. _FORTIFY_SOURCE is undefined first, as a toolchain may
# predefine another level. MSVC's rows are CMake's release flags (which a flag row replaces) and the same
# file's rows of a Windows build; MSVC has no LTO without /GL, which no row sets, and /GS is its default.
FLAG_TABLE = (
    Flag("-O2", "compile", (), "the release optimization level distributions build with"),
    Flag("-DNDEBUG", "compile", (), "assertions off, as in a release"),
    Flag("-fno-lto", "both", (), "LTO off on both, so that neither is optimized across its library boundary"),
    Flag("-fPIE", "compile", (), "Contour's hardening: a position-independent executable"),
    Flag("-U_FORTIFY_SOURCE", "compile", (), "Contour's hardening: drop a predefined fortify level first"),
    Flag("-D_FORTIFY_SOURCE=3", "compile", (), "Contour's hardening: checked libc calls"),
    Flag("-fstack-protector-strong", "both", (), "Contour's hardening: stack protector"),
    Flag("-fstack-clash-protection", "both", (), "Contour's hardening: stack clash protection"),
    Flag("-fcf-protection", "both", ("x86_64",), "Contour's hardening: control-flow protection (x86-64)"),
    Flag("-pie", "link", (), "Contour's hardening: a position-independent executable"),
    Flag("-Wl,-z,relro", "link", (), "Contour's hardening: read-only relocations"),
    Flag("-Wl,-z,now", "link", (), "Contour's hardening: bind every symbol at load"),
    Flag("/O2", "compile", (), "the release optimization level, CMake's for MSVC", "msvc"),
    Flag("/Ob2", "compile", (), "inline any suitable function, CMake's release row for MSVC", "msvc"),
    Flag("/DNDEBUG", "compile", (), "assertions off, as in a release", "msvc"),
    Flag("/Gw", "compile", (), "Contour's Windows rows: a section per global datum", "msvc"),
    Flag("/Gy", "compile", (), "Contour's Windows rows: a section per function", "msvc"),
    Flag("/guard:cf", "both", (), "Contour's Windows hardening: control-flow guard", "msvc"),
    Flag("/OPT:REF", "link", (), "Contour's Windows rows: drop unreferenced sections", "msvc"),
    Flag("/OPT:ICF", "link", (), "Contour's Windows rows: fold identical sections", "msvc"),
    Flag("/CETCOMPAT", "link", (), "Contour's Windows hardening: CET shadow stack compatible", "msvc"),
)


def flagsFor(stage, machine=None, family="gnu"):
    """The flag table's flags of a compile or a link on machine (default: this one) by a compiler of family,
    in the table's order."""
    machine = machine or platform.machine()
    return [row.flag for row in FLAG_TABLE
            if row.family == family and row.stage in (stage, "both") and (not row.machines or machine in row.machines)]


# Every tree's targets, where its row names none: the Isoline runner and the WAMR runners.
ALL_TARGETS = ("isoline-benchmark", "isoline-benchmark-simd-lanes", "wamr-contour", "wamr-classic", "wamr-default",
               "wamr-gc")


@dataclasses.dataclass(frozen=True)
class Build:
    """A build tree of the runners: its compilers and where `build` puts it.

    container is the image (podman) the tree is configured and built in, empty for the host; cmake is the CMake
    it runs there. linkFlags are added to the flag table's: a container's tree links its C++ runtime statically,
    so that its binaries run on the host beside every other runner's. targets are what `build` builds.

    A cross build names its toolchain file (whose compilers it then takes; cCompiler and cxxCompiler are what
    reports their versions, in the tree, with --version for a GNU one), its flag family, cacheVariables it is
    configured with, and how its binaries run here: the launcher in the tree that runs a binary, the binaries'
    suffix, a session command run once before the tree's binaries are timed or counted, the environment
    variables its binaries run without (unsetEnvironment), and the counter of INSTRUCTION_COUNTERS. "{tree}" in
    launcher, session and the compilers stands for the tree's directory; versions are extra (name, command) rows
    of the provenance's compiler versions."""
    name: str
    cCompiler: str
    cxxCompiler: str
    directory: pathlib.Path
    container: str = ""
    cmake: str = "cmake"
    linkFlags: tuple = ()
    targets: tuple = ALL_TARGETS
    toolchain: str = ""
    family: str = "gnu"
    cacheVariables: tuple = ()
    launcher: str = ""
    suffix: str = ""
    session: tuple = ()
    unsetEnvironment: tuple = ()
    counter: str = "callgrind"
    versions: tuple = ()


# The compiler checks CMake runs at configure (try_compile, the ABI detection among them) take the Release
# flags, as the build does: the flag table links with -pie, which an object built without -fPIE (the default
# Debug configuration's flags) cannot link into, and a failed ABI detection leaves the pointer size unset.
TRY_COMPILE_RELEASE = "-DCMAKE_TRY_COMPILE_CONFIGURATION=Release"

# The trees `build` configures with the flag table, one per compiler.
# GCC 14, the last GCC without guaranteed tail calls, whose builds ship the threaded dispatch: in a container,
# since the host has none, with the CMake the repository requires (the image's is older).
GCC14_CONTAINER = "localhost/core-cpp-ub24"
GCC14_CMAKE = str(ROOT / "out" / "p04-t19b-cmake" / "cmake-3.31.6-linux-x86_64" / "bin" / "cmake")

# MSVC, timed under wine on this host (the owner's ruling): Microsoft's cl.exe through msvc-wine, the static
# C runtime, so that no runtime DLL is looked up; Switch is the dispatch MSVC builds. Its WAMR runner is built
# with the same compiler and flags, and is its rows' baseline. The tree's wine-run.sh (the toolchain's test
# emulator) runs a binary in the tree's own prefix; one wineserver kept alive for the session (after any
# running one has gone) serves every process, which then neither starts nor counts its own.
MSVC_TOOLCHAIN = str(ROOT / "cmake" / "toolchains" / "windows-msvc-wine-cross.cmake")
# The session also boots the prefix (wineboot), so that its services (services.exe, rpcss, plugplay, ...) start
# here, on whatever core the scheduler gives them: left to the first timed process, they inherit its pinned
# core and share it with every process timed after it, 5 s a start instead of 12 ms.
MSVC_SESSION = ("env", "WINEPREFIX={tree}/wineprefix", "sh", "-c",
                "wineserver -w; wineserver -p60; {tree}/wine-run.sh wineboot")
# What a binary under wine runs without: a display, which makes wine load its graphics driver at every start
# (5 s a process under a desktop session, not 15 ms), so that t(0) is noise larger than a guest's kernel.
MSVC_UNSET_ENVIRONMENT = ("DISPLAY", "WAYLAND_DISPLAY")

BUILDS = (
    Build("clang", "clang", "clang++", ROOT / "out" / "benchmark-clang"),
    Build("gcc", "gcc", "g++", ROOT / "out" / "benchmark-gcc"),
    Build("gcc14", "gcc-14", "g++-14", ROOT / "out" / "benchmark-gcc14", container=GCC14_CONTAINER,
          cmake=GCC14_CMAKE, linkFlags=("-static-libstdc++", "-static-libgcc"), targets=("isoline-benchmark",)),
    Build("msvc", "{tree}/msvc-wine-bin/cl", "{tree}/msvc-wine-bin/cl", ROOT / "out" / "benchmark-msvc",
          targets=("isoline-benchmark", "wamr-contour"), toolchain=MSVC_TOOLCHAIN, family="msvc",
          cacheVariables=("CMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded",), launcher="{tree}/wine-run.sh",
          suffix=".exe", session=MSVC_SESSION, unsetEnvironment=MSVC_UNSET_ENVIRONMENT, counter="perf",
          versions=(("wine", ("wine", "--version")),)),
)


def buildNamed(name):
    """The row of BUILDS named @p name."""
    return next(build for build in BUILDS if build.name == name)


def inTree(text, tree):
    """@p text of a build row with "{tree}" standing for the tree's directory @p tree."""
    return text.replace("{tree}", str(tree))


def startSessions(trees, runners):
    """Runs the session command of each build the runners take binaries from, once, before any is run."""
    for name in sorted({runner.build for runner in runners if runner.build}):
        build = buildNamed(name)
        if build.session:
            # Without the environment its binaries run without too: a wineserver started under a display hands
            # its graphics to every process it serves, display or not.
            unset = [part for variable in build.unsetEnvironment for part in ("-u", variable)]
            command = [inTree(part, trees[name]) for part in build.session]
            subprocess.run(["env", *unset, *command] if unset else command, check=True, stdin=subprocess.DEVNULL)


def inBuild(build, command):
    """@p command as it runs for @p build: on the host, or in its container, the checkout mounted at its own
    path, with the row's CMake for a command named cmake."""
    if not build.container:
        return list(command)
    command = [build.cmake if command[0] == "cmake" else command[0], *command[1:]]
    # No SELinux relabel of the checkout (:Z), which every run would repeat over the whole tree while the host's
    # builds write to it: the container reads and writes the checkout with labelling off.
    return ["podman", "run", "--rm", "--security-opt", "label=disable", "-v", f"{ROOT}:{ROOT}", "-w", str(ROOT),
            build.container, *command]


@dataclasses.dataclass(frozen=True)
class Runner:
    """One runner: how its command is formed, and its role in the report.

    kind is isoline, wamr or wasmtime (how the command is formed and its output read); build is the tree its
    binary comes from (empty for the pinned Wasmtime); arguments follow the guest and the iterations. Its
    roles are baseline (a denominator), blocking (a dispatch row a build ships, held to the bar: every
    shootout guest's ratio plus its A/A spread below 1.00, the owner's ruling), published (a dispatch row no
    build makes its best, published only), engine (an engine held to its bars over other rows, ENGINE_BARS) or
    information. features are the guest features it runs (runs()), as the lock's feature rows name them; against
    is the baseline a dispatch row's ratios are over (a build's own WAMR, where it has one); lockFlags are keys of
    scripts/tools.lock whose flags follow its arguments (lockedFlags()), so that the lock stays their one source."""
    name: str
    kind: str
    build: str
    arguments: tuple
    roles: tuple
    features: frozenset
    against: str = "wamr-contour"
    lockFlags: tuple = ()

    def runs(self, guest):
        """Whether it runs @p guest: every feature of the guest's lock row is one of its features."""
        return set(guest.features.split(",")) <= self.features


# The guest features each runner runs, as the lock's feature rows name them (wasm-tools's names): the features of
# the MVP guests, which every runner runs (Contour's WAMR has multi-value and reference types on), SIMD, and P5b's
# (docs/design/p5b-compiler-language-completion.md D20). Isoline's interpreters and Wasmtime run them all; the
# compiled engine gains each with the P5b gate that flips its CompilerFeatureTable row (Tasks 9, 17 and 28), which
# adds it to COMPILED_FEATURES.
BASE_FEATURES = frozenset(("mvp", "mutable-global", "sign-extension", "saturating-float-to-int", "bulk-memory",
                           "multi-value", "reference-types"))
P5B_FEATURES = frozenset(("simd", "relaxed-simd", "exceptions", "tail-call", "function-references",
                          "wide-arithmetic"))
EVERY_FEATURE = BASE_FEATURES | P5B_FEATURES
# P20's garbage collection (docs/design: the P20 plan's D13, D14): the interpreters, Wasmtime and, since P20b
# (its CompilerFeatureTable row flipped at Task 26), the compiled engine run it; WAMR runs it where it is built with
# WAMR_BUILD_GC (the wamr-gc variant, benchmarks/wamr/GcOptions.cmake), the GC kernels' typed function
# references with it.
GC_FEATURES = frozenset(("gc",))
INTERPRETER_FEATURES = EVERY_FEATURE | GC_FEATURES
# P5b's flips (the P5b-a gate, #242; the P5b-b gate, #254; the P5b-c flip, #312) compile every feature on every
# target, and P20b's adds garbage collection: every guest runs on the compiled runners too, the GC kernels of the
# p20b-gc cells among them.
COMPILED_FEATURES = INTERPRETER_FEATURES
WAMR_GC_FEATURES = BASE_FEATURES | GC_FEATURES | frozenset(("function-references",))


# The wasmtime row's arguments (RUNNERS says why), which P5b's row takes too.
WASMTIME_EXPLICIT = ("-W", "timeout=86400s", "-O", "memory-reservation=0", "-O", "memory-guard-size=0")

ISOLINE_BINARY = "benchmarks/isoline-benchmark"
WAMR_BINARY = "benchmarks/wamr/wamr-{variant}/isoline-benchmark-wamr"

# The runner table. Adding a runner is adding a row. The blocking rows are the dispatch each build ships: tail
# calls under Clang and under GCC 15 and later (GCC 16 here), the threaded dispatch under GCC 14 and earlier; Switch
# is MSVC's, over the WAMR built alike. A dispatch no build makes its best (bestDispatch()) is published only.
RUNNERS = (
    Runner("isoline-interpreter-tailcall", "isoline", "clang", ("--engine", "interpreter", "--dispatch", "tailcall"),
           ("blocking",), INTERPRETER_FEATURES),
    Runner("isoline-interpreter-tailcall-gcc", "isoline", "gcc", ("--engine", "interpreter", "--dispatch", "tailcall"),
           ("blocking",), INTERPRETER_FEATURES),
    Runner("isoline-interpreter-threaded", "isoline", "clang", ("--engine", "interpreter", "--dispatch", "threaded"),
           ("published",), INTERPRETER_FEATURES),
    Runner("isoline-interpreter-threaded-gcc", "isoline", "gcc", ("--engine", "interpreter", "--dispatch", "threaded"),
           ("published",), INTERPRETER_FEATURES),
    Runner("isoline-interpreter-threaded-gcc14", "isoline", "gcc14",
           ("--engine", "interpreter", "--dispatch", "threaded"), ("blocking",), INTERPRETER_FEATURES),
    Runner("isoline-interpreter-switch", "isoline", "clang", ("--engine", "interpreter", "--dispatch", "switch"),
           ("published",), INTERPRETER_FEATURES),
    Runner("isoline-interpreter-switch-gcc", "isoline", "gcc", ("--engine", "interpreter", "--dispatch", "switch"),
           ("published",), INTERPRETER_FEATURES),
    Runner("isoline-interpreter-switch-msvc", "isoline", "msvc", ("--engine", "interpreter", "--dispatch", "switch"),
           ("blocking",), INTERPRETER_FEATURES, against="wamr-contour-msvc"),
    Runner("isoline-reference", "isoline", "clang", ("--engine", "reference"), ("information",),
           INTERPRETER_FEATURES),
    # The interpreter's debug code under an attached debugger whose one breakpoint never hits: what debugging costs,
    # over isoline-reference and the production row above. No bar reads it; the instruction baseline holds its counts.
    Runner("isoline-interpreter-debug", "isoline", "clang",
           ("--engine", "interpreter", "--dispatch", "tailcall", "--debug"), ("information",), INTERPRETER_FEATURES),
    # The compiled engine, given the host CPU's features as an embedder would (isoline-benchmark probes them). It
    # compiles no SIMD before P5b, so it has no SIMD cell (COMPILED_FEATURES).
    Runner("isoline-compiled", "isoline", "clang", ("--engine", "compiled"), ("engine",), COMPILED_FEATURES),
    # The compiled engine on guard pages (P7), one row per published layout (isoline-benchmark --bounds, which
    # GuestRun.hpp's BoundsTable names): Wasmtime parity's 4 GiB reservation, every check elided, and the capped
    # layout's 32 MiB (Contour's memory cap), the index checked and the offset left to the 32 MiB guard.
    Runner("isoline-compiled-guard-parity", "isoline", "clang", ("--engine", "compiled", "--bounds", "guard-parity"),
           ("engine",), COMPILED_FEATURES),
    Runner("isoline-compiled-guard-capped", "isoline", "clang", ("--engine", "compiled", "--bounds", "guard-capped"),
           ("engine",), COMPILED_FEATURES),
    Runner("wamr-contour", "wamr", "clang", ("contour",), ("baseline",), BASE_FEATURES),
    Runner("wamr-contour-msvc", "wamr", "msvc", ("contour",), ("baseline",), BASE_FEATURES),
    Runner("wamr-classic", "wamr", "clang", ("classic",), ("information",), BASE_FEATURES),
    Runner("wamr-default", "wamr", "clang", ("default",), ("information",), BASE_FEATURES),
    # P20's interpreter bar (D13): the pinned WAMR's fast interpreter built with GC (Contour's options with
    # WAMR_BUILD_GC on, benchmarks/wamr/GcOptions.cmake), the baseline of the GC kernels alone.
    Runner("wamr-gc", "wamr", "clang", ("gc",), ("baseline",), WAMR_GC_FEATURES),
    # Like for like with the compiled engine's Production mode, whose loops and calls poll for an interrupt:
    # epoch interruption, armed by a timeout no guest reaches (Wasmtime's fuel would be Deterministic mode's).
    # And like for like with its explicit bounds checks and their Spectre mitigation (P5 has no guard mode): no
    # virtual reservation and no guard pages, so that Cranelift checks every access too and masks the checked
    # address to null under misspeculation, as the compiled engine clamps it. Signals-based traps stay on: Wasmtime
    # refuses its heap Spectre masking without them, and its masked out-of-bounds access traps through the null
    # page. Guard mode is P7's comparison.
    Runner("wasmtime", "wasmtime", "", WASMTIME_EXPLICIT, ("baseline",), EVERY_FEATURE),
    # P5b's baseline (docs/design/p5b-compiler-language-completion.md D20): the row above with every P5b feature
    # pinned on, by the lock's wasmtime.flags.p5b-features. The P5b cells' Wasmtime bar is over it (CELL_GATES).
    Runner("wasmtime-p5b", "wasmtime", "", WASMTIME_EXPLICIT, ("baseline",), EVERY_FEATURE,
           lockFlags=("wasmtime.flags.p5b-features",)),
    # Wasmtime in its default signals-based mode with each guard row's layout: its defaults on 64-bit hosts
    # (4 GiB reserved, a 32 MiB guard), named so that the row does not move with them; and the capped layout,
    # 32 MiB reserved and nothing more for growth, the same guard. The guard rows' denominators.
    Runner("wasmtime-guard-parity", "wasmtime", "", ("-W", "timeout=86400s", "-O", "memory-reservation=4294967296",
                                                     "-O", "memory-guard-size=33554432"), ("baseline",), BASE_FEATURES),
    Runner("wasmtime-guard-capped", "wasmtime", "", ("-W", "timeout=86400s", "-O", "memory-reservation=33554432",
                                                     "-O", "memory-guard-size=33554432", "-O",
                                                     "memory-reservation-for-growth=0"), ("baseline",),
           BASE_FEATURES),
    # P20's compiled bar (D13): Wasmtime with GC and its default collector, Collector::Auto's choice, which Task 0
    # measured to be its copying collector, named so that the column does not move with the default; with the
    # wasmtime row's explicit bounds checks, as the compiled engine's are. Its null collector, which never
    # reclaims, is published beside it: a kernel that outgrows its heap fails there, as information.
    Runner("wasmtime-gc", "wasmtime", "", (*WASMTIME_EXPLICIT, "-W", "gc=y", "-C", "collector=copying"),
           ("baseline",), INTERPRETER_FEATURES),
    Runner("wasmtime-gc-null", "wasmtime", "", (*WASMTIME_EXPLICIT, "-W", "gc=y", "-C", "collector=null"),
           ("information",), INTERPRETER_FEATURES),
)


@dataclasses.dataclass(frozen=True)
class EngineBar:
    """One bar an engine row is held to over another row, on the shootout guests: its name in reports, the row
    held and the row it is over, its rule (a key of BAR_RULES: how the guests' ratios decide it), its limit, and
    its role (blocking: the merge gate reads it, as it reads every blocking row; published: reported only), the
    follow-up a published bar's miss is recorded with (never an exit status), and the machines whose runs the
    gate holds to it, as platform.machine() names them (empty: every machine's)."""
    name: str
    runner: str
    against: str
    rule: str
    limit: float
    role: str
    title: str
    followUp: str = ""
    machines: tuple = ()


# The machines whose compiled engine runs guard-page code, as platform.machine() names them: x86-64's (AMD64 on
# Windows) and arm64's (aarch64 on Linux, arm64 on macOS and Windows).
GUARD_PAGE_MACHINES = ("x86_64", "AMD64", "aarch64", "arm64")

# The engine bars. Adding a bar is adding a row. The floor (P5's plan): the compiled engine is at least as fast as
# the fast interpreter of its build over the shootout geomean. The Wasmtime bar: the owner's ruling (Task 19) holds
# it to P4's rule over WAMR, every shootout cell's ratio plus its A/A spread below 1.00, and blocking, overriding
# the plan's published bar.
ENGINE_BARS = (
    EngineBar("floor", "isoline-compiled", "isoline-interpreter-tailcall", "geomean", 1.00, "blocking", "Floor"),
    EngineBar("wasmtime", "isoline-compiled", "wasmtime", "cells", 1.00, "blocking", "Wasmtime bar"),
    # P7's plan (Task 19): guard pages are never slower than explicit checks, on each layout, over the shootout
    # geomean; a miss blocks. Over Wasmtime with the same layout the bars are published; P9 makes the capped one
    # Contour's gate, so a miss is recorded with that follow-up.
    EngineBar("guard-parity", "isoline-compiled-guard-parity", "isoline-compiled", "geomean", 1.00, "blocking",
              "Guard parity over explicit", machines=GUARD_PAGE_MACHINES),
    EngineBar("guard-capped", "isoline-compiled-guard-capped", "isoline-compiled", "geomean", 1.00, "blocking",
              "Guard capped over explicit", machines=GUARD_PAGE_MACHINES),
    EngineBar("wasmtime-guard-parity", "isoline-compiled-guard-parity", "wasmtime-guard-parity", "cells", 1.00,
              "published", "Wasmtime guard-parity bar"),
    EngineBar("wasmtime-guard-capped", "isoline-compiled-guard-capped", "wasmtime-guard-capped", "cells", 1.00,
              "published", "Wasmtime guard-capped bar",
              followUp="P9 makes this bar Contour's gate: the guard-capped engine is to be tuned until it is met"),
)


@dataclasses.dataclass(frozen=True)
class CellBar:
    """One bar of a cell gate: the row held, the row it is over, and its name in reports."""
    name: str
    runner: str
    against: str
    title: str


@dataclasses.dataclass(frozen=True)
class CellGate:
    """A phase's performance cells, gated one by one rather than over the shootout (P5b's D20): its name (what
    `run`, `report` and `gate` take with --cells), its report title, its guests, each a cell that is not met unless
    measured, the bars every cell is held to (P4's rule: its ratio plus its A/A spread below the limit), the metric
    that decides a cell (a name of CELL_METRICS; the others are published beside it), and the machines whose
    measurement of that metric decides it, as platform.machine() names them; elsewhere a cell is unmeasured."""
    name: str
    title: str
    guests: tuple
    bars: tuple
    metric: str
    machines: tuple
    limit: float = 1.00

    @property
    def runners(self):
        """The rows its bars read, each once, in the bars' order."""
        return tuple(dict.fromkeys(name for bar in self.bars for name in (bar.runner, bar.against)))


# P20's blocking GC kernels (D14): benchmarks/sources/gc/*.wat, each a guest of the gc group.
GC_KERNELS = ("gc-binary-trees", "gc-linked-list", "gc-array-sum", "gc-casts", "gc-i31", "gc-array-copy",
              "gc-struct-fields", "gc-vtable-dispatch", "gc-packed-strings", "gc-large-retained-heap")

# D20's two bars over each P5b cell: the Wasmtime bar, the compiled engine over Wasmtime with every P5b feature
# pinned on (match or beat it), and the floor, the compiled engine over the fast interpreter of its build (no
# slower), both under P4's rule. D20 asks no guard-page layout of the P5b cells: its baseline is the explicit row.
P5B_CELL_BARS = (
    CellBar("wasmtime", "isoline-compiled", "wasmtime-p5b", "Wasmtime bar"),
    CellBar("floor", "isoline-compiled", "isoline-interpreter-tailcall", "Floor"),
)

# The cell gates. Adding a phase's cells is adding a row. An arm64 cell is measured on Linux arm64 (the owner's
# ruling of 2026-12-09, D20) and decided by its callgrind instruction count there, as an x86-64 cell is on the
# reference machine (the owner's ruling of 2026-12-14): `Benchmark arm64` counts it on ubuntu-24.04-arm and
# publishes its wall clock beside it; Apple Silicon numbers are not a verdict.
CELL_GATES = (
    CellGate("p5b-a", "P5b-a cells (D20)", ("tailcall-threaded-interpreter", "tailcall-mutual", "callref-dispatch",
                                            "wide-bignum-mul"), P5B_CELL_BARS, "instructions", ("aarch64",)),
    CellGate("p5b-b", "P5b-b cells (D20)", ("eh-deep-throw", "eh-no-throw", "eh-cxx-expressions"), P5B_CELL_BARS,
             "instructions", ("aarch64",)),
    CellGate("p5b-c", "P5b-c cells (D20, D28)", ("simd-convert-unsigned", "simd-fir", "simd-i64-arith",
                                                 "simd-i8-shift", "simd-mandelbrot", "simd-matmul-f32",
                                                 "simd-memchr", "simd-popcount", "simd-relaxed-dot",
                                                 "simd-relaxed-madd", "simd-transpose-shuffle",
                                                 "sightglass-blake3-simd", "sightglass-intgemm-simd"),
             P5B_CELL_BARS, "instructions", ("aarch64",)),
    # P20's (D13), over its blocking rows, the ten GC kernels of D14, frozen at Task 18: the interpreter bar
    # (P20a), the fast interpreter strictly below WAMR's with GC, and the compiled bar (P20b), the compiled engine
    # at most Wasmtime's with GC; both on the reference machine, x86-64, by instruction count. A cell whose
    # column was not measured (wamr-gc before its build ran, the compiled engine before P20b) is unmeasured.
    CellGate("p20a-gc", "P20a GC cells (D13 interpreter bar)", GC_KERNELS,
             (CellBar("wamr-gc", "isoline-interpreter-tailcall", "wamr-gc", "WAMR GC bar"),), "instructions",
             ("x86_64",)),
    CellGate("p20b-gc", "P20b GC cells (D13 compiled bar)", GC_KERNELS,
             (CellBar("wasmtime-gc", "isoline-compiled", "wasmtime-gc", "Wasmtime GC bar"),), "instructions",
             ("x86_64",)),
)

# The runner every table's ratios are over: Contour's WAMR, which ships.
TABLE_BASELINE = "wamr-contour"
# The bar (spec §9, as the owner ruled in Task 19b): every blocking row strictly below it on each shootout guest,
# its ratio plus its A/A spread. Published, never an exit status: the merge gate reads it.
BAR = 1.00
# The A/A spread a runner's two medians may differ by before the run is repeated.
AA_SPREAD_LIMIT = 0.02
AA_VERDICT_REPEAT = "repeat on a quieter machine"
AA_VERDICT_OK = "ok"
# What each runner's t(N) - t(0) is calibrated to take, in seconds.
TARGET_SECONDS = 1.0
# The iterations every runner runs a guest at once, so that their checksums can be compared (each runner's
# own N differs).
CHECKSUM_ITERATIONS = 3
# The fewest shootout guests the bar is computed over: all of them. A run of fewer (a subset, or a baseline
# that refused some) gets no bar verdict.
BAR_MINIMUM_SHOOTOUT_GUESTS = 19
# Where the calibrated N per guest and runner is committed, for --pinned-n.
PINNED_ITERATIONS = BENCHMARKS / "pinned-iterations.json"
# The calibration's probe grows until t(probe) - t(0) reaches this, in seconds.
CALIBRATION_SECONDS = 0.1
# The exit status of a run whose A/A spread says the machine was not quiet.
EXIT_REPEAT = 3
# The exit status of a run that wrote its benchmark.json, but with guests that failed or verdicts that raised.
EXIT_INCOMPLETE = 4
# The exit statuses of `gate`: a blocking engine bar missed, or one left unmeasured (and none missed).
EXIT_MISSED = 5
EXIT_UNMEASURED = 6
# The guest the host→guest call round trip runs, at 0 iterations: run(0) does its setup alone.
CALLS_GUEST = "micro-loop.wasm"
# The iterations a guest runs under callgrind where no counter of the runners compared asks for more
# (guestIterations()), and the spread of its instruction count allowed.
INSTRUCTION_ITERATIONS = 1
INSTRUCTION_TOLERANCE = 0.01
# The runner kinds callgrind counts: Isoline's engines, WAMR's interpreters and Wasmtime (its compiler on the
# calling thread, at a sized N: counterOf()).
INSTRUCTION_KINDS = ("isoline", "wamr", "wasmtime")
# The runner kinds whose command line calls run() once: no host→guest call round trip, no call row.
SINGLE_CALL_KINDS = ("wasmtime",)
# The host→guest call row of the instruction counts: run(0) of CALLS_GUEST called CALL_INSTRUCTION_INVOCATIONS
# more times in one process, per call. The call's whole work, not a kernel less its start: an instruction
# count of the round trip itself, so that a cost every call pays (a 64 KiB memset once did) fails --compare.
CALL_INSTRUCTION_ROW = "host-to-guest-call"
CALL_INSTRUCTION_INVOCATIONS = 1000
# The runners the first-fault row times (isoline-benchmark --measure first-fault, a process per sample): the
# compiled engine's explicit checks, which trap without a fault, and each guard row, whose access faults in its
# guard and is turned into the trap by the fault handler.
FIRST_FAULT_RUNNERS = ("isoline-compiled", "isoline-compiled-guard-parity", "isoline-compiled-guard-capped")
# The interleaved rounds of the first-fault row: a cold sample per runner and round.
FIRST_FAULT_ROUNDS = 30
# Runners of those kinds callgrind cannot run, and why.
INSTRUCTION_EXCLUDED = {
    "wamr-default": "its hardware bounds checks catch SIGSEGV, which valgrind's own handler does not pass on",
}
# The core every timed process is pinned to.
PIN_COMMAND = ("taskset", "-c", "{core}")


class Refused(Exception):
    """A pin does not hold: a guest or a patch is not the one its lock names, or a runner misbehaved."""


# ---- the locks -------------------------------------------------------------------------------------------

def readLock(path):
    """The `key = value` rows of a lock file; '#' starts a comment."""
    rows = {}
    for line in pathlib.Path(path).read_text().splitlines():
        line = line.split("#", 1)[0].strip()
        if not line:
            continue
        key, separator, value = line.partition("=")
        if not separator:
            raise Refused(f"{path}: '{line}' is not a `key = value` row")
        rows[key.strip()] = value.strip()
    return rows


@dataclasses.dataclass(frozen=True)
class GuestGroup:
    """A group of guests, by their files' prefix: the title of its report table, whether a run takes it unasked
    (default) or only where --guests names the group or its guests (on-request: an information-only group too
    slow for every run, which --pinned-n then needs no N for), the valgrind tool that counts its
    instructions where valgrind counts a build's (Build.counter callgrind), and its standing: verdict (its A/A
    spreads decide whether a run is repeated, and a failure of one of its guests keeps a lane from the bar) or
    information (neither)."""
    name: str
    prefix: str
    title: str
    selection: str
    valgrindTool: str
    standing: str = "verdict"


# The guest groups. Adding a group is adding a row. The bar is the shootout's alone (barVerdict()). The
# JavaScript guests (QuickJS running Octane's Splay and Richards and a JSON round trip,
# tests/guests/quickjs/build-guest.sh) are information only, and counted by cachegrind: callgrind's shadow call
# stack grew by ~700 MB/s on the tail-call dispatch running QuickJS's interpreter loop (5.7 GB in 7 s), and
# cachegrind counts the same instructions without the call graph.
GUEST_GROUPS = (
    GuestGroup("shootout", "shootout-", "Shootout guests", "default", "callgrind"),
    GuestGroup("micro", "micro-", "Micro-kernels", "default", "callgrind"),
    GuestGroup("javascript", "js-", "JavaScript guests (QuickJS; information only)", "on-request", "cachegrind",
               "information"),
    # P5b's guests (docs/design/p5b-compiler-language-completion.md D20, D28, D29), one group per feature area:
    # measured where --guests names them, for the cells of P5b's gates (Tasks 9, 17 and 28), which add their bars.
    GuestGroup("simd", "simd-", "P5b SIMD kernels", "on-request", "callgrind"),
    GuestGroup("exceptions", "eh-", "P5b exception-handling guests", "on-request", "callgrind"),
    GuestGroup("tailcall", "tailcall-", "P5b tail-call kernels", "on-request", "callgrind"),
    GuestGroup("references", "callref-", "P5b typed function reference kernels", "on-request", "callgrind"),
    GuestGroup("wide", "wide-", "P5b wide-arithmetic kernels", "on-request", "callgrind"),
    GuestGroup("sightglass", "sightglass-", "P5b Sightglass SIMD guests", "on-request", "callgrind"),
    # P20's GC kernels (D14), measured where --guests or --cells names them; their bars are CELL_GATES' p20a-gc
    # and p20b-gc.
    GuestGroup("gc", "gc-", "P20 GC kernels", "on-request", "callgrind"),
)


def guestGroupOf(file):
    """The group of the guest @p file, by its prefix; Refused for a file no group's prefix starts."""
    for group in GUEST_GROUPS:
        if file.startswith(group.prefix):
            return group
    raise Refused(f"{file} is in no guest group: its name starts with none of "
                  f"{', '.join(group.prefix for group in GUEST_GROUPS)}")


@dataclasses.dataclass(frozen=True)
class Guest:
    """A guest of the lock: its file, its group (GUEST_GROUPS), its features, whether it uses SIMD."""
    file: str
    sha256: str
    features: str

    @property
    def name(self):
        return self.file.removesuffix(".wasm")

    @property
    def group(self):
        return guestGroupOf(self.file).name

    @property
    def simd(self):
        return "simd" in self.features.split(",")


# The suffixes of a guest's rows in the lock beside its hash row: its features, and the kernel it was built from
# with that kernel's SHA-256 (a frozen kernel: benchmarks/build-guests.sh).
GUEST_ATTRIBUTE_SUFFIXES = (".features", ".source", ".source-sha256")


def checkGuests(lock=GUESTS_LOCK, directory=GUESTS, sources=BENCHMARKS):
    """The guests of the lock, each checked against its pinned SHA-256, and its kernel (under @p sources), where it
    has one, against the kernel's; Refused for one that differs or is missing, and for a committed guest the lock
    does not name."""
    rows = readLock(lock)
    guests = []
    for key, value in rows.items():
        if key.endswith(GUEST_ATTRIBUTE_SUFFIXES):
            continue
        features = rows.get(f"{key}.features")
        if features is None:
            raise Refused(f"{lock}: {key} has no features row")
        path = pathlib.Path(directory) / key
        if not path.is_file():
            raise Refused(f"{path} is missing: the lock names it")
        actual = hashlib.sha256(path.read_bytes()).hexdigest()
        if actual != value:
            raise Refused(f"{path} is not the guest {lock} pins: its SHA-256 is {actual}, not {value}; "
                          "rebuild it with benchmarks/build-guests.sh")
        source = rows.get(f"{key}.source")
        if source is not None:
            kernel = pathlib.Path(sources) / source
            pinned = rows.get(f"{key}.source-sha256")
            if not kernel.is_file() or hashlib.sha256(kernel.read_bytes()).hexdigest() != pinned:
                raise Refused(f"{kernel} is not the kernel {lock} freezes for {key}: a frozen kernel is never "
                              "edited (P5b D20); a new kernel is a new guest")
        guestGroupOf(key)
        guests.append(Guest(key, value, features))
    named = {guest.file for guest in guests}
    for path in sorted(pathlib.Path(directory).glob("*.wasm")):
        if path.name not in named:
            raise Refused(f"{path} is not in {lock}")
    return guests


def checkWamrPatches(lock=WAMR_PATCHES_LOCK, directory=WAMR_PATCHES):
    """The pinned WAMR patches and the Contour commit they came from; Refused for a patch whose SHA-256 is
    not the pinned one, as ApplyPatches.cmake refuses it."""
    rows = readLock(lock)
    patches = rows.get("patches", "").split()
    if not patches:
        raise Refused(f"{lock} names no patches")
    hashes = {}
    for patch in patches:
        pinned = rows.get(f"sha256.{patch}")
        if pinned is None:
            raise Refused(f"{lock} pins no SHA-256 for {patch}")
        actual = hashlib.sha256((pathlib.Path(directory) / patch).read_bytes()).hexdigest()
        if actual != pinned:
            raise Refused(f"{patch} is not the patch {lock} pins: its SHA-256 is {actual}, not {pinned}")
        hashes[patch] = pinned
    return {"contour_commit": rows.get("contour.commit", ""), "patches": hashes}


# ---- the statistics --------------------------------------------------------------------------------------

def pairedDifferenceMedian(pairs):
    """The median of t(N) - t(0) over the (t(N), t(0)) pairs."""
    return statistics.median(timeN - time0 for timeN, time0 in pairs)


def coldStart(pairs):
    """The median t(0) of the pairs: the cold-start row."""
    return statistics.median(time0 for _, time0 in pairs)


def iterationsFor(perIteration, target=TARGET_SECONDS):
    """The N whose kernel time per iteration perIteration (seconds) reaches target: at least 1."""
    return max(1, math.ceil(round(target / perIteration, 9)))


def aaSpread(first, second):
    """How far apart two medians of the same runner are, relative to their mean; infinite where either median is
    zero or less, which measured the noise of a process start rather than the kernel (validSpread() is then
    false, and the cell it enters is invalid, never the quietest)."""
    if first <= 0 or second <= 0:
        return math.inf
    return abs(first - second) / ((first + second) / 2)


def validSpread(spread):
    """Whether an A/A spread of aaSpread() came from two positive medians."""
    return math.isfinite(spread)


def aaVerdict(spreads):
    """{runner: (worst spread, verdict)} for {runner: [spread per guest]}: ok below AA_SPREAD_LIMIT, else
    the run is to be repeated."""
    verdicts = {}
    for runner, values in spreads.items():
        worst = max(values) if values else 0.0
        verdicts[runner] = (worst, AA_VERDICT_OK if worst < AA_SPREAD_LIMIT else AA_VERDICT_REPEAT)
    return verdicts


def groupNamed(name):
    """The guest group named @p name (GUEST_GROUPS)."""
    return next(group for group in GUEST_GROUPS if group.name == name)


def hasVerdictStanding(guest):
    """Whether the guest named @p guest (a name or a file) counts towards a run's verdicts (GuestGroup.standing):
    a guest of an information-only group does not, and one of no group (not of the lock) does."""
    return all(group.standing == "verdict" for group in GUEST_GROUPS if guest.startswith(group.prefix))


def spreadsOf(kernels, runners):
    """{runner: [A/A spread per guest it ran]} of the kernels of a run, the guests of a verdict-standing group
    alone: an information-only guest's spread never asks for a repeat."""
    return {r.name: [e["runners"][r.name]["aa_spread"] for e in kernels.values()
                     if groupNamed(e["group"]).standing == "verdict" and r.name in e["runners"]
                     and "aa_spread" in e["runners"][r.name]]
            for r in runners}


def worstSpread(kernel):
    """The worst A/A spread over the runners of one guest's measurement."""
    return max((entry.get("aa_spread", 0.0) for entry in kernel["runners"].values()), default=0.0)


def validKernel(kernel):
    """Whether every runner of one guest's measurement has a positive time per iteration and a valid A/A spread:
    a measurement a re-run may replace, and one that may replace another."""
    return all(entry["per_iteration"] > 0 and validSpread(entry.get("aa_spread", 0.0))
               for entry in kernel["runners"].values())


def mergeRuns(base, reruns):
    """A benchmark.json of @p base with the guests @p reruns (benchmark.json results of the same runners, or
    Refused)
    measured again spliced in: a guest's valid re-measurement (validKernel()) replaces its measurement where
    that is invalid or its worst A/A spread is larger, in the order given; an invalid one never does. The A/A verdicts and the bar are computed again over the merged
    kernels, and `merged` records, per guest, which input its numbers come from (0 the base, i the i-th
    re-run)."""
    merged = json.loads(json.dumps(base))
    sources = {guest: 0 for guest in merged["kernels"]}
    for index, rerun in enumerate(reruns, start=1):
        if rerun["runners"] != base["runners"]:
            raise Refused(f"re-run {index} ran other runners than the base: {rerun['runners']}")
        for guest, kernel in rerun["kernels"].items():
            if guest not in merged["kernels"]:
                raise Refused(f"re-run {index} measured {guest}, which the base has no row for")
            current = merged["kernels"][guest]
            if validKernel(kernel) and (not validKernel(current) or worstSpread(kernel) < worstSpread(current)):
                merged["kernels"][guest] = kernel
                sources[guest] = index
    runners = [runnerNamed(name) for name in merged["runners"]]
    merged["aa"] = aaVerdict(spreadsOf(merged["kernels"], runners))
    merged["bar"] = barVerdict(merged["kernels"], runners)
    merged["merged"] = sources
    return merged


def barWithRoundTrip(gate):
    """The bar of a benchmark.json's @p gate (barVerdict(), with `round_trip` as commandCalls() adds it) over the
    shootout guests and the round trip: met where both are for every blocking row, missed where either misses,
    and None (no verdict) where the guests leave none or the round trip was not measured for every blocking
    row that ran."""
    if gate["met"] is False:
        return False
    roundTrip = gate.get("round_trip") or {}
    blocking = [name for name, row in gate["rows"].items() if row["role"] == "blocking"]
    cells = [roundTrip.get(name) for name in blocking]
    if any(cell is not None and not cell["met"] for cell in cells):
        return False
    if gate["met"] is None or any(cell is None for cell in cells):
        return None
    return True


def geomean(ratios):
    """The geometric mean of the ratios."""
    ratios = list(ratios)
    return math.exp(sum(math.log(ratio) for ratio in ratios) / len(ratios))


def runnerNamed(name):
    """The row of the runner named name."""
    for runner in RUNNERS:
        if runner.name == name:
            return runner
    raise Refused(f"unknown runner '{name}'; the runners are {', '.join(r.name for r in RUNNERS)}")


def ratiosOver(kernels, runner, baseline, group="shootout"):
    """{guest: runner's time per iteration / baseline's} over the guests of group both ran; kernels is
    {guest: {"group": …, "runners": {runner: {"per_iteration": seconds}}}}. A guest where either time is not
    positive (validCell()) maps to None: it has no ratio, only a cell to measure again."""
    ratios = {}
    for guest, entry in kernels.items():
        if entry["group"] != group:
            continue
        times = entry["runners"]
        if runner in times and baseline in times:
            ratios[guest] = (times[runner]["per_iteration"] / times[baseline]["per_iteration"]
                             if validCell(entry, runner, baseline) else None)
    return ratios


def validCell(entry, runner, baseline):
    """Whether both runners' times per iteration in one guest's @p entry are positive, and so are the repeat's
    (validSpread()): a paired difference t(N) - t(0) whose median is zero or less, in either series, measured the
    noise of a process start, not the kernel."""
    times = entry["runners"]
    return all(times[name]["per_iteration"] > 0 and validSpread(times[name].get("aa_spread", 0.0))
               for name in (runner, baseline))


def cellSpread(entry, runner, baseline):
    """The A/A spread a ratio of @p runner over @p baseline in one guest's @p entry carries: the larger of the
    two runners' own (0 where a run measured none)."""
    times = entry["runners"]
    return max(times[runner].get("aa_spread", 0.0), times[baseline].get("aa_spread", 0.0))


def underLimit(ratio, spread, limit):
    """P4's verdict, the owner's ruling for every bar: a @p ratio meets @p limit only where it stays strictly below
    it with its A/A @p spread added, so noise never counts in the measured runner's favour."""
    return ratio + spread < limit


def cellsOver(kernels, ratios, runner, baseline, limit):
    """{guest: cell} of @p ratios (ratiosOver()), P4's cell: its ratio, its A/A spread (cellSpread()) and whether
    the two together are below @p limit. A time per iteration of zero or less is a measurement error, not a
    speed: its cell is invalid, to be measured again, counts as missed, and stays out of the geomean and the worst
    cell."""
    cells = {}
    for guest, ratio in sorted(ratios.items()):
        spread = cellSpread(kernels[guest], runner, baseline)
        if ratio is None:
            cells[guest] = {"ratio": None, "spread": spread, "met": False, "invalid": True}
        else:
            cells[guest] = {"ratio": ratio, "spread": spread, "met": underLimit(ratio, spread, limit)}
    return cells


def summaryOf(cells):
    """What a row of @p cells reports beside them: how many, the geomean and the worst cell (by its ratio plus its
    spread) over the valid ones, and the invalid ones."""
    valid = {guest: cell for guest, cell in cells.items() if not cell.get("invalid")}
    worst = max(valid, key=lambda guest: valid[guest]["ratio"] + valid[guest]["spread"], default=None)
    return {"guests": len(cells), "geomean": geomean(cell["ratio"] for cell in valid.values()) if valid else None,
            "worst": worst, "cells": cells,
            "invalid": sorted(guest for guest, cell in cells.items() if cell.get("invalid"))}


@dataclasses.dataclass(frozen=True)
class BarRule:
    """How an engine bar's cells decide it (decide(row, limit), row as summaryOf() makes it), how the report
    states the rule and its numbers (describe(row, limit)), and which of a bar's instruction ratios ({guest:
    ratio}) are misses at a target (misses(ratios, target): [(guest or "geomean", ratio)])."""
    decide: object
    describe: object
    misses: object


def describeWorst(row):
    """A row's geomean and worst cell, as the report states them."""
    worst = row["cells"][row["worst"]]
    return (f"geomean {row['geomean']:.4f}, worst {row['worst']} at {worst['ratio']:.4f} "
            f"(+{worst['spread'] * 100:.1f} % A/A)")


# The rules an engine bar is decided by. Adding a rule is adding a row.
BAR_RULES = {
    # Every cell: P4's bar, each shootout guest's ratio plus its A/A spread below the limit.
    "cells": BarRule(
        decide=lambda row, limit: all(cell["met"] for cell in row["cells"].values()),
        describe=lambda row, limit: f"every shootout guest below {limit:.2f}, its ratio plus its A/A spread: "
                                    f"{describeWorst(row)}",
        misses=lambda ratios, target: [(guest, ratio) for guest, ratio in ratios.items() if ratio >= target]),
    # The geomean over the shootout guests at or below the limit, every cell valid.
    "geomean": BarRule(
        decide=lambda row, limit: not row["invalid"] and row["geomean"] is not None and row["geomean"] <= limit,
        describe=lambda row, limit: f"geomean {row['geomean']:.4f} at or below {limit:.2f} over "
                                    f"{row['guests'] - len(row['invalid'])} shootout guests",
        misses=lambda ratios, target: [("geomean", value) for value in [geomean(ratios.values())] if value >= target]
        if ratios else []),
}


def barVerdict(kernels, runners, minimum=BAR_MINIMUM_SHOOTOUT_GUESTS):
    """The bar over the shootout guests (the owner's ruling): every blocking row below 1.00 on each guest, a cell
    counting only where its ratio over the row's baseline plus its A/A spread is below BAR. Each dispatch row
    (blocking or published) gets its cells, its geomean and its worst cell; a blocking row is met where every
    cell is. Each engine bar (ENGINE_BARS) whose engine ran gets the same, decided by its rule (BAR_RULES). The
    bar is met where every blocking row and every blocking engine bar run is. Micro-kernels do not enter; a guest
    the baseline did not run (the SIMD one) has no cell. A row with cells in fewer than minimum shootout guests
    gets no verdict, and the verdict says why ("refused"); so does a row whose baseline did not run, but a
    dispatch row that ran as an engine bar's baseline alone."""
    names = {r.name for r in runners}
    result = {"bar": BAR, "minimum": minimum, "rows": {}, "engines": {}, "met": None, "refused": []}
    baselinesOnly = {bar.against for bar in ENGINE_BARS if bar.runner in names}
    for runner in runners:
        role = next((role for role in ("blocking", "published") if role in runner.roles), None)
        if role is None:
            continue
        if runner.against not in names:
            if runner.name not in baselinesOnly:
                result["refused"].append(f"{runner.name}: its baseline {runner.against} did not run")
            continue
        ratios = ratiosOver(kernels, runner.name, runner.against)
        if len(ratios) < minimum:
            result["refused"].append(f"{runner.name} has ratios over {len(ratios)} shootout guests, fewer than "
                                     f"the {minimum} the bar is computed over")
            continue
        row = summaryOf(cellsOver(kernels, ratios, runner.name, runner.against, BAR))
        result["rows"][runner.name] = {"role": role, "against": runner.against, **row,
                                       "met": all(cell["met"] for cell in row["cells"].values())}
    for bar in ENGINE_BARS:
        if bar.runner not in names:
            continue
        if bar.against not in names:
            result["refused"].append(f"{bar.name}: its baseline {bar.against} did not run")
            continue
        ratios = ratiosOver(kernels, bar.runner, bar.against)
        if len(ratios) < minimum:
            result["refused"].append(f"{bar.name}: {bar.runner} has ratios over {len(ratios)} shootout guests, "
                                     f"fewer than the {minimum} the bar is computed over")
            continue
        row = summaryOf(cellsOver(kernels, ratios, bar.runner, bar.against, bar.limit))
        result["engines"][bar.name] = {"runner": bar.runner, "against": bar.against, "rule": bar.rule,
                                       "limit": bar.limit, "role": bar.role, "title": bar.title,
                                       "follow_up": bar.followUp, **row,
                                       "met": BAR_RULES[bar.rule].decide(row, bar.limit)}
    blocking = [row["met"] for rows in (result["rows"], result["engines"]) for row in rows.values()
                if row["role"] == "blocking"]
    if blocking and not result["refused"]:
        result["met"] = all(blocking)
    elif blocking:
        result["met"] = False if not all(blocking) else None
    return result


def machineOf(result):
    """The machine a benchmark.json was measured on, as platform.machine() names it (None where unrecorded)."""
    return result.get("provenance", {}).get("machine", {}).get("machine")


def cellGateNamed(name):
    """The cell gate named @p name (CELL_GATES), or Refused."""
    for gate in CELL_GATES:
        if gate.name == name:
            return gate
    raise Refused(f"unknown cell gate '{name}'; the cell gates are {', '.join(g.name for g in CELL_GATES)}")


def wallClockCell(result, bar, guest):
    """@p bar's wall-clock cell on @p guest in @p result (a benchmark.json `run --cells` wrote): its ratio of the
    times per iteration and the A/A spread it carries; unmeasured, with why, where the guest or either row was not
    measured, a time is not positive (validCell()), no A/A run measured a spread, or the spread says the machine was
    not quiet."""
    entry = result.get("kernels", {}).get(guest)
    if entry is None or not {bar.runner, bar.against} <= entry["runners"].keys():
        failure = result.get("failed", {}).get(guest)
        return {"state": "unmeasured", "why": f"failed: {failure}" if failure else
                f"{guest} was not measured on {bar.runner} and {bar.against}"}
    if not validCell(entry, bar.runner, bar.against):
        return {"state": "unmeasured", "why": "a time per iteration is not positive: to be measured again"}
    times = entry["runners"]
    cell = {"ratio": times[bar.runner]["per_iteration"] / times[bar.against]["per_iteration"],
            "spread": cellSpread(entry, bar.runner, bar.against)}
    if not all("aa_spread" in times[name] for name in (bar.runner, bar.against)):
        return {**cell, "state": "unmeasured", "why": "no A/A run"}
    if cell["spread"] >= AA_SPREAD_LIMIT:
        return {**cell, "state": "unmeasured", "why": f"the A/A spread is {AA_SPREAD_LIMIT * 100:.0f} % or more"}
    return cell


def instructionCell(counts, bar, guest):
    """@p bar's instruction-count cell on @p guest in @p counts (the JSON `instructions --json` wrote): the ratio of
    the two rows' instructions per kernel iteration, exact, so with no spread; unmeasured, with why, where either
    row has no count of the guest, or one that is not positive."""
    rows = counts.get("instructions", {})
    if not all(guest in rows.get(name, {}) for name in (bar.runner, bar.against)):
        return {"state": "unmeasured", "why": f"{guest} was not counted on {bar.runner} and {bar.against}"}
    if rows[bar.against][guest] <= 0:
        return {"state": "unmeasured", "why": f"{bar.against} counted no instructions of {guest}"}
    return {"ratio": rows[bar.runner][guest] / rows[bar.against][guest]}


@dataclasses.dataclass(frozen=True)
class CellMetric:
    """A measurement a cell gate reads its cells from: its name (CellGate.metric), what reports call it, the
    command line that writes its JSON (run with --cells GATE) and the option of `gate` and `report` that reads it,
    the cell of a bar on a guest it reads (cell(measurement, bar, guest): a ratio, with its spread where it has
    one, or an unmeasured state), a row's raw value of a guest (value(measurement, runner, guest), None where it
    has none), and the sentence saying where and when it was measured (source(measurement))."""
    name: str
    title: str
    command: str
    option: str
    cell: typing.Callable
    value: typing.Callable
    source: typing.Callable


def wallClockValue(result, runner, guest):
    """@p runner's time per iteration of @p guest in @p result, with its N, where measured."""
    row = result.get("kernels", {}).get(guest, {}).get("runners", {}).get(runner)
    return f"{formatPerIteration(row['per_iteration'])} (N {row['iterations']})" if row else None


def instructionValue(counts, runner, guest):
    """@p runner's instructions per kernel iteration of @p guest in @p counts, where counted."""
    count = counts.get("instructions", {}).get(runner, {}).get(guest)
    return f"{count:,}".replace(",", "'") if count is not None else None


# The metrics a cell gate decides its cells by (CellGate.metric) or publishes beside them. Adding one is adding a
# row: what measures it, which option of `gate` and `report` reads its JSON, and how its cells are read.
CELL_METRICS = {metric.name: metric for metric in (
    CellMetric("instructions", "callgrind instruction count", "instructions", "instructions", instructionCell,
               instructionValue,
               lambda counts: f"counted {counts.get('date', '')} on {machineOf(counts)}, an iteration less none"),
    CellMetric("wall-clock", "wall clock", "run", "json", wallClockCell, wallClockValue,
               lambda result: f"measured {result.get('date', '')} on {machineOf(result)}, {result.get('runs')} "
                              f"pairs per runner and guest"),
)}


def cellOf(measurements, gate, bar, guest):
    """One cell of @p gate in @p measurements ({metric name: its JSON, or None where not measured}): @p bar's ratio
    on @p guest by the gate's metric (CellGate.metric), and its state, met or missed by P4's rule (underLimit(), a
    spread of none where the metric has none); unmeasured, with why, where that metric was not measured, its cell is
    unmeasured (CellMetric.cell), or its machine is not one whose measurement decides the cell. An unmeasured cell
    is never met. The gate's other metrics are published beside it, under "published" ({metric name: its cell})."""
    metric = CELL_METRICS[gate.metric]
    published = {name: CELL_METRICS[name].cell(measurement, bar, guest)
                 for name, measurement in measurements.items() if name != gate.metric and measurement is not None}
    extra = {"published": published} if published else {}
    measurement = measurements.get(gate.metric)
    if measurement is None:
        return {"state": "unmeasured", "why": f"no {metric.title}: `benchmark.py {metric.command} --cells "
                f"{gate.name}` wrote none", **extra}
    cell = metric.cell(measurement, bar, guest)
    if "state" in cell:
        return {**cell, **extra}
    machine = machineOf(measurement)
    if machine not in gate.machines:
        return {**cell, "state": "unmeasured", "why": f"measured on {machine}: the {metric.title} decides this cell "
                f"on {', '.join(gate.machines)} alone", **extra}
    met = underLimit(cell["ratio"], cell.get("spread", 0.0), gate.limit)
    return {**cell, "state": "met" if met else "missed", **extra}


def cellStates(measurements, gate):
    """{bar: {guest: cell}} of every cell of @p gate in @p measurements (cellOf())."""
    return {bar.name: {guest: cellOf(measurements, gate, bar, guest) for guest in gate.guests}
            for bar in gate.bars}


def ratioDetail(cell):
    """A cell's ratio, with its A/A spread where it carries one, and why it is unmeasured: what a report says of a
    cell beside its state."""
    parts = [f"{cell['ratio']:.4f}" + (f" +{cell['spread'] * 100:.1f} % A/A" if "spread" in cell else "")
             if "ratio" in cell else ""]
    return "; ".join(part for part in [*parts, cell.get("why", "")] if part)


def cellDetail(cell):
    """What the gate says of a cell beside its state: its ratio and spread where measured, why it is unmeasured,
    and each published metric's ratio (or why it has none)."""
    published = [f"{CELL_METRICS[name].title} {ratioDetail(other)}, published"
                 for name, other in cell.get("published", {}).items()]
    return "; ".join(part for part in (ratioDetail(cell), *published) if part)


def describeCell(cell):
    """A cell as the report states it: its state and ratioDetail()."""
    return f"{cell['state']} ({ratioDetail(cell)})"


def cellsMarkdown(measurements, gate):
    """The report of @p gate's cells in @p measurements ({metric name: its JSON, or None}): each cell's state per
    bar by the gate's metric, each published metric's ratios beside them, each row's raw value per metric, and the
    A/A verdicts of the wall-clock run."""
    states = cellStates(measurements, gate)
    counts = {state: sum(1 for cells in states.values() for cell in cells.values() if cell["state"] == state)
              for state in ("met", "missed", "unmeasured")}
    measured = {name: measurement for name, measurement in measurements.items() if measurement is not None}
    order = sorted(measured, key=lambda name: name != gate.metric)
    lines = [" ".join(f"{CELL_METRICS[name].title.capitalize()} {CELL_METRICS[name].source(measured[name])}, by "
                      f"`scripts/benchmark.py {CELL_METRICS[name].command} --cells {gate.name}`."
                      for name in order) or "Nothing measured.", "",
             f"**{gate.title}**: each cell's ratio, plus its A/A spread where it has one, below {gate.limit:.2f} "
             f"over each bar's row; "
             f"decided by {CELL_METRICS[gate.metric].title} on {', '.join(gate.machines)} alone"
             + "".join(f", {CELL_METRICS[name].title} published beside it" for name in order if name != gate.metric)
             + f". {counts['met']} met, {counts['missed']} missed, {counts['unmeasured']} unmeasured.", "",
             "| cell | " + " | ".join(f"{bar.title}: {bar.runner} over {bar.against}" for bar in gate.bars) + " |",
             "|---|" + "---|" * len(gate.bars)]
    for guest in gate.guests:
        lines.append(f"| {guest} | " + " | ".join(describeCell(states[bar.name][guest]) for bar in gate.bars) + " |")
    for name in order:
        metric = CELL_METRICS[name]
        if name != gate.metric:
            lines += ["", f"{metric.title.capitalize()}, published: each bar's ratio.", "",
                      "| cell | " + " | ".join(bar.title for bar in gate.bars) + " |",
                      "|---|" + "---:|" * len(gate.bars)]
            for guest in gate.guests:
                lines.append(f"| {guest} | " + " | ".join(
                    ratioDetail(states[bar.name][guest]["published"][name]) for bar in gate.bars) + " |")
        runners = gate.runners
        lines += ["", f"| guest ({metric.title}) | " + " | ".join(runners) + " |", "|---|" + "---:|" * len(runners)]
        for guest in gate.guests:
            lines.append(f"| {guest} | " + " | ".join(metric.value(measured[name], runner, guest) or "–"
                                                     for runner in runners) + " |")
    aa = (measured.get("wall-clock") or {}).get("aa")
    if aa:
        lines += ["", "| runner | worst A/A spread | verdict |", "|---|---:|---|"]
        for runner, (spread, verdict) in sorted(aa.items()):
            lines.append(f"| {runner} | {spread * 100:.2f} % | {verdict} |")
    return "\n".join(lines) + "\n"


def readMeasurements(arguments):
    """{metric name: its JSON} of the cell metrics (CELL_METRICS) whose option of @p arguments names a file that
    exists; None for the others, so that a gate is decided by what was measured and a missing one is unmeasured."""
    paths = {name: getattr(arguments, metric.option, "") for name, metric in CELL_METRICS.items()}
    return {name: json.loads(pathlib.Path(path).read_text()) if path and pathlib.Path(path).is_file() else None
            for name, path in paths.items()}


# ---- running ---------------------------------------------------------------------------------------------

class ProcessExecutor:
    """Runs a runner's command and returns its standard output; the real one, over subprocess."""

    def run(self, command):
        completed = subprocess.run(command, capture_output=True, text=True, check=False, stdin=subprocess.DEVNULL)
        if completed.returncode != 0:
            raise Refused(f"{shlex.join(command)} failed ({completed.returncode}): {completed.stderr.strip()}")
        return completed.stdout


def checksumOf(runner, output):
    """The checksum a runner printed, as an unsigned 64-bit number."""
    if runner.kind == "wasmtime":
        lines = [line for line in output.splitlines() if line.strip()]
        if not lines:
            raise Refused(f"{runner.name} printed no result")
        return int(lines[-1].strip()) & ((1 << 64) - 1)
    return int(json.loads(output)["checksum"])


def innerTimes(runner, output):
    """The load and invocation times a runner reported itself, in seconds; nothing for Wasmtime's CLI."""
    if runner.kind == "wasmtime":
        return None
    report = json.loads(output)
    return {"load": report["load_ns"] / 1e9, "invoke": report["invoke_ns"] / 1e9}


class Timer:
    """Times runners' processes with an injected clock, pinned to a core."""

    def __init__(self, commandOf, executor, clock, pin=()):
        self.commandOf = commandOf
        self.executor = executor
        self.clock = clock
        self.pin = tuple(pin)

    def time(self, runner, guest, iterations, invocations=1):
        """(seconds the process took, its standard output)."""
        command = list(self.pin) + self.commandOf(runner, guest, iterations, invocations)
        start = self.clock()
        output = self.executor.run(command)
        return self.clock() - start, output

    def calibrate(self, runner, guest):
        """The kernel's time per iteration: the probe doubles until t(probe) - t(0) reaches
        CALIBRATION_SECONDS."""
        time0, _ = self.time(runner, guest, 0)
        probe = 1
        while True:
            timeProbe, _ = self.time(runner, guest, probe)
            if timeProbe - time0 >= CALIBRATION_SECONDS or probe >= (1 << 30):
                return max(timeProbe - time0, 1e-9) / probe
            probe *= 2

    def pairs(self, runners, guest, iterations, runs, onPair=None):
        """runs rounds of (t(N), t(0)) pairs, each round timing every runner in turn (interleaved, so that a
        change of the machine's state between rounds falls on every runner alike); within a round the even
        rounds time N first, the odd ones 0 first. iterations is {runner: N}. Also each runner's checksum of
        its N, which must be the same every time: {runner: (pairs, checksum)}. onPair, where given, is called
        with {runner: [pairs so far]} after every runner's pair, so that a caller can keep them on disk."""
        pairs = {runner.name: [] for runner in runners}
        checksums = {runner.name: set() for runner in runners}
        for index in range(runs):
            for runner in runners:
                count = iterations[runner.name]
                if index % 2 == 0:
                    timeN, output = self.time(runner, guest, count)
                    time0, _ = self.time(runner, guest, 0)
                else:
                    time0, _ = self.time(runner, guest, 0)
                    timeN, output = self.time(runner, guest, count)
                checksums[runner.name].add(checksumOf(runner, output))
                pairs[runner.name].append((timeN, time0))
                if onPair is not None:
                    onPair(pairs)
        result = {}
        for runner in runners:
            if len(checksums[runner.name]) != 1:
                raise Refused(f"{runner.name} returned different checksums for {guest.name}: "
                              f"{sorted(checksums[runner.name])}")
            result[runner.name] = (pairs[runner.name], checksums[runner.name].pop())
        return result


def measureGuest(timer, runners, guest, runs, iterations=None, aa=True, target=TARGET_SECONDS, onPair=None):
    """One guest on every runner that runs it: each runner's N (calibrated to target, TARGET_SECONDS by default,
    unless iterations gives it: a number for every runner, or {runner: N}), the interleaved pairs, the median,
    the time per iteration, the cold start and the A/A spread; and a check that every runner's checksum at
    CHECKSUM_ITERATIONS agrees. onPair(series, pairs) is called after every pair (Timer.pairs()), series
    "first" or "repeat" (the A/A run)."""
    runners = [r for r in runners if r.runs(guest)]
    checksums = {r.name: checksumOf(r, timer.time(r, guest, CHECKSUM_ITERATIONS)[1]) for r in runners}
    if len(set(checksums.values())) > 1:
        raise Refused(f"the runners disagree on {guest.name}'s checksum at {CHECKSUM_ITERATIONS} iterations: "
                      f"{checksums}")
    if iterations is None:
        counts = {r.name: iterationsFor(timer.calibrate(r, guest), target) for r in runners}
    elif isinstance(iterations, dict):
        missing = [r.name for r in runners if r.name not in iterations]
        if missing:
            raise Refused(f"no pinned N for {guest.name} on {', '.join(missing)}")
        counts = {r.name: iterations[r.name] for r in runners}
    else:
        counts = {r.name: iterations for r in runners}
    entry = {"group": guest.group, "simd": guest.simd, "checksum": checksums[runners[0].name] if runners else None,
             "runners": {}}
    def onSeries(name):
        return (lambda pairs: onPair(name, pairs)) if onPair is not None else None
    series = timer.pairs(runners, guest, counts, runs, onSeries("first"))
    repeat = timer.pairs(runners, guest, counts, runs, onSeries("repeat")) if aa else None
    for runner in runners:
        pairs, checksum = series[runner.name]
        median = pairedDifferenceMedian(pairs)
        row = {"iterations": counts[runner.name], "pairs": pairs, "median": median,
               "per_iteration": median / counts[runner.name], "cold_start": coldStart(pairs),
               "checksum": checksum}
        if repeat is not None:
            row["aa_spread"] = aaSpread(median, pairedDifferenceMedian(repeat[runner.name][0]))
        entry["runners"][runner.name] = row
    return entry


def pinnedIterations(kernels):
    """{guest: {runner: N}} of a run's kernels: what --write-pinned-n commits and --pinned-n reads back."""
    return {guest: {runner: row["iterations"] for runner, row in entry["runners"].items()}
            for guest, entry in sorted(kernels.items())}


@functools.cache
def lockedFlagsOf(lock, keys):
    """The flags the rows @p keys of @p lock (scripts/tools.lock) name, split as a shell would, in order; Refused
    for a key the lock has no row for."""
    rows = readLock(lock)
    missing = [key for key in keys if key not in rows]
    if missing:
        raise Refused(f"{lock} has no row {', '.join(missing)}")
    return tuple(flag for key in keys for flag in shlex.split(rows[key]))


def lockedFlags(runner, lock=TOOLS_LOCK):
    """The flags @p runner takes from the lock (Runner.lockFlags), after its own arguments."""
    return lockedFlagsOf(lock, runner.lockFlags) if runner.lockFlags else ()


def commandFactory(trees, wasmtime):
    """How each runner's command is formed, from the build trees ({build: directory}) and Wasmtime's path."""

    def commandOf(runner, guest, iterations, invocations, extra=()):
        """The command of @p runner on @p guest; @p extra, a counter's runner arguments, follows its own."""
        path = str(GUESTS / guest.file)
        if runner.kind == "wasmtime":
            if invocations != 1:
                raise Refused("Wasmtime's command line calls run() once")
            return [str(wasmtime), "run", *runner.arguments, *lockedFlags(runner), *extra, "-C", "cache=n",
                    "--invoke", "run", path, str(iterations)]
        tree = pathlib.Path(trees[runner.build])
        build = buildNamed(runner.build)
        if runner.kind == "isoline":
            command = [str(tree / (ISOLINE_BINARY + build.suffix)), path, str(iterations), *runner.arguments,
                       *extra]
        else:
            command = [str(tree / (WAMR_BINARY.format(variant=runner.arguments[0]) + build.suffix)), path,
                       str(iterations), *extra]
        if invocations != 1:
            command += ["--invocations", str(invocations)]
        if build.launcher:
            command = [inTree(build.launcher, tree), *command]
        if build.unsetEnvironment:
            command = ["env", *(part for name in build.unsetEnvironment for part in ("-u", name)), *command]
        return command

    return commandOf


def toolVersion(build, command):
    """The first line @p command prints where @p build runs it (its banner: cl.exe prints it on standard error),
    or why there is none."""
    try:
        completed = subprocess.run(inBuild(build, [inTree(part, build.directory) for part in command]),
                                   capture_output=True, text=True, check=False)
    except OSError as error:
        return f"unavailable: {error}"
    lines = [line.strip() for line in (completed.stdout + completed.stderr).splitlines() if line.strip()]
    return lines[0] if lines else f"unavailable: {command[0]} printed nothing"


def compilerVersion(build, compiler):
    """The version of @p build's @p compiler: its --version under GCC and Clang, its banner under MSVC."""
    return toolVersion(build, [compiler] if build.family == "msvc" else [compiler, "--version"])


def provenance(guests):
    """What benchmark.json records besides the times: the machine, the flag table, every compiler's
    version, the guests' compiler and features, WAMR's source and patches."""
    guestLock = pathlib.Path(GUESTS_LOCK).read_text().splitlines()
    guestCompiler = next((line.split("=", 1)[1].strip() for line in guestLock if line.startswith("# compiler =")), "")
    tools = readLock(TOOLS_LOCK)
    return {
        "machine": {"system": platform.system(), "machine": platform.machine(), "processor": platform.processor()},
        "flags": [dataclasses.asdict(flag) for flag in FLAG_TABLE],
        "flags_used": {"compile": flagsFor("compile"), "link": flagsFor("link")},
        "compilers": {build.name: {"c": compilerVersion(build, build.cCompiler),
                                   "cxx": compilerVersion(build, build.cxxCompiler),
                                   **{name: toolVersion(build, command) for name, command in build.versions}}
                      for build in BUILDS},
        "guest_compiler": guestCompiler,
        "guests": {guest.file: {"sha256": guest.sha256, "features": guest.features} for guest in guests},
        "wamr": {"release": tools.get("wamr.release", ""), "commit": tools.get("wamr.commit", ""),
                 **checkWamrPatches()},
    }


# ---- the report ------------------------------------------------------------------------------------------

def formatSeconds(seconds):
    return f"{seconds * 1e3:.1f} ms"


def formatPerIteration(seconds):
    """A time per iteration, in the unit that keeps three digits."""
    for unit, scale in (("s", 1.0), ("ms", 1e-3), ("µs", 1e-6)):
        if seconds >= scale:
            return f"{seconds / scale:.3g} {unit}"
    return f"{seconds / 1e-9:.3g} ns"


def instructionsMarkdown(instructions, baseline):
    """The instruction-count table of a baseline-instructions.json: every guest's kernel count per runner, and
    its ratio over @p baseline's where that runner counted the guest."""
    runners = sorted(instructions)
    guests = sorted({guest for counts in instructions.values() for guest in counts})
    others = [f"{group.valgrindTool} for the {group.name} guests" for group in GUEST_GROUPS
              if group.valgrindTool != "callgrind"]
    counted = "callgrind's" + (f" ({'; '.join(others)})" if others else "")
    lines = ["### Instructions", "", f"{counted} instruction count of one run() iteration (1 iteration less 0), "
             f"and its ratio over {baseline}'s: deterministic, whatever the machine's load "
             "(`benchmark.py instructions`).", "",
             "| guest | " + " | ".join(runners) + " |", "|---|" + "---:|" * len(runners)]
    for guest in guests:
        reference = instructions.get(baseline, {}).get(guest)
        cells = []
        for runner in runners:
            count = instructions[runner].get(guest)
            if count is None:
                cells.append("–")
            elif reference and runner != baseline:
                cells.append(f"{count:,} ({count / reference:.2f}×)".replace(",", "'"))
            else:
                cells.append(f"{count:,}".replace(",", "'"))
        lines.append(f"| {guest} | " + " | ".join(cells) + " |")
    return lines + [""]


def engineBarMarkdown(row):
    """The report's line of an engine bar (barVerdict()'s `engines`): its rule and numbers, and its verdict."""
    head = f"**{row['title']}** ({row['role']}) {row['runner']} over {row['against']}"
    if row["worst"] is None:
        return f"{head}: no valid cell, missed."
    missed = sum(1 for cell in row["cells"].values() if not cell["met"])
    state = ("met" if row["met"] else
             f"missed, {missed} of {row['guests']} guests at or above {row['limit']:.2f} with their A/A spread")
    if row["invalid"]:
        state += f"; invalid, to be measured again: {', '.join(row['invalid'])}"
    if not row["met"] and row.get("follow_up"):
        state += f"; follow-up: {row['follow_up']}"
    return f"{head}: {BAR_RULES[row['rule']].describe(row, row['limit'])}, {state}."


def reportMarkdown(result, instructions=None):
    """The report of a benchmark.json: the bar, the shootout and micro tables (ratios over wamr-contour), the
    cold-start row, the A/A verdicts, the call round trip, the instruction counts (@p instructions, a
    baseline-instructions.json, where given) and the provenance."""
    kernels = result["kernels"]
    runners = result["runners"]
    gate = result["bar"]
    baseline = gate.get("baseline", TABLE_BASELINE)
    lines = [f"Measured {result.get('date', '')} on {result['provenance']['machine']['machine']}, "
             f"{result['runs']} pairs per runner and guest, by `scripts/benchmark.py run`.", ""]
    if "rows" in gate:
        verdict = {True: "met", False: "missed", None: "no verdict"}[barWithRoundTrip(gate)]
        lines.append(f"**Bar** (every blocking row below {gate['bar']:.2f} on each shootout guest and in the round "
                     f"trip, its ratio plus its A/A spread; every blocking engine bar): {verdict}.")
        roundTrip = gate.get("round_trip")
        if roundTrip is None:
            lines.append("**Round trip**: not measured (`scripts/benchmark.py calls`); without it the bar is met nowhere.")
        else:
            for name, cell in sorted(roundTrip.items()):
                lines.append(f"**Round trip** {name} over {cell['against']}: {formatCell(cell)}.")
        for name, row in gate["rows"].items():
            missed = sum(1 for cell in row["cells"].values() if not cell["met"])
            state = ("met" if row["met"] else f"missed in {missed} of {row['guests']}") if row["role"] == "blocking" \
                else "published"
            invalid = row.get("invalid", [])
            if invalid:
                state += f"; invalid, to be measured again: {', '.join(invalid)}"
            if row["worst"] is None:
                lines.append(f"**{row['role'].capitalize()} row** {name} over {row['against']}: no valid cell, "
                             f"{state}.")
                continue
            worst = row["cells"][row["worst"]]
            lines.append(f"**{row['role'].capitalize()} row** {name} over {row['against']}: geomean "
                         f"{row['geomean']:.4f} over {row['guests'] - len(invalid)} shootout guests, worst "
                         f"{row['worst']} at "
                         f"{worst['ratio']:.4f} (+{worst['spread'] * 100:.1f} % A/A), {state}.")
    for row in gate.get("engines", {}).values():
        lines.append(engineBarMarkdown(row))
    for refusal in gate.get("refused", []):
        lines.append(f"**No bar verdict**: {refusal}.")
    lines += ["", "Each cell is the median time per iteration (the median of t(N) - t(0), over the runner's own N, "
              f"in parentheses), and its ratio over {baseline}'s.", ""]
    for group in GUEST_GROUPS:
        members = {guest: entry for guest, entry in kernels.items() if entry["group"] == group.name}
        if not members and group.selection != "default":
            continue
        lines += [f"### {group.title}", "", "| guest | " + " | ".join(runners) + " |",
                  "|---|" + "---:|" * len(runners)]
        for guest, entry in sorted(members.items()):
            cells = []
            for runner in runners:
                row = entry["runners"].get(runner)
                if row is None:
                    cells.append("–")
                    continue
                cell = f"{formatPerIteration(row['per_iteration'])} (N {row['iterations']})"
                if baseline in entry["runners"] and runner != baseline:
                    cell += (f", {row['per_iteration'] / entry['runners'][baseline]['per_iteration']:.2f}×"
                             if validCell(entry, runner, baseline) else ", invalid")
                cells.append(cell)
            lines.append(f"| {guest} | " + " | ".join(cells) + " |")
        lines.append("")
    lines += ["### Cold start", "", "t(0): process start, load, lowering or compilation, and instantiation, the "
              "median over every guest's pairs.", "", "| runner | t(0) |", "|---|---:|"]
    for runner in runners:
        colds = [entry["runners"][runner]["cold_start"] for entry in kernels.values() if runner in entry["runners"]]
        if colds:
            lines.append(f"| {runner} | {formatSeconds(statistics.median(colds))} |")
    if result.get("aa"):
        lines += ["", "### A/A", "", "| runner | worst spread | verdict |", "|---|---:|---|"]
        for runner, (spread, verdict) in sorted(result["aa"].items()):
            lines.append(f"| {runner} | {spread * 100:.2f} % | {verdict} |")
    else:
        lines += ["", "No A/A run: these numbers are not checked for a quiet machine."]
    if result.get("calls"):
        lines += ["", "### Host → guest call round trip", "", "| runner | per call |", "|---|---:|"]
        for runner, perCall in sorted(result["calls"].items()):
            lines.append(f"| {runner} | {perCall * 1e9:.0f} ns |")
    if result.get("first_fault"):
        lines += ["", "### First fault", "", "Cold: a process's one out-of-bounds access, from the call's entry to "
                  "its trap returned (`scripts/benchmark.py faults`), the median and the slowest of its processes.",
                  "", "| runner | median | max |", "|---|---:|---:|"]
        for runner, row in result["first_fault"].items():
            lines.append(f"| {runner} | {row['median'] * 1e6:.1f} µs | {row['max'] * 1e6:.1f} µs |")
    if instructions:
        lines += [""] + instructionsMarkdown(instructions, baseline)
    flags = " ".join(f"`{flag['flag']}`" for flag in result["provenance"]["flags"])
    lines += ["", f"The flag table of every C and C++ build: {flags}.", ""]
    return "\n".join(lines)


def reportMarkers(cells=""):
    """The markers of the block a report writes: the run's (REPORT_BEGIN, REPORT_END), or the cell gate @p cells'
    own, so that both reports go into one document."""
    return (REPORT_BEGIN, REPORT_END) if not cells else (f"<!-- benchmark:{cells}:begin -->",
                                                         f"<!-- benchmark:{cells}:end -->")


def writeReport(doc, markdown, markers=(REPORT_BEGIN, REPORT_END)):
    """Replaces what doc holds between the @p markers (reportMarkers()) by markdown."""
    text = pathlib.Path(doc).read_text()
    opening, closing = markers
    begin = text.find(opening)
    end = text.find(closing)
    if begin < 0 or end < begin:
        raise Refused(f"{doc} has no {opening} … {closing} block")
    text = text[:begin + len(opening)] + "\n" + markdown + "\n" + text[end:]
    pathlib.Path(doc).write_text(text)


# ---- callgrind -------------------------------------------------------------------------------------------

def callgrindInstructions(output):
    """The instruction count of a callgrind output file's summary line."""
    for line in output.splitlines():
        if line.startswith("summary:") or line.startswith("totals:"):
            return int(line.split()[1])
    raise Refused("callgrind wrote no summary line")


def perfInstructions(output):
    """The user-space instruction count of a `perf stat -x,` output file's instructions:u row."""
    for line in output.splitlines():
        fields = line.split(",")
        if len(fields) > 2 and fields[2].startswith("instructions"):
            return int(fields[0])
    raise Refused("perf stat wrote no instructions row")


def kernelInstructions(atN, at0, iterations=INSTRUCTION_ITERATIONS):
    """The instructions of one kernel iteration: a run at @p iterations less one at 0, which leaves out the
    process start, the load and the lowering, over the iterations; rounded to a whole instruction."""
    if atN < at0:
        raise Refused(f"the run at {iterations} iterations counted fewer instructions ({atN}) than "
                      f"the one at 0 ({at0})")
    return round((atN - at0) / iterations)


@dataclasses.dataclass(frozen=True)
class Counter:
    """How a build's processes are counted: the command put in front of a runner's ({out}: the file it writes),
    how that file is read, and the iterations of a kernel row's counted run (a counter whose process start
    varies by a few hundred instructions runs more, so that the kernel's count is exact to well below 1 %).
    runnerArguments follow the runner's own; a counter sized to a kernel of sizedTo instructions runs each guest
    at as many iterations as reach it (iterationsOf()), at most maximum."""
    command: tuple
    read: object
    iterations: int
    runnerArguments: tuple = ()
    sizedTo: int = 0
    maximum: int = 0


# The instruction counters, by Build.counter: callgrind, exact, where valgrind runs the binary; the CPU's
# user-space instruction counter (perf) for one it cannot, as a Windows binary under wine. Its own process alone
# (--no-inherit): wine's helper processes are no part of the kernel.
INSTRUCTION_COUNTERS = {
    "callgrind": Counter(("valgrind", "--tool=callgrind", "--callgrind-out-file={out}"), callgrindInstructions,
                         INSTRUCTION_ITERATIONS),
    # The same instruction count without the call graph (and, with --cache-sim=no, without the cache model),
    # for a guest group whose call stack callgrind cannot keep (GuestGroup.valgrindTool): its out file's
    # summary line is the count, as callgrind's is.
    "cachegrind": Counter(("valgrind", "--tool=cachegrind", "--cache-sim=no", "--cachegrind-out-file={out}"),
                          callgrindInstructions, INSTRUCTION_ITERATIONS),
    "perf": Counter(("perf", "stat", "--no-inherit", "-x,", "-e", "instructions:u", "-o", "{out}"), perfInstructions,
                    10),
    # Wasmtime under callgrind: its JIT code checked as it is written, its compiler on the calling thread (a pool's
    # idle threads spin, which no kernel does), and N sized so that its start, which varies by some thousands of
    # instructions from one process to the next, is lost in the kernel's count.
    "callgrind-jit": Counter(("valgrind", "--tool=callgrind", "--smc-check=all-non-file",
                              "--callgrind-out-file={out}"), callgrindInstructions, 1,
                             runnerArguments=("-C", "parallel-compilation=n"), sizedTo=20_000_000, maximum=5_000),
}
# The counter of each runner kind that is not its build's (a runner without a build has none).
KIND_COUNTERS = {"wasmtime": "callgrind-jit"}


def counterOf(runner, guest):
    """The counter of @p guest's processes on @p runner: its kind's (KIND_COUNTERS), else its build's (counterFor())."""
    kind = KIND_COUNTERS.get(runner.kind)
    return INSTRUCTION_COUNTERS[kind] if kind else counterFor(buildNamed(runner.build), guest)


def iterationsOf(counter, guest, baseline):
    """The iterations @p counter counts @p guest's kernel at: its own, or for a sized counter as many as reach
    its kernel size by the smallest count of the guest in @p baseline (a baseline-instructions.json), at most its
    maximum; its own where the baseline has no count of the guest."""
    counts = [row[guest] for row in baseline.values() if row.get(guest, 0) > 0]
    if not counter.sizedTo or not counts:
        return counter.iterations
    return min(counter.maximum, max(1, math.ceil(counter.sizedTo / min(counts))))


def comparedRunners(runner, runners=RUNNERS):
    """The names of the runners of @p runners whose counts a ratio compares with @p runner's, directly or through
    another: each dispatch row (a blocking or published one) with the row it is over (Runner.against), each engine
    bar's runner with its (ENGINE_BARS), each cell bar's (CELL_GATES); @p runner among them, alone where nothing
    compares it."""
    names = {runner.name}
    pairs = [(r.name, r.against) for r in runners if {"blocking", "published"} & set(r.roles)]
    pairs += [(bar.runner, bar.against) for bar in ENGINE_BARS]
    pairs += [(bar.runner, bar.against) for gate in CELL_GATES for bar in gate.bars]
    while True:
        grown = names | {b for a, b in pairs if a in names} | {a for a, b in pairs if b in names}
        if grown == names:
            return names
        names = grown


def guestIterations(runner, guest, baseline, runners=RUNNERS):
    """The iterations @p runner counts @p guest's kernel at: the most any counted runner of @p runners that a ratio
    compares with it (comparedRunners()) asks for (iterationsOf() of its counter, by @p baseline), the same for
    each of them. A guest whose state persists from one iteration to the next (ratelimit's slot table) takes
    shorter paths in later ones, so a kernel counted at another N is other work, and a ratio between two runners
    counted at different N measures that too. A runner nothing compares counts at its own counter's N, so that a
    slow one (the reference engine, WAMR's classic interpreter) is not run at a sized counter's N for no ratio."""
    compared = comparedRunners(runner, runners)
    counted = [r for r in runners if r.name in compared and r.kind in INSTRUCTION_KINDS
               and r.name not in INSTRUCTION_EXCLUDED and r.runs(guest)]
    return max((iterationsOf(counterOf(r, guest), guest.name, baseline) for r in counted),
               default=iterationsOf(counterOf(runner, guest), guest.name, baseline))


def counterFor(build, guest):
    """The counter of @p guest's processes on @p build: the build's (Build.counter), or, where that is
    callgrind, the guest group's valgrind tool."""
    name = build.counter
    if name == "callgrind":
        name = guestGroupOf(guest.file).valgrindTool
    return INSTRUCTION_COUNTERS[name]


def callInstructions(atMany, atOne, invocations=CALL_INSTRUCTION_INVOCATIONS):
    """The instructions of one host→guest call: a process making invocations + 1 calls less one making one,
    over the invocations; rounded to a whole instruction."""
    if atMany < atOne:
        raise Refused(f"{invocations + 1} calls counted fewer instructions ({atMany}) than one ({atOne})")
    return round((atMany - atOne) / invocations)


def compareInstructions(baseline, measured, tolerance=INSTRUCTION_TOLERANCE):
    """The kernels whose count moved by more than tolerance from the baseline, and those the baseline lacks:
    [(runner, guest, baseline count or None, measured count)]."""
    moved = []
    for runner, guests in measured.items():
        for guest, count in guests.items():
            before = baseline.get(runner, {}).get(guest)
            if before is None or abs(count - before) > tolerance * before:
                moved.append((runner, guest, before, count))
    return moved


# ---- the source stamp ------------------------------------------------------------------------------------

# Where build records, in each tree, the source the tree was built from; run refuses a tree of another.
STAMP_FILE = "isoline-benchmark-stamp.json"


def sourceStamp(git=None):
    """The checkout's source: HEAD's commit, and whether tracked files differ from it (dirty)."""
    def runGit(*arguments):
        return subprocess.run(["git", "-C", str(ROOT), *arguments], capture_output=True, text=True,
                              check=True).stdout
    git = git or runGit
    return {"commit": git("rev-parse", "HEAD").strip(),
            "dirty": bool(git("status", "--porcelain", "--untracked-files=no").strip())}


def writeStamp(tree, stamp):
    """Records @p stamp as the source the tree at @p tree was built from."""
    pathlib.Path(tree).mkdir(parents=True, exist_ok=True)
    (pathlib.Path(tree) / STAMP_FILE).write_text(json.dumps(stamp, indent=2) + "\n")


def checkStamps(trees, runners, source):
    """The stamps of the trees the selected runners take binaries from, checked against @p source, the checkout
    now: a tree without a stamp, or built from another commit or another state of the tracked files (a dirty
    stamp or checkout that is not the other's), is refused, as its binaries are not the source's. Returns what
    benchmark.json records: the source and each tree's stamp."""
    stamps = {}
    for build in sorted({runner.build for runner in runners if runner.build}):
        path = pathlib.Path(trees[build]) / STAMP_FILE
        if not path.is_file():
            raise Refused(f"{trees[build]} has no {STAMP_FILE}: build it with `benchmark.py build`")
        stamp = json.loads(path.read_text())
        if stamp != source:
            raise Refused(f"{trees[build]} was built from {stamp}, not from the checkout's {source}: "
                          "build it again with `benchmark.py build`")
        stamps[build] = stamp
    return {"source": source, "trees": stamps}


# ---- the commands ----------------------------------------------------------------------------------------

def treesOf(arguments):
    """{build: directory}: BUILDS' directories, with --tree BUILD=DIR overriding them."""
    trees = {build.name: build.directory for build in BUILDS}
    for override in arguments.tree or ():
        name, separator, directory = override.partition("=")
        if not separator or name not in trees:
            raise Refused(f"--tree takes BUILD=DIR with BUILD one of {', '.join(trees)}, not '{override}'")
        trees[name] = pathlib.Path(directory).resolve()
    return trees


def wasmtimePath():
    """The pinned Wasmtime, fetched (once) by scripts/fetch-tools.py."""
    completed = subprocess.run([sys.executable, "-I", str(SCRIPTS / "fetch-tools.py"), "--tool", "wasmtime"],
                               capture_output=True, text=True, check=True)
    return pathlib.Path(completed.stdout.strip().splitlines()[-1])


def selected(arguments, guests):
    """The runners and guests a command runs: --runners by name (default: every one, or a --cells gate's rows), and
    --guests by name, file or group name (default: the guests of every default group, GUEST_GROUPS, or a --cells
    gate's cells)."""
    gate = cellGateNamed(arguments.cells) if getattr(arguments, "cells", "") else None
    names = arguments.runners.split(",") if arguments.runners else gate.runners if gate else ()
    runners = [runnerNamed(name) for name in names] if names else list(RUNNERS)
    wanted = set(arguments.guests.split(",")) if arguments.guests else set(gate.guests) if gate else set()
    if wanted:
        guests = [guest for guest in guests if wanted & {guest.name, guest.file, guest.group}]
    else:
        guests = [guest for guest in guests if guestGroupOf(guest.file).selection == "default"]
    return runners, guests


def samplesPathOf(jsonPath):
    """Where a run keeps its raw samples while it runs: beside its benchmark.json."""
    path = pathlib.Path(jsonPath)
    return path.with_name(path.stem + ".samples.json")


class SampleLog:
    """The raw samples of a run, kept on disk while it runs (atomically rewritten after every runner's pair and
    every guest): the guests measured so far, the pairs of the one being measured, and the guests that failed.
    Its file has a benchmark.json's runners and kernels, so that `merge` takes it as a base or a re-run."""

    def __init__(self, path, runners, stamps):
        self.path = pathlib.Path(path)
        self.runners = [r.name for r in runners]
        self.stamps = stamps
        self.kernels = {}
        self.failed = {}
        self.current = None

    def pair(self, guest, series, pairs):
        """The pairs so far of @p guest's @p series ("first" or "repeat"): {runner: [(t(N), t(0))]}."""
        self.current = {"guest": guest, "series": series, "pairs": pairs}
        self.write()

    def guest(self, name, entry):
        """@p name measured: its entry, as measureGuest() returns it."""
        self.kernels[name] = entry
        self.current = None
        self.write()

    def failure(self, name, reason):
        """@p name could not be measured, and why: the run goes on with the next guest."""
        self.failed[name] = reason
        self.current = None
        self.write()

    def write(self):
        self.path.parent.mkdir(parents=True, exist_ok=True)
        partial = self.path.with_name(self.path.name + ".tmp")
        partial.write_text(json.dumps({"schema": 1, "runners": self.runners, "kernels": self.kernels,
                                       "failed": self.failed, "in_progress": self.current,
                                       "source": self.stamps}, indent=2) + "\n")
        partial.replace(self.path)


def measureGuests(timer, runners, guests, runs, iterationsOf, aa, target, log):
    """Every guest of @p guests (measureGuest()), its N from @p iterationsOf(guest), each runner's pair and each
    guest on @p log (a SampleLog) as soon as it is measured. A guest that fails (a refusal, a runner that
    crashed or could not start) is recorded on the log and skipped: no failure loses what was measured."""
    for guest in guests:
        print(f"{guest.name} …", file=sys.stderr)
        try:
            entry = measureGuest(timer, runners, guest, runs, iterationsOf(guest), aa, target,
                                 lambda series, pairs, name=guest.name: log.pair(name, series, pairs))
        except (Refused, OSError, subprocess.SubprocessError, ValueError, KeyError) as failure:
            print(f"{guest.name} failed: {failure}", file=sys.stderr)
            log.failure(guest.name, f"{type(failure).__name__}: {failure}")
            continue
        log.guest(guest.name, entry)
    return log.kernels


def verdictsOf(kernels, runners, aa):
    """The A/A verdicts (where @p aa) and the bar of a run's @p kernels, and the errors computing them raised:
    (aa, bar, errors). Computed after the measurement, so that an error here is recorded, not raised."""
    errors = []
    verdicts = {}
    try:
        verdicts = aaVerdict(spreadsOf(kernels, runners)) if aa else {}
    except Exception as error:  # After measuring, an error of a verdict is reported, not raised.
        errors.append(f"aa: {type(error).__name__}: {error}")
    bar = None
    try:
        bar = barVerdict(kernels, runners)
    except Exception as error:  # As above.
        errors.append(f"bar: {type(error).__name__}: {error}")
    return verdicts, bar, errors


def commandRun(arguments):
    guests = checkGuests()
    runners, guests = selected(arguments, guests)
    stamps = checkStamps(treesOf(arguments), runners, sourceStamp())
    startSessions(treesOf(arguments), runners)
    wasmtime = wasmtimePath() if any(r.kind == "wasmtime" for r in runners) else None
    timer = Timer(commandFactory(treesOf(arguments), wasmtime), ProcessExecutor(), time.monotonic,
                  [part.format(core=arguments.core) for part in PIN_COMMAND])
    pinned = json.loads(pathlib.Path(arguments.pinned_n).read_text()) if arguments.pinned_n else None
    if pinned is not None:
        unpinned = [guest.name for guest in guests if guest.name not in pinned]
        if unpinned:
            raise Refused(f"{arguments.pinned_n} pins no N for {', '.join(unpinned)}")
    log = SampleLog(samplesPathOf(arguments.json), runners, stamps)
    kernels = measureGuests(timer, runners, guests, arguments.runs,
                            lambda guest: pinned[guest.name] if pinned is not None else arguments.iterations,
                            not arguments.no_aa, arguments.target_seconds, log)
    aa, bar, errors = verdictsOf(kernels, runners, not arguments.no_aa)
    result = {"schema": 1, "date": time.strftime("%Y-%m-%d"), "runs": arguments.runs,
              "runners": [r.name for r in runners], "kernels": kernels, "aa": aa, "bar": bar,
              "failed": log.failed, "errors": errors, "provenance": {"source": stamps}}
    try:
        result["provenance"] = {**provenance(guests), "source": stamps}
    except Exception as error:  # The provenance is not worth the measurement.
        errors.append(f"provenance: {type(error).__name__}: {error}")
    pathlib.Path(arguments.json).parent.mkdir(parents=True, exist_ok=True)
    pathlib.Path(arguments.json).write_text(json.dumps(result, indent=2) + "\n")
    print(f"wrote {arguments.json}", file=sys.stderr)
    if arguments.write_pinned_n:
        pathlib.Path(arguments.write_pinned_n).write_text(json.dumps(pinnedIterations(kernels), indent=2) + "\n")
        print(f"wrote {arguments.write_pinned_n}", file=sys.stderr)
    for problem in [*(f"{guest}: {reason}" for guest, reason in log.failed.items()), *errors]:
        print(f"benchmark.py: {problem}", file=sys.stderr)
    if log.failed or errors:
        return EXIT_INCOMPLETE
    if any(verdict == AA_VERDICT_REPEAT for _, verdict in aa.values()):
        print(f"the A/A spread is {AA_SPREAD_LIMIT * 100:.0f} % or more: {AA_VERDICT_REPEAT}", file=sys.stderr)
        return EXIT_REPEAT
    return 0


def measureCalls(timer, runners, guest, invocations, rounds, aa=True):
    """The host→guest call round trip of every runner: run(0) of @p guest, @p invocations times in one process,
    by the runner's own clock, per call in seconds; @p rounds rounds, each running every runner once in turn
    (interleaved, as Timer.pairs() is, so that a change of the machine's state falls on every runner alike), and
    as many again for the A/A spread where @p aa. {runner: {"samples", "per_call" (the median), "aa_spread"}}."""
    series = {runner.name: ([], []) for runner in runners}
    for index in range(rounds * (2 if aa else 1)):
        for runner in runners:
            _, output = timer.time(runner, guest, 0, invocations)
            series[runner.name][index // rounds].append(innerTimes(runner, output)["invoke"] / invocations)
    calls = {}
    for runner in runners:
        first, repeat = series[runner.name]
        calls[runner.name] = {"samples": first + repeat, "per_call": statistics.median(first + repeat)}
        if repeat:
            calls[runner.name]["aa_spread"] = aaSpread(statistics.median(first), statistics.median(repeat))
    return calls


def firstFaultCommandFactory(trees):
    """How each Isoline runner's first-fault process is formed, from the build trees ({build: directory})."""

    def commandOf(runner):
        if runner.kind != "isoline":
            raise Refused(f"{runner.name}: only isoline-benchmark measures a first fault")
        build = buildNamed(runner.build)
        tree = pathlib.Path(trees[runner.build])
        command = [str(tree / (ISOLINE_BINARY + build.suffix)), "--measure", "first-fault", *runner.arguments]
        return [inTree(build.launcher, tree), *command] if build.launcher else command

    return commandOf


def measureFirstFaults(commandOf, executor, runners, rounds, pin=()):
    """The first-fault row, a cold one: each process's single out-of-bounds access (outOfBoundsModule()), from the
    call's entry to its trap returned, by the runner's own clock, in seconds; @p rounds rounds, each running every
    runner once in turn, interleaved as measureCalls() does. {runner: {"samples", "median", "max"}}."""
    samples = {runner.name: [] for runner in runners}
    for _ in range(rounds):
        for runner in runners:
            output = executor.run(list(pin) + commandOf(runner))
            samples[runner.name].append(innerTimes(runner, output)["invoke"])
    return {name: {"samples": values, "median": statistics.median(values), "max": max(values)}
            for name, values in samples.items()}


def commandFaults(arguments):
    """The first-fault row (measureFirstFaults()) of --runners (default: FIRST_FAULT_RUNNERS), pinned to --core
    where given; added to --json where it exists, else written there."""
    names = arguments.runners.split(",") if arguments.runners else list(FIRST_FAULT_RUNNERS)
    runners = [runnerNamed(name) for name in names]
    pin = [part.format(core=arguments.core) for part in PIN_COMMAND] if arguments.core is not None else []
    faults = measureFirstFaults(firstFaultCommandFactory(treesOf(arguments)), ProcessExecutor(), runners,
                                arguments.rounds, pin)
    for name, row in faults.items():
        print(f"{name}: first fault {row['median'] * 1e6:.1f} us median, {row['max'] * 1e6:.1f} us max")
    path = pathlib.Path(arguments.json)
    result = json.loads(path.read_text()) if path.is_file() else {"schema": 1, "runners": names}
    result["first_fault"] = faults
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(result, indent=2) + "\n")
    return 0


def roundTripVerdict(calls, runners):
    """The round trip's cells of the dispatch rows over their baselines (the bar holds a blocking row to it as to
    every shootout guest): {runner: {"against", "role", "ratio", "spread", "met"}} for each row whose baseline
    ran; a ratio of a time that is not positive is None, its cell invalid and missed."""
    cells = {}
    for runner in runners:
        role = next((role for role in ("blocking", "published") if role in runner.roles), None)
        if role is None or runner.name not in calls or runner.against not in calls:
            continue
        mine = calls[runner.name]
        theirs = calls[runner.against]
        spread = max(mine.get("aa_spread", 0.0), theirs.get("aa_spread", 0.0))
        valid = mine["per_call"] > 0 and theirs["per_call"] > 0 and validSpread(spread)
        ratio = mine["per_call"] / theirs["per_call"] if valid else None
        cells[runner.name] = {"against": runner.against, "role": role, "ratio": ratio, "spread": spread,
                              "met": valid and ratio + spread < BAR}
    return cells


def commandCalls(arguments):
    """The host→guest call round trip (measureCalls()) of CALLS_GUEST, pinned to --core where given, and its
    cells (roundTripVerdict()); added to --json where it exists, else written there. Wasmtime's command line
    calls once, so it has no row."""
    guests = {guest.file: guest for guest in checkGuests()}
    runners, _ = selected(arguments, [])
    runners = [runner for runner in runners if runner.kind not in SINGLE_CALL_KINDS]
    startSessions(treesOf(arguments), runners)
    pin = [part.format(core=arguments.core) for part in PIN_COMMAND] if arguments.core is not None else []
    timer = Timer(commandFactory(treesOf(arguments), None), ProcessExecutor(), time.monotonic, pin)
    calls = measureCalls(timer, runners, guests[CALLS_GUEST], arguments.invocations, arguments.rounds,
                         not arguments.no_aa)
    for name, row in calls.items():
        spread = f", A/A {row['aa_spread'] * 100:.2f} %" if "aa_spread" in row else ""
        print(f"{name}: {row['per_call'] * 1e9:.1f} ns per call{spread}")
    path = pathlib.Path(arguments.json)
    result = json.loads(path.read_text()) if path.is_file() else {"schema": 1, "runners": [r.name for r in runners]}
    result["calls"] = {name: row["per_call"] for name, row in calls.items()}
    result["call_samples"] = calls
    if isinstance(result.get("bar"), dict):
        result["bar"]["round_trip"] = roundTripVerdict(calls, runners)
    else:
        result["round_trip"] = roundTripVerdict(calls, runners)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(result, indent=2) + "\n")
    return 0


def combineLanes(lanes):
    """The bar over runs of disjoint rows measured at once, each on cores of its own (a lane: one shipped row and
    its baseline, measured on one core): @p lanes is {name: benchmark.json}. Each row's cells come from its own
    lane, its round trip too. Met where every blocking row of RUNNERS ran in some lane and is met in every
    shootout guest and in the round trip, no lane failed a guest, and no row was refused; problems says what kept it from a verdict or a pass."""
    rows = {}
    problems = []
    for name, lane in lanes.items():
        bar = lane.get("bar") or {}
        problems += [f"{name}: {refusal}" for refusal in bar.get("refused", [])]
        problems += [f"{name}: {guest} failed: {reason}" for guest, reason in (lane.get("failed") or {}).items()
                     if hasVerdictStanding(guest)]
        problems += [f"{name}: {error}" for error in lane.get("errors", [])]
        roundTrip = bar.get("round_trip") or lane.get("round_trip") or {}
        for runner, row in (bar.get("rows") or {}).items():
            if runner in rows:
                problems.append(f"{runner} ran in lanes {rows[runner]['lane']} and {name}")
                continue
            rows[runner] = {**row, "lane": name, "round_trip": roundTrip.get(runner)}
            if roundTrip.get(runner) is None:
                problems.append(f"{name}: {runner} has no round trip")
    engines = {}
    for name, lane in lanes.items():
        for bar, row in ((lane.get("bar") or {}).get("engines") or {}).items():
            if bar in engines:
                problems.append(f"{bar} ran in lanes {engines[bar]['lane']} and {name}")
                continue
            engines[bar] = {**row, "lane": name}
    problems += [f"{runner.name}: no lane ran this blocking row" for runner in RUNNERS
                 if "blocking" in runner.roles and runner.name not in rows]
    problems += [f"{bar.name}: no lane ran this blocking bar" for bar in ENGINE_BARS
                 if bar.role == "blocking" and bar.name not in engines]
    blocking = [row for row in rows.values() if row["role"] == "blocking"]
    met = bool(blocking) and not problems and all(
        row["met"] and row["round_trip"] is not None and row["round_trip"]["met"] for row in blocking) and all(
        row["met"] for row in engines.values() if row["role"] == "blocking")
    return {"bar": BAR, "rows": rows, "engines": engines, "met": met, "problems": problems}


def formatCell(cell):
    """A cell of the combined table: ratio, A/A spread and verdict."""
    if cell is None:
        return "–"
    if cell["ratio"] is None:
        return "invalid"
    verdict = "pass" if cell["met"] else "FAIL"
    return f"{cell['ratio']:.3f} ±{cell['spread'] * 100:.1f} % {verdict}"


def combinedMarkdown(combined):
    """The combined bar as a table: a column per row, a line per shootout guest and the round trip."""
    names = sorted(combined["rows"])
    guests = sorted({guest for row in combined["rows"].values() for guest in row["cells"]})
    lines = ["| guest | " + " | ".join(names) + " |", "|---|" + "---:|" * len(names)]
    for guest in guests:
        lines.append(f"| {guest} | " + " | ".join(formatCell(combined["rows"][name]["cells"].get(guest))
                                                for name in names) + " |")
    lines.append("| round trip | " + " | ".join(formatCell(combined["rows"][name]["round_trip"])
                                                for name in names) + " |")
    lines.append("| geomean | " + " | ".join(
        f"{combined['rows'][name]['geomean']:.3f}" if combined["rows"][name]["geomean"] is not None else "–"
        for name in names) + " |")
    engines = combined.get("engines") or {}
    if engines:
        lines += ["", "| engine bar | cells | verdict |", "|---|---|---|"]
        for row in engines.values():
            cells = ", ".join(f"{guest} {formatCell(cell)}" for guest, cell in row["cells"].items())
            lines.append(f"| {row['title'].lower()} | {cells} | {'met' if row['met'] else 'missed'} |")
    lines += ["", f"Bar: {'met' if combined['met'] else 'missed'}."]
    lines += [f"- {problem}" for problem in combined["problems"]]
    return "\n".join(lines) + "\n"


def commandCombine(arguments):
    """Combines lane runs (combineLanes()) into one JSON and prints its table."""
    lanes = {path: json.loads(pathlib.Path(path).read_text()) for path in arguments.lanes}
    combined = combineLanes(lanes)
    pathlib.Path(arguments.json).parent.mkdir(parents=True, exist_ok=True)
    pathlib.Path(arguments.json).write_text(json.dumps({"schema": 1, "lanes": lanes, "combined": combined},
                                                       indent=2) + "\n")
    print(combinedMarkdown(combined), end="")
    return 0 if combined["met"] else 1


# The instruction ratio every blocking cell is tuned below before a timed run: instructions undershoot time.
INSTRUCTION_TARGET = 0.95


def instructionMatrix(counts, runners):
    """The blocking rows' instruction ratios over each row's baseline, and the engine bars' over theirs, of
    @p counts (a baseline-instructions.json): ({row or bar: {guest: ratio}} over the shootout guests and the round
    trip, [(row or bar, guest, ratio)] of the misses at INSTRUCTION_TARGET, the worst first: a dispatch row's cells
    at or above it, an engine bar's by its rule)."""
    def ratios(own, base):
        return {guest: own[guest] / base[guest] for guest in sorted(own)
                if guest in base and (guest.startswith("shootout-") or guest == CALL_INSTRUCTION_ROW)}
    rows = {}
    misses = []
    for runner in runners:
        if "blocking" not in runner.roles or runner.name not in counts or runner.against not in counts:
            continue
        rows[runner.name] = ratios(counts[runner.name], counts[runner.against])
        misses += [(runner.name, guest, ratio) for guest, ratio in rows[runner.name].items()
                   if ratio >= INSTRUCTION_TARGET]
    for bar in ENGINE_BARS:
        if bar.role != "blocking" or bar.runner not in counts or bar.against not in counts:
            continue
        rows[bar.name] = ratios(counts[bar.runner], counts[bar.against])
        shootout = {guest: ratio for guest, ratio in rows[bar.name].items() if guest != CALL_INSTRUCTION_ROW}
        misses += [(bar.name, guest, ratio)
                   for guest, ratio in BAR_RULES[bar.rule].misses(shootout, INSTRUCTION_TARGET)]
    return rows, sorted(misses, key=lambda miss: -miss[2])


def missingBars(counts, runners):
    """The blocking rows of @p runners and the blocking engine bars that @p counts (a baseline-instructions.json)
    cannot hold to the target, for a row or a bar it lacks a count of: instructionMatrix() skips them, so --matrix
    fails on them rather than passing a bar it never read."""
    rows = [runner.name for runner in runners
            if "blocking" in runner.roles and (runner.name not in counts or runner.against not in counts)]
    bars = [bar.name for bar in ENGINE_BARS
            if bar.role == "blocking" and (bar.runner not in counts or bar.against not in counts)]
    return rows + bars


def mergedInstructions(baseline, measured, known):
    """@p baseline with the counts of @p measured: each measured runner's guests replaced by their new counts, its
    other guests kept, so that measuring some guests (--guests) leaves the others' counts as they were; and every
    row that is not in @p known (the lock's guest names and CALL_INSTRUCTION_ROW) dropped, so that a guest removed
    from the lock leaves the baseline too."""
    merged = {runner: dict(counts) for runner, counts in baseline.items()}
    for runner, counts in measured.items():
        merged.setdefault(runner, {}).update(counts)
    return {runner: {row: count for row, count in counts.items() if row in known} for runner, counts in merged.items()}


def instructionRows(runners, guests, commandOf, baseline):
    """The counted processes of `instructions`, as a table: the runners of INSTRUCTION_KINDS among @p runners, and
    a row (runner, row, combine, counter, its two points (count, command)) per runner and guest of @p guests, at
    the iterations it shares with the runners compared with it (guestIterations(), by @p baseline), and at 0, plus
    the round trip's row (CALL_INSTRUCTION_ROW, CALL_INSTRUCTION_INVOCATIONS + 1 calls and one) where @p guests
    include CALLS_GUEST and the runner calls more than once (SINGLE_CALL_KINDS), so that counting another group
    (--guests javascript) leaves the round trip's count as it was. Each point is its own process, so that --jobs
    runs them side by side."""
    rows = []
    runners = [runner for runner in runners
               if runner.kind in INSTRUCTION_KINDS and runner.name not in INSTRUCTION_EXCLUDED]
    callsGuest = next((guest for guest in guests if guest.file == CALLS_GUEST), None)
    for runner in runners:
        for guest in [g for g in guests if runner.runs(g)]:
            counter = counterOf(runner, guest)
            iterations = guestIterations(runner, guest, baseline)
            rows.append((runner, guest.name, functools.partial(kernelInstructions, iterations=iterations),
                         counter, [(points, commandOf(runner, guest, points, 1, counter.runnerArguments))
                                   for points in (iterations, 0)]))
        if callsGuest is not None and runner.kind not in SINGLE_CALL_KINDS:
            counter = counterOf(runner, callsGuest)
            rows.append((runner, CALL_INSTRUCTION_ROW, callInstructions, counter,
                         [(invocations, commandOf(runner, callsGuest, 0, invocations, counter.runnerArguments))
                          for invocations in (CALL_INSTRUCTION_INVOCATIONS + 1, 1)]))
    return runners, rows


def writeCellCounts(path, measured, machine=None, date=None):
    """Writes @p measured ({runner: {guest: instructions per kernel iteration}}) to @p path with the machine they
    were counted on (this one's, platform.machine(), where @p machine is None) and the date, as instructionCell()
    and machineOf() read them."""
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps({"schema": 1, "date": date or time.strftime("%Y-%m-%d"),
                                "provenance": {"machine": {"machine": machine or platform.machine()}},
                                "instructions": measured}, indent=2, sort_keys=True) + "\n")


def commandInstructions(arguments):
    """valgrind (counterFor()) on every runner of INSTRUCTION_KINDS and guest at the iterations it shares with the
    runners compared with it (guestIterations()) less at 0, --jobs processes at once: --update writes the measured
    runners into the baseline, --compare fails on a kernel that moved by more than the tolerance, --json writes the
    counts with the machine they were counted on (what a cell gate decides by: CELL_METRICS); --matrix measures
    nothing and prints the blocking rows' ratios (instructionMatrix()), failing on a miss and on a blocking row or
    bar the baseline cannot hold (missingBars())."""
    if arguments.matrix:
        counts = json.loads(INSTRUCTIONS_BASELINE.read_text())
        rows, misses = instructionMatrix(counts, RUNNERS)
        missing = missingBars(counts, RUNNERS)
        for runner, cells in rows.items():
            print(f"{runner}: " + ", ".join(f"{guest.removeprefix('shootout-')} {ratio:.3f}"
                                            for guest, ratio in cells.items()))
        for runner, guest, ratio in misses:
            print(f"at or above {INSTRUCTION_TARGET:.2f}: {runner} {guest} {ratio:.3f}")
        for name in missing:
            print(f"missing: {name} has no count in {INSTRUCTIONS_BASELINE.name}")
        return 1 if misses or missing else 0
    runners, guests = selected(arguments, checkGuests())
    wasmtime = wasmtimePath() if any(r.kind == "wasmtime" for r in runners) else None
    commandOf = commandFactory(treesOf(arguments), wasmtime)
    baseline = json.loads(INSTRUCTIONS_BASELINE.read_text()) if INSTRUCTIONS_BASELINE.is_file() else {}
    scratch = ROOT / "out" / "benchmark-callgrind"
    scratch.mkdir(parents=True, exist_ok=True)
    runners, rows = instructionRows(runners, guests, commandOf, baseline)
    startSessions(treesOf(arguments), runners)

    def count(runner, row, counter, point, command):
        out = scratch / f"{runner.name}.{row}.{point}.count"
        subprocess.run([*(part.replace("{out}", str(out)) for part in counter.command), *command],
                       capture_output=True, check=True)
        return counter.read(out.read_text())

    with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, arguments.jobs)) as pool:
        futures = [(runner, row, combine, [pool.submit(count, runner, row, counter, point, command)
                                           for point, command in points])
                   for runner, row, combine, counter, points in rows]
        measured = {}
        for runner, row, combine, counts in futures:
            measured.setdefault(runner.name, {})[row] = combine(*(future.result() for future in counts))
    if arguments.json:
        writeCellCounts(pathlib.Path(arguments.json), measured)
        print(f"wrote {arguments.json}")
        return 0
    if arguments.update:
        known = {guest.name for guest in checkGuests()} | {CALL_INSTRUCTION_ROW}
        INSTRUCTIONS_BASELINE.write_text(json.dumps(mergedInstructions(baseline, measured, known), indent=2,
                                                    sort_keys=True) + "\n")
        print(f"wrote {INSTRUCTIONS_BASELINE}")
        return 0
    moved = compareInstructions(baseline, measured)
    for runner, guest, before, count in moved:
        print(f"{runner} {guest}: {before} -> {count} instructions")
    return 1 if moved else 0


def commandMerge(arguments):
    """Splices re-measured guests into a run (mergeRuns()) and writes the merged benchmark.json."""
    base = json.loads(pathlib.Path(arguments.base).read_text())
    reruns = [json.loads(pathlib.Path(path).read_text()) for path in arguments.reruns]
    merged = mergeRuns(base, reruns)
    pathlib.Path(arguments.json).parent.mkdir(parents=True, exist_ok=True)
    pathlib.Path(arguments.json).write_text(json.dumps(merged, indent=2) + "\n")
    print(f"wrote {arguments.json}")
    return 0


def gateOf(result):
    """Each blocking engine bar's state in @p result (a benchmark.json): met, missed, or unmeasured, where the
    bar has no verdict (its engine or baseline did not run, or ran over too few guests) or either of its rows'
    A/A spread says the machine was not quiet. An unmeasured bar is never met. {bar: (state, why)}."""
    aa = result.get("aa", {})
    engines = result.get("bar", {}).get("engines", {})
    machine = result.get("provenance", {}).get("machine", {}).get("machine")
    states = {}
    for bar in (bar for bar in ENGINE_BARS
                if bar.role == "blocking" and (not bar.machines or machine in bar.machines)):
        noisy = [name for name in (bar.runner, bar.against) if aa.get(name, (0, AA_VERDICT_OK))[1] == AA_VERDICT_REPEAT]
        verdict = engines.get(bar.name)
        if verdict is None:
            states[bar.name] = ("unmeasured", "no verdict: its engine or its baseline did not run over every "
                                "shootout guest")
        elif noisy:
            states[bar.name] = ("unmeasured", f"the A/A spread of {', '.join(noisy)} is "
                                f"{AA_SPREAD_LIMIT * 100:.0f} % or more")
        elif verdict["met"]:
            states[bar.name] = ("met", f"{bar.rule} {verdict['geomean']:.3f}")
        else:
            states[bar.name] = ("missed", f"{bar.rule}, worst cell {verdict['worst']}")
    return states


def cellGateOf(measurements, gate):
    """Each cell's state of the cell gate @p gate in @p measurements (readMeasurements()), as gateOf() states a
    bar's: {"bar guest": (state, why)}."""
    return {f"{bar} {guest}": (cell["state"], cellDetail(cell))
            for bar, cells in cellStates(measurements, gate).items() for guest, cell in cells.items()}


def commandGate(arguments):
    """The merge gate over a benchmark.json: exits 0 where every blocking engine bar (or, with --cells, every cell
    of that gate, by its metric: CellGate.metric) is met, EXIT_MISSED where one is missed, and EXIT_UNMEASURED where
    one is unmeasured and none missed."""
    if arguments.cells:
        states = cellGateOf(readMeasurements(arguments), cellGateNamed(arguments.cells))
    else:
        states = gateOf(json.loads(pathlib.Path(arguments.json).read_text()))
    for name, (state, why) in states.items():
        print(f"{name}: {state} ({why})")
    if any(state == "missed" for state, _ in states.values()):
        return EXIT_MISSED
    if any(state == "unmeasured" for state, _ in states.values()):
        return EXIT_UNMEASURED
    return 0


def runnersMarkdown(runners=RUNNERS):
    """The runner table as the methodology page shows it (website/benchmarks/methodology.md): each row's name, what it
    runs, the build its binary comes from, its roles and the row its ratios are over."""
    lines = ["| Runner | Kind | Build | Roles | Ratios over |", "|---|---|---|---|---|"]
    for runner in runners:
        lines.append(f"| `{runner.name}` | {runner.kind} | {runner.build or 'pinned'} | {', '.join(runner.roles)} "
                     f"| `{runner.against}` |")
    return "\n".join(lines)


def barsMarkdown(bars=ENGINE_BARS):
    """The engine bars as the methodology page shows them: each bar's row, the row it is over, its rule, its limit,
    its role, and the machines whose runs hold it (every machine's where none is named)."""
    lines = ["| Bar | Row | Over | Rule | Limit | Role | Machines |", "|---|---|---|---|---:|---|---|"]
    for bar in bars:
        machines = ", ".join(bar.machines) if bar.machines else "every"
        lines.append(f"| {bar.title} | `{bar.runner}` | `{bar.against}` | {bar.rule} | {bar.limit:.2f} | {bar.role} "
                     f"| {machines} |")
    return "\n".join(lines)


## The tables the `tables` command prints, each the generator of a generated block of the methodology page
## (scripts/generated-blocks.txt). Adding a table is adding a row.
TABLES = {"runners": runnersMarkdown, "bars": barsMarkdown}


def commandTables(arguments):
    print(TABLES[arguments.table]())
    return 0


def commandReport(arguments):
    if arguments.cells:
        writeReport(arguments.doc, cellsMarkdown(readMeasurements(arguments), cellGateNamed(arguments.cells)),
                    reportMarkers(arguments.cells))
        print(f"wrote {arguments.doc}")
        return 0
    result = json.loads(pathlib.Path(arguments.json).read_text())
    instructions = json.loads(INSTRUCTIONS_BASELINE.read_text()) if INSTRUCTIONS_BASELINE.is_file() else None
    writeReport(arguments.doc, reportMarkdown(result, instructions))
    print(f"wrote {arguments.doc}")
    return 0


def configureCommand(build, jobs, paceScheduler, wamrArchive):
    """The CMake configure of @p build's tree with the flag table: ISOLINE_BENCHMARKS on, no tests."""
    compileFlags = " ".join(flagsFor("compile", family=build.family))
    linkFlags = " ".join([*flagsFor("link", family=build.family), *build.linkFlags])
    compilers = ([f"-DCMAKE_TOOLCHAIN_FILE={build.toolchain}"] if build.toolchain else
                 [f"-DCMAKE_C_COMPILER={build.cCompiler}", f"-DCMAKE_CXX_COMPILER={build.cxxCompiler}"])
    configure = ["cmake", "-S", str(ROOT), "-B", str(build.directory), "-G", "Ninja",
                 "-DCMAKE_BUILD_TYPE=Release", TRY_COMPILE_RELEASE, *compilers,
                 f"-DCMAKE_C_FLAGS_RELEASE={compileFlags}", f"-DCMAKE_CXX_FLAGS_RELEASE={compileFlags}",
                 f"-DCMAKE_EXE_LINKER_FLAGS={linkFlags}", *(f"-D{variable}" for variable in build.cacheVariables),
                 "-DISOLINE_CORE_CPP=fetch", "-DISOLINE_BENCHMARKS=ON", "-DISOLINE_TESTING=OFF",
                 f"-DISOLINE_BENCHMARK_WAMR_JOBS={jobs}"]
    if paceScheduler and not build.container:
        configure.append(f"-DPACE_SCHEDULER={paceScheduler}")
    if wamrArchive:
        configure.append(f"-DISOLINE_BENCHMARK_WAMR_ARCHIVE={wamrArchive}")
    return inBuild(build, configure)


def commandBuild(arguments):
    """Configures and builds every tree of BUILDS (or of --builds) with the flag table, and stamps each."""
    names = [name for name in arguments.builds.split(",") if name] if arguments.builds else [b.name for b in BUILDS]
    for build in (buildNamed(name) for name in names):
        subprocess.run(configureCommand(build, arguments.jobs, arguments.pace_scheduler, arguments.wamr_archive),
                       check=True)
        stamp = sourceStamp()
        subprocess.run(inBuild(build, ["cmake", "--build", str(build.directory), "-j", str(arguments.jobs),
                                       "--target", *build.targets]), check=True)
        writeStamp(build.directory, stamp)
    return 0


# ---- threads (P21 D13, D14) -----------------------------------------------------------------------------

THREADS_SOURCES = BENCHMARKS / "sources" / "threads"
# The threads protocol's deadline for one benchmark run (tests/differential/WasmtimeThreadsRunner.hpp): far
# beyond any kernel, so that only a hang reaches it.
THREADS_DEADLINE_MS = 600_000
THREADS_DEFAULT_TREE = ROOT / "out" / "clang-release"
THREADS_COMPILER = "src/isoline/cli/isoline"


@dataclasses.dataclass(frozen=True)
class ThreadsRow:
    """One threads kernel (benchmarks/sources/threads/<name>.wat): its agents, its metric (instructions for one
    agent, P4's methodology; wall-clock for several, the median of the runs, since instruction counts across
    threads say nothing about latency or contention), and its standing: blocking, or published-only where its
    time measures the cache-coherence fabric more than the engine."""
    name: str
    agents: int
    metric: str
    standing: str
    what: str


# The threads rows (D14). Adding a kernel is adding a row and its .wat.
THREADS_ROWS = (
    ThreadsRow("atomic-counter", 1, "instructions", "blocking", "an uncontended i32.atomic.rmw.add loop"),
    ThreadsRow("atomic-cas-loop", 1, "instructions", "blocking", "an increment by compare-and-exchange"),
    ThreadsRow("atomic-load-acquire-loop", 1, "instructions", "blocking", "atomic loads summed"),
    ThreadsRow("shared-array-sum", 1, "instructions", "blocking", "plain loads on a shared memory (D4, D9)"),
    ThreadsRow("shared-memory-copy", 1, "instructions", "blocking", "memory.copy forward on a shared memory (D5)"),
    ThreadsRow("shared-memory-copy-backward", 1, "instructions", "blocking",
               "an overlapping memory.copy copied from the end down (D5)"),
    ThreadsRow("shared-memory-fill", 1, "instructions", "blocking", "memory.fill on a shared memory (D5)"),
    ThreadsRow("unshared-atomics", 1, "instructions", "blocking", "atomics on an unshared memory, lowered plain (D3)"),
    ThreadsRow("wait-notify-pingpong", 2, "wall-clock", "blocking", "wait/notify round trips"),
    ThreadsRow("contended-counter", 4, "wall-clock", "published-only", "four agents on one counter"),
    ThreadsRow("spinlock-handoff", 4, "wall-clock", "published-only", "a spinlock passed among four agents"),
    ThreadsRow("spsc-ring", 2, "wall-clock", "blocking", "a single-producer single-consumer ring"),
)
# Not a row: an agent that returns at once, whose count is a column's process start (the load, the compilation, the
# instantiation). Each single-agent row's count less it is the kernel's, as P4's counts at N less at 0 are: Wasmtime
# compiles with Cranelift in the process, which an Isoline load does not weigh alike.
THREADS_START = ThreadsRow("start", 1, "instructions", "start", "an agent that returns at once")


# WAMR shares a memory only between instances of one module spawned from one parent, and only when the module
# carries an auxiliary stack (Task 0, benchmarks/sources/threads/PROVENANCE.md): its guests define the memory the
# others import, and the stack pointer global and the two exports WAMR looks for.
WAMR_THREADS_IMPORT = '(import "env" "mem" (memory 1 4 shared))'
WAMR_THREADS_MEMORY = '(memory (export "mem") 1 4 shared)'
WAMR_THREADS_AUX_STACK = ('(global $__stack_pointer (mut i32) (i32.const 65536)) '
                          '(global $__data_end i32 (i32.const 1024)) (global $__heap_base i32 (i32.const 65536)) '
                          '(export "__data_end" (global $__data_end)) (export "__heap_base" (global $__heap_base))')


def wamrThreadsText(text):
    """A threads kernel as the WAMR column runs it: its imported memory defined and exported instead, and the
    auxiliary stack's globals added first (no kernel has globals of its own, whose indices they would move)."""
    if "(global" in text:
        raise Refused("a threads kernel with globals of its own cannot take WAMR's auxiliary stack first")
    head, separator, tail = text.replace(WAMR_THREADS_IMPORT, WAMR_THREADS_MEMORY).partition("(module")
    if not separator:
        raise Refused("a threads kernel without a module")
    return f"{head}(module\n  {WAMR_THREADS_AUX_STACK}{tail}"


@dataclasses.dataclass(frozen=True)
class ThreadsColumn:
    """One engine of the threads table: the tree-relative path of its runner, which speaks the threads protocol
    and is driven as a subprocess; or, where it has none, why, which the result records instead of a figure. A
    column whose engine needs the kernels in another shape names the rewrite of their text."""
    name: str
    binary: str
    skipped: str = ""
    built: str = ""
    rewrite: typing.Optional[typing.Callable[[str], str]] = None
    arguments: tuple = ()  # what follows the protocol's arguments: a participant, Wasmtime's settings
    bar: str = ""  # the column whose figures its ratios are taken over; none for a reference column
    machines: tuple = ()  # the hosts (platform.machine()) it runs on; every one where empty
    rows: tuple = ()  # the rows it measures (their names); every one where empty


ISOLINE_THREADS_RUNNER = "benchmarks/isoline-threads-runner"
ISOLINE_THREADS_BUILT = "it is built with the tests"
WASMTIME_THREADS_RUNNER = "wasmtime-threads-runner"
WASMTIME_THREADS_BUILT = ("it is built only in Release trees without a sanitizer, where the Wasmtime C API is fetched "
                          "(cmake/IsolineWasmtimeThreadsRunner.cmake)")
ARM64_MACHINES = ("aarch64", "arm64")

# The threads columns. A column without a runner is skipped with its reason, never silently. The Isoline column
# is the fast interpreter under the build's best dispatch (isoline-threads-runner's default); the compiled
# columns are its participants of tests/threads/CompiledFeatureSets.hpp, `compiled.llsc` on arm64 alone, where
# taking LSE away changes the code. Their bar is Wasmtime with explicit bounds checks, as theirs are, and the
# LL/SC column's is Wasmtime with Cranelift's has_lse off, so that both use the same instruction class (D13).
# The -spin256 columns are the same participants with EngineConfig::parkSpin at 256 spin-wait hints instead of
# DefaultParkSpin (none), so that a wait's spin is measured against the same bar; on the rows that wait alone
# (THREADS_WAIT_ROWS), since no other row parks, and its cells would repeat the plain column's.
THREADS_WAIT_ROWS = ("wait-notify-pingpong",)
THREADS_COLUMNS = (
    ThreadsColumn("isoline", ISOLINE_THREADS_RUNNER, built=ISOLINE_THREADS_BUILT, bar="wamr"),
    ThreadsColumn("isoline-compiled", ISOLINE_THREADS_RUNNER, built=ISOLINE_THREADS_BUILT,
                  arguments=("compiled",), bar="wasmtime-explicit"),
    ThreadsColumn("isoline-compiled-llsc", ISOLINE_THREADS_RUNNER, built=ISOLINE_THREADS_BUILT,
                  arguments=("compiled.llsc",), bar="wasmtime-explicit-nolse", machines=ARM64_MACHINES),
    ThreadsColumn("isoline-compiled-spin256", ISOLINE_THREADS_RUNNER, built=ISOLINE_THREADS_BUILT,
                  arguments=("compiled", "park-spin=256"), bar="wasmtime-explicit", rows=THREADS_WAIT_ROWS),
    ThreadsColumn("isoline-compiled-llsc-spin256", ISOLINE_THREADS_RUNNER, built=ISOLINE_THREADS_BUILT,
                  arguments=("compiled.llsc", "park-spin=256"), bar="wasmtime-explicit-nolse", machines=ARM64_MACHINES,
                  rows=THREADS_WAIT_ROWS),
    ThreadsColumn("wasmtime", WASMTIME_THREADS_RUNNER, built=WASMTIME_THREADS_BUILT),
    ThreadsColumn("wasmtime-explicit", WASMTIME_THREADS_RUNNER, built=WASMTIME_THREADS_BUILT,
                  arguments=("signals-based-traps=n",)),
    ThreadsColumn("wasmtime-explicit-nolse", WASMTIME_THREADS_RUNNER, built=WASMTIME_THREADS_BUILT,
                  arguments=("signals-based-traps=n", "cranelift.has_lse=false"), machines=ARM64_MACHINES),
    ThreadsColumn("wamr", "benchmarks/wamr/wamr-threads/isoline-threads-wamr",
                  built="it is built with ISOLINE_BENCHMARKS=ON (benchmarks/wamr, the wamr-threads variant)",
                  rewrite=wamrThreadsText),
)


def threadsGuestDirectory(tree, column):
    """Where @p column's compiled kernels are: threads-guests, or a directory of their own where it rewrites
    them."""
    directory = pathlib.Path(tree) / "threads-guests"
    return directory / column.name if column.rewrite else directory


def threadsColumnNamed(name):
    column = next((column for column in THREADS_COLUMNS if column.name == name), None)
    if column is None:
        raise Refused(f"no threads column is named {name}")
    return column


def threadsStanding(row, column):
    """The row's standing in @p column: a reference column's figures are published; a measured column's row
    stands as the row does, except that a multi-agent row is published only while the column its bar is taken
    over has no runner (D13: the interpreter's WAMR)."""
    if not column.bar:
        return "reference"
    if row.agents > 1 and not threadsColumnNamed(column.bar).binary:
        return "published-only"
    return row.standing


def threadsRunnerOf(column, tree, machine=None):
    """The column's runner in @p tree on a host of @p machine (this one's by default), or why it has none:
    (path, None) or (None, reason)."""
    if not column.binary:
        return None, column.skipped
    machine = machine or platform.machine()
    if column.machines and machine not in column.machines:
        return None, f"it runs on {', '.join(column.machines)} only, not on {machine}"
    path = pathlib.Path(tree) / column.binary
    if not path.exists():
        return None, f"{path} is not built: {column.built}"
    return path, None


def threadsCommand(runner, row, module, seed, out=None, core=None, arguments=()):
    """The protocol's command line for one run of @p row's @p module, the column's @p arguments after it; under
    callgrind (writing @p out) for a row counted by instructions, pinned to @p core where one is given (a
    wall-clock row's agents need cores of their own, so it is never pinned to one)."""
    command = [str(runner), str(module), str(row.agents), str(seed), str(THREADS_DEADLINE_MS), *arguments]
    if row.metric == "instructions":
        counter = INSTRUCTION_COUNTERS["callgrind"]
        command = [part.format(out=out) for part in counter.command] + command
        if core is not None:
            command = [part.format(core=core) for part in PIN_COMMAND] + command
    return command


def threadsTime(output):
    """The `time <nanoseconds>` line of a runner's answer, in seconds."""
    for line in output.splitlines():
        words = line.split()
        if len(words) == 2 and words[0] == "time":
            return int(words[1]) / 1e9
    raise Refused("the threads runner printed no time line")


def threadsPlan(rows, columns, tree, core=None, machine=None):
    """Every (row, column) of a run, but a row the column does not measure (ThreadsColumn.rows): its standing,
    metric and bar, and the command, or why the column is skipped."""
    plan = []
    for row in rows:
        for column in columns:
            if column.rows and row.name not in column.rows:
                continue
            runner, reason = threadsRunnerOf(column, tree, machine)
            module = threadsGuestDirectory(tree, column) / f"{row.name}.wasm"
            command = None
            if runner is not None:
                command = threadsCommand(runner, row, module, 0, "{out}", core, column.arguments)
            plan.append({"row": row.name, "column": column.name, "agents": row.agents, "metric": row.metric,
                         "standing": threadsStanding(row, column), "bar": column.bar or None, "skipped": reason,
                         "command": command})
    return plan


def compileThreadsGuests(rows, columns, tree, execute):
    """Compiles each row's .wat with Isoline's own text format into <tree>/threads-guests, and into a directory
    of its own for each column that rewrites the kernels."""
    compiler = pathlib.Path(tree) / THREADS_COMPILER
    if not compiler.exists():
        raise Refused(f"{compiler} is not built: the threads guests are compiled with Isoline's text format")
    for column in (None, *(column for column in columns if column.rewrite)):
        directory = threadsGuestDirectory(tree, column) if column else pathlib.Path(tree) / "threads-guests"
        directory.mkdir(parents=True, exist_ok=True)
        for row in rows:
            source = THREADS_SOURCES / f"{row.name}.wat"
            if column:
                rewritten = directory / f"{row.name}.wat"
                rewritten.write_text(column.rewrite(source.read_text()))
                source = rewritten
            execute([str(compiler), "compile", "features", "all", "output", str(directory / f"{row.name}.wasm"),
                     str(source)])


def measureThreads(plan, runs, execute, readFile):
    """Measures every planned cell: the median wall clock of @p runs runs, or one run's instruction count. A
    skipped cell keeps its reason. @p execute runs a command and returns its standard output; @p readFile reads
    callgrind's out file."""
    for cell in plan:
        if cell["skipped"]:
            continue
        if cell["metric"] == "instructions":
            with tempfile.TemporaryDirectory() as scratch:
                out = str(pathlib.Path(scratch) / "callgrind.out")
                execute([part.replace("{out}", out) for part in cell["command"]])
                cell["value"] = callgrindInstructions(readFile(out))
        else:
            cell["value"] = statistics.median(threadsTime(execute(cell["command"])) for _ in range(runs))
    return plan


def threadsSelection(table, names, what):
    """The entries of @p table named in the comma-separated @p names, every one where it is empty."""
    if not names:
        return table
    wanted = names.split(",")
    unknown = sorted(set(wanted) - {entry.name for entry in table})
    if unknown:
        raise Refused(f"no threads {what} is named {', '.join(unknown)}")
    return tuple(entry for entry in table if entry.name in wanted)


def threadsTable(passes):
    """The table of @p passes, plans measured alike (measureThreads()): each measured cell's value in every pass,
    a single-agent row's count less its column's start (THREADS_START); their median; and their A/A spread, the
    gap of the fastest and slowest pass over their median. A cell with a bar has its ratio over the bar column's
    median, the larger of the two columns' spreads, and its verdict: met where the ratio plus that spread stays below
    1.00 (underLimit(), P4's rule, which D13 names), whatever the row's standing, which says whether the verdict
    blocks."""
    cells = {}
    for plan in passes:
        starts = {cell["column"]: cell.get("value") for cell in plan if cell["row"] == THREADS_START.name}
        for cell in plan:
            if cell["row"] == THREADS_START.name or "value" not in cell:
                continue
            value = cell["value"]
            if cell["metric"] == "instructions":
                if starts.get(cell["column"]) is None:
                    raise Refused(f"{cell['column']} has no start to take from its instruction counts")
                value -= starts[cell["column"]]
            fields = ("row", "column", "agents", "metric", "standing", "bar")
            entry = cells.setdefault((cell["row"], cell["column"]),
                                     {key: cell[key] for key in fields} | {"passes": []})
            entry["passes"].append(value)
    for entry in cells.values():
        entry["value"] = statistics.median(entry["passes"])
        entry["spread"] = (max(entry["passes"]) - min(entry["passes"])) / entry["value"] if entry["value"] else 0.0
    for entry in cells.values():
        denominator = cells.get((entry["row"], entry["bar"]))
        if not entry["bar"] or not denominator or not denominator["value"]:
            continue
        entry["ratio"] = entry["value"] / denominator["value"]
        entry["barSpread"] = max(entry["spread"], denominator["spread"])
        entry["met"] = underLimit(entry["ratio"], entry["barSpread"], 1.0)
    return list(cells.values())


def commandThreads(arguments):
    rows = threadsSelection(THREADS_ROWS, arguments.rows, "row")
    if any(row.metric == "instructions" for row in rows):
        rows = (THREADS_START, *rows)
    columns = threadsSelection(THREADS_COLUMNS, arguments.columns, "column")
    plan = threadsPlan(rows, columns, arguments.tree, arguments.core)
    if arguments.dry_run:
        for cell in plan:
            what = cell["skipped"] and f"skipped: {cell['skipped']}" or shlex.join(cell["command"])
            print(f"{cell['row']} | {cell['column']} | {cell['metric']} | {cell['standing']} | {what}")
        return 0

    def execute(command):
        return subprocess.run(command, check=True, capture_output=True, text=True).stdout

    compileThreadsGuests(rows, columns, arguments.tree, execute)
    passes = [measureThreads(copy.deepcopy(plan), arguments.runs, execute, lambda path: pathlib.Path(path).read_text())
              for _ in range(arguments.passes)]
    table = threadsTable(passes)
    pathlib.Path(arguments.json).parent.mkdir(parents=True, exist_ok=True)
    pathlib.Path(arguments.json).write_text(json.dumps({"threads": table, "passes": passes}, indent=2) + "\n")
    for entry in table:
        verdict = ""
        if "ratio" in entry:
            verdict = f" | {entry['ratio']:.3f} over {entry['bar']} (spread {entry['barSpread']:.1%}): " \
                      f"{'met' if entry['met'] else 'MISSED'}"
        print(f"{entry['row']} | {entry['column']} | {entry['standing']} | {entry['value']:.6g}{verdict}")
    return 0


# What a typed call has to beat: what Wasmtime's own typed call makes.
HOST_CALLS_AGAINST = "wasmtime-unchecked"


class HostCallRow(typing.NamedTuple):
    """A row of the host call benchmark (docs/design/typed-host-calls.md): a kind of call one of its runners times."""

    name: str     # The row's name.
    runner: str   # The runner's path in the Release tree.
    kind: str     # The runner's first argument.
    blocking: bool = False  # Whether the row has to beat the one it is held against; the others are published.
    against: str = HOST_CALLS_AGAINST  # The row its ratio is over: Wasmtime's call of the same signature.


# The signatures published beside (i32) -> i32: ShapesModule's exports (benchmarks/CallGuest.hpp).
HOST_CALL_SHAPES = ("none", "mixed", "swap", "vector")
HOST_CALL_ROWS = (
    HostCallRow("isoline-checked", "benchmarks/isoline-calls-runner", "checked"),
    HostCallRow("isoline-typed", "benchmarks/isoline-calls-runner", "typed", blocking=True),
    HostCallRow("isoline-typed-thread", "benchmarks/isoline-calls-runner", "typed-thread", blocking=True),
    *(HostCallRow(f"isoline-typed-{shape}", "benchmarks/isoline-calls-runner", f"typed-{shape}",
                  against=f"wasmtime-unchecked-{shape}") for shape in HOST_CALL_SHAPES),
    HostCallRow("isoline-thread-key", "benchmarks/isoline-calls-runner", "thread-key"),
    HostCallRow("isoline-float-control", "benchmarks/isoline-calls-runner", "float-control"),
    HostCallRow("wasmtime-checked", "wasmtime-calls-runner", "checked"),
    HostCallRow("wasmtime-unchecked", "wasmtime-calls-runner", "unchecked"),
    *(HostCallRow(f"wasmtime-unchecked-{shape}", "wasmtime-calls-runner", f"unchecked-{shape}",
                  against=f"wasmtime-unchecked-{shape}") for shape in HOST_CALL_SHAPES),
)


def measureHostCalls(rows, tree, calls, rounds, executor, pin=()):
    """The nanoseconds per call of every row, by its runner's clock: two series of @p rounds rounds, each running
    every row once in turn, as measureCalls() does. {row: {"samples", "per_call" (the median), "aa_spread", "ratio"
    (over the row it is held against), "met" (a blocking row's: ratio + the larger spread of the two < BAR)}}."""
    series = {row.name: ([], []) for row in rows}
    for index in range(2 * rounds):
        for row in rows:
            output = executor.run([*pin, str(pathlib.Path(tree) / row.runner), row.kind, str(calls)])
            kind, nanoseconds, checksum = output.split()
            # Each call returns its argument, the last result plus one (a nested row's, its hops): any other sum ran
            # something else.
            if kind != row.kind or int(checksum) != calls:
                raise Refused(f"{row.name} printed {output.strip()!r}, not {calls} calls of {row.kind}")
            series[row.name][index // rounds].append(float(nanoseconds))
    table = {name: {"samples": first + repeat, "per_call": statistics.median(first + repeat),
                    "aa_spread": aaSpread(statistics.median(first), statistics.median(repeat))}
             for name, (first, repeat) in series.items()}
    for row in rows:
        cell = table[row.name]
        against = table[row.against]
        cell["against"] = row.against
        cell["ratio"] = cell["per_call"] / against["per_call"]
        if row.blocking:
            cell["met"] = cell["ratio"] + max(cell["aa_spread"], against["aa_spread"]) < BAR
    return table


# What a typed host function has to beat: Wasmtime's fastest host function a C++ embedder can make,
# wasmtime_func_new_unchecked(). The guest loops over calls of its import (benchmarks/CallGuest.hpp).
GUEST_CALLS_AGAINST = "wasmtime-guest-unchecked"
# The guest-to-host signatures published beside (i32) -> i32: GuestShapesText's imports (benchmarks/CallGuest.hpp),
# the context one a context callable reading the caller's memory.
GUEST_CALL_SHAPES = ("none", "mixed", "swap", "vector", "context")
GUEST_CALL_ROWS = (
    HostCallRow("isoline-guest-generic", "benchmarks/isoline-calls-runner", "guest-generic", against=GUEST_CALLS_AGAINST),
    # A typed leaf host function, called natively (docs/design/typed-host-functions.md): held to the bar.
    HostCallRow("isoline-guest-typed", "benchmarks/isoline-calls-runner", "guest-typed", blocking=True,
                against=GUEST_CALLS_AGAINST),
    # The floor (docs/design/typed-host-functions.md): the same loop in C++, through a function pointer.
    HostCallRow("isoline-guest-floor", "benchmarks/isoline-calls-runner", "guest-floor", against=GUEST_CALLS_AGAINST),
    HostCallRow(GUEST_CALLS_AGAINST, "wasmtime-calls-runner", "guest-unchecked", against=GUEST_CALLS_AGAINST),
    # The other signatures, each held to the bar against Wasmtime's of the same signature (GuestShapesText):
    # every row must beat it (the owner's rule of #385).
    *(HostCallRow(f"isoline-guest-typed-{shape}", "benchmarks/isoline-calls-runner", f"guest-typed-{shape}",
                  blocking=True, against=f"wasmtime-guest-unchecked-{shape}") for shape in GUEST_CALL_SHAPES),
    *(HostCallRow(f"wasmtime-guest-unchecked-{shape}", "wasmtime-calls-runner", f"guest-unchecked-{shape}",
                  against=f"wasmtime-guest-unchecked-{shape}") for shape in GUEST_CALL_SHAPES),
)


# The nested-call benchmark (#416, milestone 2): guest to host to guest, NestedCallsModule's hops
# (benchmarks/CallGuest.hpp) at depth 1 and NESTED_CALLS_DEEP_DEPTH, each row's nanoseconds and checksum per hop.
# Each depth is held against Wasmtime's wasmtime_func_new_unchecked() host function calling back through
# wasmtime_func_call_unchecked(). The re-entry rows are blocking: a typed re-entry callable calling back through
# TypedCall::call(ReentryContext&, ...), the re-entry lane (#416 milestone 2, the owner's option A). The others are
# published: nested-typed-* calls back through TypedCall::call(HostContext&, ...), the general form, which calls
# as HostContext::invoke() does; nested-typed-store-1 through the store form, nested-generic-1 a generic host.
NESTED_CALLS_DEEP_DEPTH = 32
NESTED_CALL_DEPTHS = (1, NESTED_CALLS_DEEP_DEPTH)
NESTED_CALL_ROWS = (
    *(HostCallRow(f"isoline-nested-typed-{depth}", "benchmarks/isoline-calls-runner", f"nested-typed-{depth}",
                  against=f"wasmtime-nested-unchecked-{depth}") for depth in NESTED_CALL_DEPTHS),
    HostCallRow("isoline-nested-typed-store-1", "benchmarks/isoline-calls-runner", "nested-typed-store-1",
                against="wasmtime-nested-unchecked-1"),
    *(HostCallRow(f"isoline-nested-reentry-{depth}", "benchmarks/isoline-calls-runner", f"nested-reentry-{depth}",
                  blocking=True, against=f"wasmtime-nested-unchecked-{depth}") for depth in NESTED_CALL_DEPTHS),
    HostCallRow("isoline-nested-generic-1", "benchmarks/isoline-calls-runner", "nested-generic-1",
                against="wasmtime-nested-unchecked-1"),
    # The floor: the same hops in C++, two functions calling each other through function pointers.
    *(HostCallRow(f"isoline-nested-floor-{depth}", "benchmarks/isoline-calls-runner", f"nested-floor-{depth}",
                  against=f"wasmtime-nested-unchecked-{depth}") for depth in NESTED_CALL_DEPTHS),
    *(HostCallRow(f"wasmtime-nested-unchecked-{depth}", "wasmtime-calls-runner", f"nested-unchecked-{depth}",
                  against=f"wasmtime-nested-unchecked-{depth}") for depth in NESTED_CALL_DEPTHS),
)


class CallBenchmark(typing.NamedTuple):
    """A call benchmark's command: its rows, timed by measureHostCalls(), and where its table goes."""

    command: str  # The subcommand.
    help: str     # Its help line.
    rows: tuple   # Its HostCallRows.
    key: str      # The JSON key its table is written under.
    # What --calls must be a multiple of: a nested row's runner times whole runs of its guest, a tenth of the
    # calls and all of them, each call of its run export NESTED_CALLS_DEEP_DEPTH hops at the most.
    callsMultiple: int = 1


CALL_BENCHMARKS = (
    CallBenchmark("host-calls", "one host→guest call, Isoline's and Wasmtime's C API's", HOST_CALL_ROWS, "host_calls"),
    CallBenchmark("guest-calls", "one guest→host call, Isoline's, Wasmtime's C API's and a native call's",
                  GUEST_CALL_ROWS, "guest_calls"),
    CallBenchmark("nested-calls", "one guest→host→guest hop, at depth 1 and 32, Isoline's, Wasmtime's C API's and "
                  "a native call's", NESTED_CALL_ROWS, "nested_calls", callsMultiple=10 * NESTED_CALLS_DEEP_DEPTH),
)


def commandCallBenchmark(benchmarkRow, arguments):
    """@p benchmarkRow's table, printed and written to --json."""
    if arguments.calls <= 0 or arguments.calls % benchmarkRow.callsMultiple:
        raise Refused(f"{benchmarkRow.command} --calls {arguments.calls}: not a positive multiple of "
                      f"{benchmarkRow.callsMultiple}")
    pin = [part.format(core=arguments.core) for part in PIN_COMMAND] if arguments.core is not None else []
    table = measureHostCalls(benchmarkRow.rows, arguments.tree, arguments.calls, arguments.rounds, ProcessExecutor(), pin)
    for name, cell in table.items():
        verdict = "" if "met" not in cell else f": {'met' if cell['met'] else 'MISSED'}"
        print(f"{name}: {cell['per_call']:.2f} ns, {cell['ratio']:.3f} of {cell['against']}"
              f" (A/A {cell['aa_spread']:.1%}){verdict}")
    path = pathlib.Path(arguments.json)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps({benchmarkRow.key: table, "calls": arguments.calls}, indent=2) + "\n")
    return 0


def cellsOption(command, what):
    """Adds --cells, a cell gate by name (CELL_GATES), to @p command, saying @p what it does there."""
    command.add_argument("--cells", default="", choices=["", *(gate.name for gate in CELL_GATES)], help=what)


def cellCountsOption(command):
    """Adds --instructions, the instruction counts of a cell gate (`instructions --cells GATE --json`), to
    @p command: the measurement its cells are decided by (CELL_METRICS), the wall clock of --json published beside
    them."""
    command.add_argument("--instructions", default="", help="with --cells: the cells' instruction counts, as "
                         "`instructions --cells GATE --json` wrote them; a missing file leaves the cells unmeasured")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)

    build = commands.add_parser("build", help="configure and build the runners' trees with the flag table")
    build.add_argument("--jobs", type=int, default=2)
    build.add_argument("--pace-scheduler", default="")
    build.add_argument("--wamr-archive", default="")
    build.add_argument("--builds", default="", help="the trees to build, by name (default: every one)")

    def common(command):
        command.add_argument("--runners", default="")
        command.add_argument("--guests", default="", help="guests by name, file or group (default: every default "
                             "group's, GUEST_GROUPS)")
        command.add_argument("--tree", action="append", help="BUILD=DIR: take BUILD's binaries from DIR")
        cellsOption(command, "a cell gate's rows and cells, where --runners and --guests name none")

    run = commands.add_parser("run", help="time the runners")
    common(run)
    run.add_argument("--runs", type=int, default=10)
    run.add_argument("--target-seconds", type=float, default=TARGET_SECONDS,
                     help="the kernel time the calibrated N reaches (default: %(default)s s)")
    run.add_argument("--core", type=int, default=2)
    pinning = run.add_mutually_exclusive_group()
    pinning.add_argument("--iterations", type=int, default=None, help="N for every guest and runner (a smoke run)")
    pinning.add_argument("--pinned-n", default="", help=f"take each (guest, runner)'s N from this file, as "
                         f"--write-pinned-n wrote it (the committed one is {PINNED_ITERATIONS.relative_to(ROOT)})")
    run.add_argument("--write-pinned-n", default="", help="write the N of every (guest, runner) to this file")
    run.add_argument("--no-aa", action="store_true", help="skip the A/A run")
    run.add_argument("--json", default=str(DEFAULT_JSON))

    calls = commands.add_parser("calls", help="the host→guest call round trip per runner")
    common(calls)
    calls.add_argument("--invocations", type=int, default=100_000)
    calls.add_argument("--rounds", type=int, default=10,
                       help="the interleaved rounds per series, two series with the A/A run (default: %(default)s)")
    calls.add_argument("--no-aa", action="store_true", help="one series, no A/A spread")
    calls.add_argument("--core", type=int, default=None,
                       help="the core each call's process is pinned to, as run pins it (default: none)")
    calls.add_argument("--json", default=str(DEFAULT_JSON), help="adds the rows to this benchmark.json, or writes it")

    faults = commands.add_parser("faults", help="the first fault's latency per compiled runner, a cold row")
    common(faults)
    faults.add_argument("--rounds", type=int, default=FIRST_FAULT_ROUNDS,
                        help="the interleaved rounds, a process per runner each (default: %(default)s)")
    faults.add_argument("--core", type=int, default=None, help="the core each process is pinned to (default: none)")
    faults.add_argument("--json", default=str(DEFAULT_JSON), help="adds the row to this benchmark.json, or writes it")

    instructions = commands.add_parser("instructions", help="valgrind instruction counts of isoline-benchmark")
    common(instructions)
    instructions.add_argument("--jobs", type=int, default=os.cpu_count() or 1,
                              help="how many callgrind processes run at once (default: one per CPU)")
    mode = instructions.add_mutually_exclusive_group(required=True)
    mode.add_argument("--update", action="store_true")
    mode.add_argument("--compare", action="store_true")
    mode.add_argument("--matrix", action="store_true")
    mode.add_argument("--json", default="", help="write the counts, with the machine, to this file (a cell gate's "
                      "instruction counts, which `gate --cells GATE --instructions` decides by), not the baseline")

    merge = commands.add_parser("merge", help="splice re-measured guests into a run, its bar and A/A again")
    merge.add_argument("base", help="the run's benchmark.json")
    merge.add_argument("reruns", nargs="+", help="benchmark.json files of guests measured again, in order")
    merge.add_argument("--json", default=str(DEFAULT_JSON), help="where the merged benchmark.json goes")

    combine = commands.add_parser("combine", help="the bar over lane runs measured at once on cores of their own")
    combine.add_argument("lanes", nargs="+", help="each lane's benchmark.json, its round trip added by calls")
    combine.add_argument("--json", default=str(ROOT / "out" / "benchmark-combined.json"))

    report = commands.add_parser("report", help="write docs/performance.md from a benchmark.json")
    report.add_argument("--json", default=str(DEFAULT_JSON))
    report.add_argument("--doc", default=str(DEFAULT_DOC))
    cellsOption(report, "the cell gate's report, into its own block of --doc")
    cellCountsOption(report)

    tables = commands.add_parser("tables", help="print a table of the harness's rows as Markdown (TABLES)")
    tables.add_argument("table", choices=sorted(TABLES))

    gate = commands.add_parser("gate", help="exit non-zero unless every blocking engine bar of a benchmark.json is met")
    gate.add_argument("--json", default=str(DEFAULT_JSON))
    cellsOption(gate, "gate the cells of this cell gate instead of the engine bars")
    cellCountsOption(gate)

    threads = commands.add_parser("threads", help="the threads kernels (D14) through their protocol runners")
    threads.add_argument("--rows", default="", help="the rows by name (default: every one)")
    threads.add_argument("--columns", default="", help="the columns by name (default: every one)")
    threads.add_argument("--runs", type=int, default=10, help="runs per wall-clock cell, whose median is taken")
    threads.add_argument("--passes", type=int, default=2, help="passes of the whole plan, whose spread is the A/A")
    threads.add_argument("--tree", default=str(THREADS_DEFAULT_TREE), help="the Release tree with the runners")
    threads.add_argument("--core", type=int, default=None, help="the core callgrind's runs are pinned to")
    threads.add_argument("--dry-run", action="store_true", help="print every cell's command or skip, run nothing")
    threads.add_argument("--json", default=str(ROOT / "out" / "benchmark-threads.json"))

    for benchmarkRow in CALL_BENCHMARKS:
        callCommand = commands.add_parser(benchmarkRow.command, help=benchmarkRow.help)
        callCommand.add_argument("--rounds", type=int, default=15, help="the rounds of each of the two series")
        callCommand.add_argument("--calls", type=int, default=3_000_000,
                                 help="the calls (a nested row's hops) a process times")
        callCommand.add_argument("--core", type=int, default=None,
                                 help="the core each process is pinned to (default: none)")
        callCommand.add_argument("--tree", default=str(THREADS_DEFAULT_TREE),
                                 help="the Release tree with both calls runners (ISOLINE_BENCHMARKS=ON)")
        callCommand.add_argument("--json", default=str(ROOT / "out" / f"benchmark-{benchmarkRow.command}.json"))

    arguments = parser.parse_args(argv)
    handlers = {"gate": commandGate, "build": commandBuild, "run": commandRun, "calls": commandCalls,
                "faults": commandFaults, "instructions": commandInstructions, "merge": commandMerge, "report": commandReport,
                "combine": commandCombine, "threads": commandThreads, "tables": commandTables,
                **{row.command: functools.partial(commandCallBenchmark, row) for row in CALL_BENCHMARKS}}
    try:
        return handlers[arguments.command](arguments)
    except Refused as refusal:
        print(f"benchmark.py: {refusal}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
