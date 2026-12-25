#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Generates the pinned 16 MiB modules the compiler's compile time is measured on, by the pinned `wasm-tools smith`.

Each module's entropy is derived from its pinned seed (SHA-256 in counter mode, as make-differential-corpus.py's),
and smith is given only the features the compiled engine compiles (compiler::compiledFeatures(); exception
handling, tail calls, wide arithmetic and GC are deferred to P5b), so every function reaches the compiler: the
scalar module without SIMD, the SIMD module (P5b Task 27) with SIMD and relaxed SIMD, which the targets that
lower them compile (Staged on arm64 first). Each is validated with its features and checked against its pinned
SHA-256, so that a new wasm-tools pin that makes another module is a decision here, not a silent change of what
the measurement measures. They go to out/corpus/compile-time/smith-16mib.wasm and smith-simd-16mib.wasm, never
committed.

Usage: python3 -I scripts/make-compile-time-module.py [--variant scalar|simd] [--out FILE] [--wasm-tools PATH]

Then a clang-release `isoline_test "[.perf]"` (src/isoline/compiler/Hostile_test.cpp's
Hostile.compileTimeOf16MiBModule and Hostile.compileTimeOfSimdSmithModule) compiles them and reports the time
and the arena's peak (docs/compiler.md).
"""

import argparse
import dataclasses
import hashlib
import importlib.util
import pathlib
import subprocess
import sys

SCRIPTS = pathlib.Path(__file__).resolve().parent
ROOT = SCRIPTS.parent
LOCK = SCRIPTS / "tools.lock"
OUT_DIRECTORY = ROOT / "out" / "corpus" / "compile-time"

# What every module's entropy is derived from besides its seed.
ENTROPY_DOMAIN = b"isoline-compile-time"
# The entropy smith reads: more than it consumes for the module below.
ENTROPY_BYTES = 64 << 20

# What smith makes of it: at least this many bytes.
MIN_MODULE_BYTES = 16 << 20


@dataclasses.dataclass(frozen=True)
class Variant:
    """One pinned module: its seed, its file, its digest with wasm-tools 1.264.0 (the same as 1.263.0's), and whether
    smith emits SIMD and relaxed SIMD in it."""
    name: str
    seed: int
    out: pathlib.Path
    sha256: str
    simd: bool


# Every pinned module, by name: a new one is a row here, a fixture and a case (src/isoline/CMakeLists.txt).
VARIANTS = {variant.name: variant for variant in (
    Variant("scalar", 1, OUT_DIRECTORY / "smith-16mib.wasm",
            "58b9b4d18abe4a947b2566524c35f22af431a915268bac0c8998a813be735af7", simd=False),
    Variant("simd", 2, OUT_DIRECTORY / "smith-simd-16mib.wasm",
            "26e15dac970b50bc85bec3b7f49c82c6848f48cd7b427966ccd0d9fa43474d3f", simd=True),
)}

# The smith flag of every feature, and whether the compiled engine compiles it: (flag, enabled). SIMD_FLAGS'
# rows are the SIMD variant's alone.
FEATURE_FLAGS = [
    ("--bulk-memory-enabled", True),
    ("--reference-types-enabled", True),
    ("--multi-value-enabled", True),
    ("--saturating-float-to-int-enabled", True),
    ("--sign-extension-ops-enabled", True),
    ("--memory64-enabled", True),
    ("--extended-const-enabled", True),
    ("--custom-page-sizes-enabled", True),
    ("--simd-enabled", False),
    ("--relaxed-simd-enabled", False),
    ("--exceptions-enabled", False),
    ("--tail-call-enabled", False),
    ("--wide-arithmetic-enabled", False),
    ("--gc-enabled", False),
    ("--threads-enabled", False),
    ("--shared-everything-threads-enabled", False),
]

SIMD_FLAGS = ("--simd-enabled", "--relaxed-simd-enabled")
# wasm-tools validate's names of the features above that are enabled, and of what WebAssembly 2.0 brings; and
# of the SIMD variant's.
VALIDATE_FEATURES = ("mvp,mutable-global,saturating-float-to-int,sign-extension,reference-types,multi-value,"
                     "bulk-memory,multi-memory,memory64,extended-const,custom-page-sizes")
SIMD_VALIDATE_FEATURES = "simd,relaxed-simd"

# The module's shape: 13'000 functions at least (smith gives each about 1.3 KB of body), of up to 10'000
# instructions, every one exported, with types, exports and their sizes uncapped for that many.
SHAPE_FLAGS = [
    "--min-types", "20",
    "--min-funcs", "13000",
    "--max-funcs", "100000",
    "--max-instructions", "10000",
    "--max-exports", "1000000",
    "--max-type-size", "1000000",
    "--max-memories", "4",
    "--export-everything", "true",
    "--canonicalize-nans", "false",
]


def loadFetchTools():
    """Loads fetch-tools.py by path: its name is not an importable module name."""
    sys.dont_write_bytecode = True  # leave no __pycache__ in the source tree
    spec = importlib.util.spec_from_file_location("fetch_tools", SCRIPTS / "fetch-tools.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def entropyOf(seed, size=ENTROPY_BYTES):
    """The entropy smith reads for seed: SHA-256 of the domain, the seed and a counter, block after block."""
    entropy = bytearray()
    counter = 0
    while len(entropy) < size:
        entropy += hashlib.sha256(ENTROPY_DOMAIN + seed.to_bytes(8, "little") + counter.to_bytes(8, "little")).digest()
        counter += 1
    return bytes(entropy[:size])


def smithFlags(variant=VARIANTS["scalar"]):
    """smith's flags for variant: every feature's, then the shape's."""
    flags = []
    for flag, enabled in FEATURE_FLAGS:
        on = variant.simd if flag in SIMD_FLAGS else enabled
        flags += [flag, "true" if on else "false"]
    return flags + SHAPE_FLAGS


def validateFeatures(variant):
    """wasm-tools validate's features for variant."""
    return VALIDATE_FEATURES + ("," + SIMD_VALIDATE_FEATURES if variant.simd else "")


def generate(wasmTools, out, variant=VARIANTS["scalar"]):
    """Generates variant's module into out; fails unless it validates, is large enough and is the pinned one."""
    smith = subprocess.run([str(wasmTools), "smith", *smithFlags(variant)], input=entropyOf(variant.seed),
                           capture_output=True)
    if smith.returncode != 0:
        raise SystemExit(f"wasm-tools smith failed: {smith.stderr.decode(errors='replace')}")
    module = smith.stdout
    validate = subprocess.run([str(wasmTools), "validate", "--features", validateFeatures(variant), "-"],
                              input=module, capture_output=True)
    if validate.returncode != 0:
        raise SystemExit(f"the module does not validate: {validate.stderr.decode(errors='replace')}")
    if len(module) < MIN_MODULE_BYTES:
        raise SystemExit(f"the module has {len(module)} bytes, fewer than {MIN_MODULE_BYTES}")
    digest = hashlib.sha256(module).hexdigest()
    if digest != variant.sha256:
        raise SystemExit(f"the {variant.name} module's SHA-256 is {digest}, not the pinned {variant.sha256}: "
                         "re-pin it here")
    out.parent.mkdir(parents=True, exist_ok=True)
    partial = out.with_name(out.name + ".part")
    partial.write_bytes(module)
    partial.replace(out)
    return len(module)


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--variant", choices=sorted(VARIANTS), default="scalar", help="the module to make")
    parser.add_argument("--out", type=pathlib.Path, help="the module's file (default: the variant's)")
    parser.add_argument("--wasm-tools", type=pathlib.Path, help="the wasm-tools to use (default: the pinned one)")
    arguments = parser.parse_args()
    variant = VARIANTS[arguments.variant]
    out = arguments.out or variant.out
    # A module already there with the pinned digest is the one this makes: the perf run's fixtures
    # (src/isoline/CMakeLists.txt's compile-time-module*) cost nothing past the first.
    if out.is_file() and hashlib.sha256(out.read_bytes()).hexdigest() == variant.sha256:
        print(f"{out.stat().st_size} bytes, in {out} (already made)")
        return 0
    wasmTools = arguments.wasm_tools or loadFetchTools().ensureWasmTools(LOCK)
    size = generate(wasmTools, out, variant)
    print(f"{size} bytes, in {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
