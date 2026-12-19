#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Generates the differential corpus: one module per seed, by the pinned `wasm-tools smith`.

Each seed's entropy is derived from the seed alone (SHA-256 in counter mode), so seed N is the same
module on every machine with the same wasm-tools. smith is given the corpus's features
(scripts/tools.lock's differential.features) and the store limits of the harness (tests/differential's
FuzzLimits), and every module it makes is validated with those features; one that does not validate
is left out and counted. The modules go to out/corpus/differential/<seed>.wasm, never committed: CI
caches the directory by the hash of tools.lock and this script.

Each seed's module has a canonical twin, `<seed>.canonical.wasm`: the same module, but each instruction that may
make a NaN (float arithmetic, rounding, min and max, demote and promote, scalar and vector) followed by a
canonicalization of its result, `x == x ? x : canonical NaN` (select, or lane by lane bitselect), so that the
twin changes NaN results alone and every other value stays as it is (canonicalTwinText()). The twin is made
from the module's text and validated, rather than by smith's --canonicalize-nans, which reads its entropy
differently and so makes another module for about half of the seeds. Lane 1 replays the module, its
signalling and non-canonical NaNs included, exactly; lane 2, where the compiled engine leaves a NaN as the CPU
made it, replays the twin, exactly too: a NaN whose bits reach an integer (i32.reinterpret_f32, extract_lane,
bitmask) is any arithmetic NaN by the text, so the module's integers may rightly differ there
(tests/differential/README.md). A seed is kept only when both validate.

Usage: python3 -I scripts/make-differential-corpus.py [--seeds N] [--first N] [--out DIRECTORY]
                                                      [--wasm-tools PATH] [--jobs N]

