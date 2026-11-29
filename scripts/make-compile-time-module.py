#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Generates the pinned 16 MiB module the compiler's compile time is measured on, by the pinned `wasm-tools smith`.

Its entropy is derived from one pinned seed (SHA-256 in counter mode, as make-differential-corpus.py's), and
smith is given only the features the compiled engine compiles (compiler::compiledFeatures(); SIMD, exception
handling, tail calls, wide arithmetic and GC are deferred to P5b), so every function reaches the compiler. The
module is validated with those features and checked against its pinned SHA-256, so that a new wasm-tools pin
that makes another module is a decision here, not a silent change of what the measurement measures. It goes to
out/corpus/compile-time/smith-16mib.wasm, never committed.

Usage: python3 -I scripts/make-compile-time-module.py [--out FILE] [--wasm-tools PATH]

Then a clang-release `isoline_test "[.performance]"` (src/isoline/compiler/Hostile_test.cpp's
Hostile.compileTimeOf16MiBModule) compiles it and reports the time and the arena's peak (docs/compiler.md).
"""

import argparse
import hashlib
import importlib.util
import pathlib
import subprocess
import sys

SCRIPTS = pathlib.Path(__file__).resolve().parent
ROOT = SCRIPTS.parent
LOCK = SCRIPTS / "tools.lock"
DEFAULT_OUT = ROOT / "out" / "corpus" / "compile-time" / "smith-16mib.wasm"

# The pinned seed, and what its entropy is derived from besides it.
SEED = 1
ENTROPY_DOMAIN = b"isoline-compile-time"
# The entropy smith reads: more than it consumes for the module below.
ENTROPY_BYTES = 64 << 20

# What smith makes of it with wasm-tools 1.263.0: at least this many bytes, and exactly this digest.
MIN_MODULE_BYTES = 16 << 20
MODULE_SHA256 = "58b9b4d18abe4a947b2566524c35f22af431a915268bac0c8998a813be735af7"

# The smith flag of every feature, and whether the compiled engine compiles it: (flag, enabled).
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

# wasm-tools validate's names of the features above that are enabled, and of what WebAssembly 2.0 brings.
VALIDATE_FEATURES = ("mvp,mutable-global,saturating-float-to-int,sign-extension,reference-types,multi-value,"
                     "bulk-memory,multi-memory,memory64,extended-const,custom-page-sizes")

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


def smithFlags():
    """smith's flags: every feature's, then the shape's."""
    flags = []
    for flag, enabled in FEATURE_FLAGS:
        flags += [flag, "true" if enabled else "false"]
    return flags + SHAPE_FLAGS


def generate(wasmTools, out):
    """Generates the module into out; fails unless it validates, is large enough and is the pinned one."""
    smith = subprocess.run([str(wasmTools), "smith", *smithFlags()], input=entropyOf(SEED), capture_output=True)
    if smith.returncode != 0:
        raise SystemExit(f"wasm-tools smith failed: {smith.stderr.decode(errors='replace')}")
    module = smith.stdout
    validate = subprocess.run([str(wasmTools), "validate", "--features", VALIDATE_FEATURES, "-"],
                              input=module, capture_output=True)
    if validate.returncode != 0:
        raise SystemExit(f"the module does not validate: {validate.stderr.decode(errors='replace')}")
    if len(module) < MIN_MODULE_BYTES:
        raise SystemExit(f"the module has {len(module)} bytes, fewer than {MIN_MODULE_BYTES}")
    digest = hashlib.sha256(module).hexdigest()
    if digest != MODULE_SHA256:
        raise SystemExit(f"the module's SHA-256 is {digest}, not the pinned {MODULE_SHA256}: re-pin it here")
    out.parent.mkdir(parents=True, exist_ok=True)
    partial = out.with_name(out.name + ".part")
    partial.write_bytes(module)
    partial.replace(out)
    return len(module)


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--out", type=pathlib.Path, default=DEFAULT_OUT, help="the module's file")
    parser.add_argument("--wasm-tools", type=pathlib.Path, help="the wasm-tools to use (default: the pinned one)")
    arguments = parser.parse_args()
    # A module already there with the pinned digest is the one this makes: the perf run's fixture
    # (src/isoline/CMakeLists.txt's compile-time-module) costs nothing past the first.
    if arguments.out.is_file() and hashlib.sha256(arguments.out.read_bytes()).hexdigest() == MODULE_SHA256:
        print(f"{arguments.out.stat().st_size} bytes, in {arguments.out} (already made)")
        return 0
    wasmTools = arguments.wasm_tools or loadFetchTools().ensureWasmTools(LOCK)
    size = generate(wasmTools, arguments.out)
    print(f"{size} bytes, in {arguments.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
