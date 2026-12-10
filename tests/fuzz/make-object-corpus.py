#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Writes the seeds of isoline_object_fuzzer into out/corpus/object/ (never committed).

Usage: make-object-corpus.py [BUILD_DIR] [CORPUS_DIR]

Two sources, both sealed under cache::testing::fixedSealingKey(), the fuzzer's key:
  * isoline-object-seeds: the sample modules' payloads and objects for x86-64 and arm64 (compiled on any host)
    and, where the host runs compiled code, the engine's own envelopes (mode 1).
  * isoline_spec_runner --write-objects: the objects of the spec suite's modules, each written twice, as a
    mode-0 input and as a mode-1 input. They are the engine's own identity on this host; mode 1 splices it
    anyway. Skipped, with a notice, when the runner is not built; a spec file whose runner fails fails the script.

The corpus directory is emptied first, so it holds this run's seeds and nothing from an earlier layout.
"""
import pathlib
import platform
import shutil
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[2]

# The spec files whose objects seed the corpus (`<path under tests/spec/wasm3/core>`): between them the
# compiler's every operation family, calls, tables, memories. The runner is told how many commands each one
# skips under the compiled engine, which tests/spec/compiled-skips.txt pins, and how many of its modules stay
# outside the object route, which tests/spec/object-outside.txt pins (none where a file has no row).
SPEC_FILES = ["address", "block", "br_table", "call", "call_indirect", "conversions", "f64", "func", "i64",
              "loop", "memory", "memory_grow", "select"]


# The architecture compiled-skips.txt names this host's target by (a compiler::machine::Architecture enumerator),
# by the machine name Python reports; none for a host no backend generates code for.
HOST_ARCHITECTURES = {"x86_64": "X64", "amd64": "X64", "aarch64": "Arm64", "arm64": "Arm64"}


def pinned_counts(pins: str) -> dict[str, int]:
    """The counts of the wasm3 core rows of the pin file tests/spec/<pins> (`<source> <path> <count>`, and in
    compiled-skips.txt an optional architecture: such a row counts on that target alone), by file path, for this
    host."""
    host = HOST_ARCHITECTURES.get(platform.machine().lower())
    counts = {}
    for line in (ROOT / "tests" / "spec" / pins).read_text().splitlines():
        fields = line.split()
        if len(fields) not in (3, 4) or line.startswith("#") or (len(fields) == 4 and fields[3] != host):
            continue
        if fields[0] == "wasm3" and fields[1].startswith("core/"):
            name = fields[1].removeprefix("core/")
            counts[name] = counts.get(name, 0) + int(fields[2])
    return counts

# The first byte of an input names its mode (ObjectMode in ObjectFuzzTargets.hpp).
VERIFY_OBJECT = b"\x00"
LOAD_PRECOMPILED = b"\x01"


def write_spec_seeds(build: pathlib.Path, corpus: pathlib.Path) -> tuple[int, int]:
    """Adds the spec runner's objects to the corpus; returns how many files it wrote and how many spec files failed."""
    runner = build / "tests" / "spec" / "isoline_spec_runner"
    if not runner.exists():
        print(f"make-object-corpus.py: {runner} is not built; the spec objects are left out", file=sys.stderr)
        return 0, 0
    written = 0
    failed = 0
    with tempfile.TemporaryDirectory(prefix="isoline-spec-objects-") as scratch:
        skips_of = pinned_counts("compiled-skips.txt")
        outside_of = pinned_counts("object-outside.txt")
        for name in SPEC_FILES:
            directory = pathlib.Path(scratch) / name
            result = subprocess.run(
                [str(runner), str(ROOT / "tests" / "spec" / "wasm3" / "core" / name), str(skips_of.get(name, 0)),
                 "--features", "wasm3", "--engine", "compiled", "--via-object", "alternate",
                 "--expect-outside", str(outside_of.get(name, 0)), "--write-objects", str(directory)],
                check=False, capture_output=True, text=True)
            if result.returncode != 0:
                print(f"make-object-corpus.py: spec file {name} wrote no objects (status {result.returncode}): "
                      f"{result.stderr.strip() or result.stdout.strip()[-200:]}", file=sys.stderr)
                failed += 1
                continue
            for object_file in sorted(directory.glob("*.isoline")):
                body = object_file.read_bytes()
                for mode, label in ((VERIFY_OBJECT, "m0"), (LOAD_PRECOMPILED, "m1")):
                    (corpus / f"spec-{object_file.stem}-{label}").write_bytes(mode + body)
                    written += 1
    return written, failed


def main(argv: list[str]) -> int:
    build = pathlib.Path(argv[1]) if len(argv) > 1 else ROOT / "out" / "clang-fuzz"
    corpus = pathlib.Path(argv[2]) if len(argv) > 2 else ROOT / "out" / "corpus" / "object"
    tool = build / "tests" / "fuzz" / "isoline-object-seeds"
    if not tool.exists():
        print(f"make-object-corpus.py: {tool} is not built (cmake --build --target isoline-object-seeds)", file=sys.stderr)
        return 1
    # The seeds are exactly what this run writes: an earlier layout's files (another key, another naming) go.
    shutil.rmtree(corpus, ignore_errors=True)
    corpus.mkdir(parents=True, exist_ok=True)
    status = subprocess.run([str(tool), str(corpus)], check=False).returncode
    if status != 0:
        return status
    written, failed = write_spec_seeds(build, corpus)
    print(f"make-object-corpus.py: {written} spec object seeds written to {corpus}")
    if failed:
        print(f"make-object-corpus.py: {failed} spec file(s) failed; the seed set would be smaller than it should be",
              file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