Then `ctest -L differential` replays it (tests/differential/CorpusReplay_test.cpp), and
`isoline-differential-replay out/corpus/differential/<seed>.wasm <seed>` replays one module.
"""

import argparse
import concurrent.futures
import hashlib
import importlib.util
import os
import pathlib
import subprocess
import sys

SCRIPTS = pathlib.Path(__file__).resolve().parent
ROOT = SCRIPTS.parent
LOCK = SCRIPTS / "tools.lock"
DEFAULT_OUT = ROOT / "out" / "corpus" / "differential"
DEFAULT_SEEDS = 10_000

# The bytes of entropy smith reads per module: enough for modules of several functions and bodies of a few
# hundred instructions before smith runs out and ends the module.
ENTROPY_BYTES = 8_192
# What the entropy of every seed is derived from, besides the seed.
ENTROPY_DOMAIN = b"isoline-differential-corpus"

# 64 MiB: FuzzLimits::maxMemoryBytes, so that a memory smith makes fits the harness's store.
MAX_MEMORY_BYTES = 64 << 20

# The smith flags each feature of the corpus turns on: (its feature, its smith flags). A feature without
# a row is refused, so that a new feature in tools.lock is a decision here, not a silent gap.
FEATURE_FLAGS = [
    ("wasm3", [
        "--bulk-memory-enabled", "true", "--reference-types-enabled", "true", "--multi-value-enabled", "true",
        "--saturating-float-to-int-enabled", "true", "--sign-extension-ops-enabled", "true",
        "--simd-enabled", "true", "--relaxed-simd-enabled", "true", "--exceptions-enabled", "true",
        "--memory64-enabled", "true", "--tail-call-enabled", "true", "--extended-const-enabled", "true",
        "--max-memories", "4",
    ]),
    ("-gc", ["--gc-enabled", "false"]),
    # The oracle admits threads (the spec suite's threads files), but COMMON_FLAGS keep them off whatever the
    # features, until the generator learns them (P21 Task 13).
    ("threads", []),
    ("wide-arithmetic", ["--wide-arithmetic-enabled", "true"]),
    ("compact-imports", ["--compact-imports-enabled", "true"]),
    ("custom-page-sizes", ["--custom-page-sizes-enabled", "true"]),
]

# At least this many functions, imports included: smith's default of none left the average module of the
# first corpus with less than one function, so that a fault in a float kernel went unseen by all 10'000.
MIN_FUNCS = 8
# Bodies of up to this many instructions, four times smith's default, so that a call gets past its first
# few instructions to the loops, calls, accesses and throws further in.
MAX_INSTRUCTIONS = 400

# The flags every module is generated with, whatever the features: no threads (P21 Task 13), memories within
# the harness's limit, every function exported so that the harness calls it, NaNs left as they are (lane 1
# compares their bits; lane 2 replays the canonical twin), and enough functions and instructions to reach the
# edges.
COMMON_FLAGS = [
    "--threads-enabled", "false",
    "--shared-everything-threads-enabled", "false",
    "--max-memory32-bytes", str(MAX_MEMORY_BYTES),
    "--max-memory64-bytes", str(MAX_MEMORY_BYTES),
    "--export-everything", "true",
    "--canonicalize-nans", "false",
    "--min-funcs", str(MIN_FUNCS),
    "--max-instructions", str(MAX_INSTRUCTIONS),
]


# The canonical twin's file suffix, beside the module's `<seed>.wasm`.
TWIN_SUFFIX = ".canonical.wasm"

# The instructions that may make a NaN, by the lanes they make: the text lets each give any arithmetic NaN. abs,
# neg and copysign change the sign bit alone, pmin and pmax select an operand, and loads, constants and
# reinterprets keep their bits, so they are left as they are; a conversion from an integer never makes a NaN.
NAN_MAKERS = {
    "f32": [f"f32.{name}" for name in ("add", "sub", "mul", "div", "sqrt", "min", "max", "ceil", "floor", "trunc",
                                        "nearest", "demote_f64")],
    "f64": [f"f64.{name}" for name in ("add", "sub", "mul", "div", "sqrt", "min", "max", "ceil", "floor", "trunc",
                                        "nearest", "promote_f32")],
    "f32x4": [f"f32x4.{name}" for name in ("add", "sub", "mul", "div", "sqrt", "min", "max", "ceil", "floor",
                                            "trunc", "nearest", "demote_f64x2_zero", "relaxed_madd",
                                            "relaxed_nmadd", "relaxed_min", "relaxed_max")],
    "f64x2": [f"f64x2.{name}" for name in ("add", "sub", "mul", "div", "sqrt", "min", "max", "ceil", "floor",
                                            "trunc", "nearest", "promote_low_f32x4", "relaxed_madd",
                                            "relaxed_nmadd", "relaxed_min", "relaxed_max")],
}

# Per kind of result: the local the canonicalization tees it into, that local's type, and the canonical NaN.
CANONICALIZATIONS = {
    "f32": ("$isoline_nan_f32", "f32", "f32.const nan", "f32.eq", "select"),
    "f64": ("$isoline_nan_f64", "f64", "f64.const nan", "f64.eq", "select"),
    "f32x4": ("$isoline_nan_v128", "v128", "v128.const f32x4 nan nan nan nan", "f32x4.eq", "v128.bitselect"),
    "f64x2": ("$isoline_nan_v128", "v128", "v128.const f64x2 nan nan", "f64x2.eq", "v128.bitselect"),
}

NAN_MAKER_KINDS = {instruction: kind for kind, instructions in NAN_MAKERS.items() for instruction in instructions}


def canonicalizationOf(kind):
    """The instructions that canonicalize the NaN lanes of a result of kind on top of the stack: x itself where
    x == x, else the canonical NaN (a positive quiet NaN of an empty payload)."""
    local, _, canonical, equal, choose = CANONICALIZATIONS[kind]
    return [f"local.tee {local}", canonical, f"local.get {local}", f"local.get {local}", equal, choose]


def canonicalTwinText(text):
    """The canonical twin of a module as `wasm-tools print` writes it, one instruction per line: each NaN maker
    followed by canonicalizationOf() its result, and each function that has one given the locals it uses."""
    lines = text.splitlines()
    twin = []
    function = None  # twin's index of the current function's header line, and the kinds it canonicalizes
    kinds = set()

    def closeFunction():
        # The locals go after the function's own, so that the indices of those stay as they are.
        if function is None or not kinds:
            return
        at = function + 1
        while at < len(twin) and twin[at].strip().startswith("(local"):
            at += 1
        types = sorted({CANONICALIZATIONS[kind][:2] for kind in kinds})
        twin.insert(at, " ".join(f"(local {local} {type})" for local, type in types))

    for line in lines:
        stripped = line.strip()
        if stripped.startswith("(func "):
            closeFunction()
            function, kinds = len(twin), set()
        elif function is not None and not line.startswith(" " * 4) and stripped.startswith("("):
            closeFunction()
            function, kinds = None, set()
        twin.append(line)
        kind = NAN_MAKER_KINDS.get(stripped)
        if kind is not None and function is not None:
            kinds.add(kind)
            indent = line[: len(line) - len(line.lstrip())]
            twin.extend(indent + instruction for instruction in canonicalizationOf(kind))
    closeFunction()
    return "\n".join(twin) + "\n"


def loadFetchTools():
    """Loads fetch-tools.py by path: its name is not an importable module name."""
    sys.dont_write_bytecode = True  # leave no __pycache__ in the source tree
    spec = importlib.util.spec_from_file_location("fetch_tools", SCRIPTS / "fetch-tools.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def entropyOf(seed, size=ENTROPY_BYTES):
    """The entropy smith reads for seed: SHA-256 of the domain, the seed and a counter, block after block."""
    blocks = []
    counter = 0
    while sum(map(len, blocks)) < size:
        blocks.append(hashlib.sha256(ENTROPY_DOMAIN + seed.to_bytes(8, "little") + counter.to_bytes(8, "little")).digest())
        counter += 1
    return b"".join(blocks)[:size]


def smithFlags(corpusFeatures):
    """smith's flags for the corpus's features (a comma-separated list), then the common ones."""
    rows = dict(FEATURE_FLAGS)
    flags = []
    for feature in [name.strip() for name in corpusFeatures.split(",") if name.strip()]:
        if feature not in rows:
            raise SystemExit(f"the corpus's feature {feature!r} has no FEATURE_FLAGS row in {pathlib.Path(__file__).name}")
        flags += rows[feature]
    return flags + COMMON_FLAGS


def run(wasmTools, seed, arguments, data):
    """wasm-tools run with arguments on data; its output, or None when it fails."""
    result = subprocess.run([os.fspath(wasmTools), *arguments], input=data, capture_output=True)
    return result.stdout if result.returncode == 0 else None


def canonicalTwin(wasmTools, seed, module, corpusFeatures):
    """The canonical twin of seed's module (canonicalTwinText()), validated with the corpus's features; None when
    it does not validate."""
    text = run(wasmTools, seed, ["print"], module)
    if text is None:
        raise SystemExit(f"seed {seed}: wasm-tools print failed")
    twin = run(wasmTools, seed, ["parse", "-o", "/dev/stdout"], canonicalTwinText(text.decode()).encode())
    if twin is None:
        return None
    return twin if run(wasmTools, seed, ["validate", "--features", corpusFeatures, "-"], twin) is not None else None


def generate(wasmTools, seed, flags, corpusFeatures, out):
    """Generates seed's module and its canonical twin into out; returns whether both validated (and were
    kept)."""
    smith = subprocess.run([os.fspath(wasmTools), "smith", *flags], input=entropyOf(seed), capture_output=True)
    if smith.returncode != 0:
        raise SystemExit(f"seed {seed}: wasm-tools smith failed: {smith.stderr.decode(errors='replace')}")
    module = smith.stdout
    if run(wasmTools, seed, ["validate", "--features", corpusFeatures, "-"], module) is None:
        return False
    twin = canonicalTwin(wasmTools, seed, module, corpusFeatures)
    if twin is None:
        return False
    for suffix, bytes in ((".wasm", module), (TWIN_SUFFIX, twin)):
        target = out / f"{seed}{suffix}"
        partial = target.with_name(target.name + ".part")
        partial.write_bytes(bytes)
        partial.replace(target)
    return True


def generateCorpus(wasmTools, seeds, corpusFeatures, out, jobs):
    """Generates every seed's module; returns how many validated and were kept."""
    out.mkdir(parents=True, exist_ok=True)
    flags = smithFlags(corpusFeatures)
    with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as pool:
        kept = sum(pool.map(lambda seed: generate(wasmTools, seed, flags, corpusFeatures, out), seeds))
    return kept


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--seeds", type=int, default=DEFAULT_SEEDS, help="how many seeds (default 10000)")
    parser.add_argument("--first", type=int, default=0, help="the first seed (default 0)")
    parser.add_argument("--out", type=pathlib.Path, default=DEFAULT_OUT, help="the corpus directory")
    parser.add_argument("--wasm-tools", type=pathlib.Path, help="the wasm-tools to use (default: the pinned one)")
    parser.add_argument("--jobs", type=int, default=os.cpu_count() or 1, help="parallel generators")
    arguments = parser.parse_args()
    if arguments.seeds < 0 or arguments.first < 0 or arguments.jobs < 1:
        parser.error("--seeds and --first must not be negative, and --jobs must be positive")

    fetchTools = loadFetchTools()
    lock = fetchTools.readLock(LOCK)
    wasmTools = arguments.wasm_tools or fetchTools.ensureWasmTools(LOCK)
    if arguments.wasm_tools:
        print(f"warning: {arguments.wasm_tools} is not checked against the wasm-tools pinned in {LOCK.name}; "
              "the corpus is reproducible only with the pinned build", file=sys.stderr)
    seeds = range(arguments.first, arguments.first + arguments.seeds)
    kept = generateCorpus(wasmTools, seeds, lock["differential.features"], arguments.out, arguments.jobs)
    print(f"{kept} of {len(seeds)} modules validated with their canonical twins, in {arguments.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
