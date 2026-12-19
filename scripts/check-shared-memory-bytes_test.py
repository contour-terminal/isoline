#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""The self-test of check-shared-memory-bytes.py, on trees it writes to a temporary directory."""

import importlib.util
import pathlib
import sys
import tempfile
import unittest

SCRIPT = pathlib.Path(__file__).resolve().parent / "check-shared-memory-bytes.py"


def loadChecker():
    """Loads check-shared-memory-bytes.py by path: its name is not an importable module name."""
    sys.dont_write_bytecode = True  # leave no __pycache__ in the source tree
    spec = importlib.util.spec_from_file_location("check_shared_memory_bytes", SCRIPT)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


CHECKER = loadChecker()
ROW = "runtime/Caller.cpp | 2 | reason\n"


class CheckSharedMemoryBytes(unittest.TestCase):
    def tree(self, files: dict[str, str], rows: str) -> pathlib.Path:
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        root = pathlib.Path(directory.name)
        for name, text in files.items():
            path = root / "src/isoline" / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(text, encoding="utf-8")
        (root / "scripts").mkdir()
        (root / CHECKER.ROWS).write_text("# rows\n" + rows, encoding="utf-8")
        return root

    def test_listed_calls_pass(self):
        root = self.tree({"runtime/Caller.cpp": "a.bytes(); context.callerMemory(0);"}, ROW)
        self.assertEqual(CHECKER.check(root), [])

    def test_a_new_call_fails(self):
        root = self.tree({"runtime/Caller.cpp": "a.bytes(); b->bytes(); context.callerMemory(0);"}, ROW)
        problems = CHECKER.check(root)
        self.assertEqual(len(problems), 1)
        self.assertIn("src/isoline/runtime/Caller.cpp: 3 calls", problems[0])

    def test_an_unchecked_call_counts_too(self):
        root = self.tree({"runtime/Caller.cpp": "a.unsharedBytes(); b->unsharedBytes(); context.callerMemory(0);"}, ROW)
        problems = CHECKER.check(root)
        self.assertEqual(len(problems), 1)
        self.assertIn("src/isoline/runtime/Caller.cpp: 3 calls", problems[0])

    def test_a_file_without_a_row_fails(self):
        root = self.tree({"runtime/Caller.cpp": "a.bytes(); b.bytes();", "api/New.hpp": "x->bytes();"}, ROW)
        problems = CHECKER.check(root)
        self.assertEqual(len(problems), 1)
        self.assertIn("api/New.hpp: 1 calls of a memory's bytes, 0 listed", problems[0])

    def test_a_stale_row_fails(self):
        root = self.tree({"runtime/Caller.cpp": "a.bytes(); b.bytes();"}, ROW + "api/Gone.cpp | 1 | reason\n")
        problems = CHECKER.check(root)
        self.assertEqual(len(problems), 1)
        self.assertIn("api/Gone.cpp: 0 calls", problems[0])

    def test_comments_literals_tests_and_testing_are_not_counted(self):
        root = self.tree(
            {
                "runtime/Caller.cpp": 'a.bytes(); // b.bytes()\n/* c.bytes() */ auto s = "d.bytes()"; e.bytes();',
                "runtime/Caller_test.cpp": "a.bytes();",
                "runtime/testing/Helper.hpp": "a.bytes();",
                "runtime/Other.cpp": "bytes(); abytes();",
            },
            ROW,
        )
        self.assertEqual(CHECKER.check(root), [])

    def test_a_line_that_is_no_row_fails(self):
        root = self.tree({"runtime/Caller.cpp": "a.bytes(); b.bytes();"}, ROW + "runtime/X.cpp | many | reason\n")
        problems = CHECKER.check(root)
        self.assertEqual(len(problems), 1)
        self.assertIn("not a row", problems[0])

    def test_the_repository_passes(self):
        self.assertEqual(CHECKER.check(SCRIPT.parent.parent), [])


if __name__ == "__main__":
    unittest.main()
