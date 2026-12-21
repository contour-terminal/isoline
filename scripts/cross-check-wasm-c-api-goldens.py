#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Cross-checks the hand-written goldens of the wasm-c-api examples (tests/c/examples/golden/) against Wasmtime's
C API, pinned in scripts/tools.lock (wasmtime-c-api), for the examples Wasmtime runs correctly (plan P17a, D11).

The goldens are derived from the examples' own source; Wasmtime is a second reader, not the oracle. It aborts
or panics on finalize, global, memory, table, hostref and start (unimplemented *_same, *_set_host_info*,
wasm_foreign_new, wasm_frame_instance), records trap's upstream bug differently, and runs threads in an order
no golden fixes, so only CROSS_CHECKED rows are compared. Run it when the wasm-c-api pin or Wasmtime's moves;
it is no CTest: it downloads.

Each example is built verbatim against Wasmtime's headers and static library, run in the example's directory,
and its output compared, pointers masked, with its golden.

Usage: python3 -I scripts/cross-check-wasm-c-api-goldens.py [--cc <C compiler>] [--source <repository root>]
"""

import argparse
import pathlib
import platform
import re
import subprocess
import sys
import tempfile

# The examples Wasmtime v48 runs as their source says.
CROSS_CHECKED = ("callback", "hello", "multi", "reflect", "serialize")

# What each host links Wasmtime's static library with.
SYSTEM_LIBRARIES = {
    "Linux": ["-lpthread", "-ldl", "-lm"],
    "Darwin": ["-framework", "CoreFoundation", "-framework", "Security"],
}

POINTER = re.compile(r"0x[0-9a-fA-F]+|\(nil\)")


def golden(path):
    """The golden's output lines: its '#' header dropped."""
    return [line for line in path.read_text(encoding="utf-8").splitlines() if not line.startswith("#")]


def masked(lines):
    return [POINTER.sub("<pointer>", line) for line in lines]


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--cc", default="cc")
    parser.add_argument("--source", default=pathlib.Path(__file__).resolve().parent.parent, type=pathlib.Path)
    arguments = parser.parse_args()
    source = arguments.source
    library = pathlib.Path(subprocess.run(
        [sys.executable, "-I", str(source / "scripts/fetch-tools.py"), "--tool", "wasmtime-c-api"],
        check=True, capture_output=True, text=True).stdout.strip())
    include = library.parent.parent / "include"
    examples = source / "vendor/wasm-c-api/example"
    failures = 0
    with tempfile.TemporaryDirectory() as scratch:
        for name in CROSS_CHECKED:
            program = pathlib.Path(scratch) / name
            subprocess.run([arguments.cc, "-std=gnu11", "-w", f"-I{include}", str(examples / f"{name}.c"),
                            str(library), "-o", str(program)] + SYSTEM_LIBRARIES.get(platform.system(), []),
                           check=True)
            run = subprocess.run([str(program)], cwd=examples, capture_output=True, text=True)
            expected = masked(golden(source / f"tests/c/examples/golden/{name}.txt"))
            actual = masked(run.stdout.splitlines())
            if run.returncode != 0 or actual != expected:
                failures += 1
                print(f"{name}: differs from its golden (exit status {run.returncode})")
                for line in sorted(set(expected) ^ set(actual)):
                    print(f"  {'-' if line in expected else '+'} {line}")
            else:
                print(f"{name}: matches its golden")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
