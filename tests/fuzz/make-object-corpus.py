#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Writes the seeds of isoline_object_fuzzer into out/corpus/object/ (never committed).

Usage: make-object-corpus.py [BUILD_DIR] [CORPUS_DIR]

The interim seeds come from isoline-object-seeds: sealed objects (mode 0) and bare payloads (mode 2) of the
object tests' sample modules. Task 11's `--write-objects` runner adds the selftest modules' own objects
(mode 1's seeds) beside them, once that exists.
"""
import pathlib
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]


def main(argv: list[str]) -> int:
    build = pathlib.Path(argv[1]) if len(argv) > 1 else ROOT / "out" / "clang-fuzz"
    corpus = pathlib.Path(argv[2]) if len(argv) > 2 else ROOT / "out" / "corpus" / "object"
    tool = build / "tests" / "fuzz" / "isoline-object-seeds"
    if not tool.exists():
        print(f"make-object-corpus.py: {tool} is not built (cmake --build --target isoline-object-seeds)", file=sys.stderr)
        return 1
    return subprocess.run([str(tool), str(corpus)], check=False).returncode


if __name__ == "__main__":
    sys.exit(main(sys.argv))
