#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Self-test of build-debug-components.py: how it reads components.txt, and what it calls a difference, on fixtures;
and that every row of the committed table has its source and its component. It needs no SDK."""

import importlib.util
import pathlib
import sys
import tempfile
import unittest

SCRIPT = pathlib.Path(__file__).resolve().parent / "build-debug-components.py"


def loadBuilder():
    """Loads build-debug-components.py by path: its name is not an importable module name."""
    sys.dont_write_bytecode = True  # leave no __pycache__ in the source tree
    spec = importlib.util.spec_from_file_location("build_debug_components", SCRIPT)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


builder = loadBuilder()


class Table(unittest.TestCase):
    def test_rowsHaveASourceAndFlags(self):
        self.assertEqual(builder.parseComponents("# text\n\na | a.c | -O0 -g\n", ValueError),
                         [("a", "a.c", ["-O0", "-g"])])

    def test_malformedRowsAreRefused(self):
        for text in ("a | a.c", "a | | -g", "a | a.c | -g | more", "a | a.c | -g\na | b.c | -g"):
            with self.subTest(text), self.assertRaises(ValueError):
                builder.parseComponents(text, ValueError)

    def test_committedRowsAreWhole(self):
        rows = builder.parseComponents((builder.COMPONENTS / "components.txt").read_text(encoding="utf-8"), ValueError)
        self.assertTrue(rows)
        for name, source, _ in rows:
            self.assertTrue((builder.COMPONENTS / source).is_file(), source)
            self.assertTrue((builder.COMPONENTS / f"{name}.wasm").is_file(), name)
        self.assertEqual({path.stem for path in builder.COMPONENTS.glob("*.wasm")}, {row[0] for row in rows})


class Differences(unittest.TestCase):
    def test_eachKindIsNamed(self):
        with tempfile.TemporaryDirectory() as directory:
            committed = pathlib.Path(directory)
            (committed / "same.wasm").write_bytes(b"1")
            (committed / "other.wasm").write_bytes(b"1")
            (committed / "stale.wasm").write_bytes(b"1")
            built = {"same.wasm": b"1", "other.wasm": b"2", "new.wasm": b"3"}
            self.assertEqual(builder.differences(built, committed),
                             ["stale.wasm: no row of components.txt builds it", "new.wasm: not committed",
                              "other.wasm: not what its source builds"])


if __name__ == "__main__":
    unittest.main()
