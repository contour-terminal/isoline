#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Tests for check-lowering-data.py over small fixture trees."""

import contextlib
import importlib.util
import io
import pathlib
import sys
import tempfile
import unittest

SPEC = importlib.util.spec_from_file_location(
    "checkLoweringData", pathlib.Path(__file__).with_name("check-lowering-data.py"))
checkLoweringData = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(checkLoweringData)

X86_ROWS = """\
// a comment
ISOLINE_SELECTION(I32Add,     I32Add,     Any, Baseline, 1, steps(I32Add))
ISOLINE_SELECTION(I32Const,   I32Const,   Any, Baseline, 1, special(Constant))
ISOLINE_SELECTION(I8x16Ne,    I8x16Ne,    Any, Baseline, 2, vectorSequence(NotEqualBytes))
ISOLINE_SELECTION(I32Sub,     I32Sub,     Any, Baseline, 1, of(Binary, Sub32RR))
"""

ARM64_ROWS = """\
ISOLINE_ARM64_SELECTION(I32Add,  I32Add,  Any, Baseline, 1, of(Binary, AddW))
ISOLINE_ARM64_SELECTION(I8x16Ne, I8x16Ne, Any, Baseline, 2, sequence(NotEqualBytes))
"""

MEANINGS = """\
ISOLINE_OPERATION_MEANING(I32Add, 3, ([](auto& build) { return operationTerms(build.constant(0, 32)); }))
ISOLINE_TRAPPING_OPERATION_MEANING(I8x16Ne, 97, Unreachable, ([](auto& build) { return x; }))
"""


class CheckLoweringDataTest(unittest.TestCase):
    def tree(self, directory, lists=None):
        root = pathlib.Path(directory)
        for relative, text in ((checkLoweringData.TARGETS["x86_64"][0], X86_ROWS),
                               (checkLoweringData.TARGETS["arm64"][0], ARM64_ROWS),
                               (checkLoweringData.MEANINGS, MEANINGS)):
            (root / relative).parent.mkdir(parents=True, exist_ok=True)
            (root / relative).write_text(text, encoding="utf-8")
        if lists is not None:
            (root / checkLoweringData.LISTS).parent.mkdir(parents=True, exist_ok=True)
            (root / checkLoweringData.LISTS).write_text(lists, encoding="utf-8")
        return root

    def run_main(self, *argv):
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()) as errors:
            code = checkLoweringData.main(list(argv))
        return code, errors.getvalue()

    def test_listsMatchTheTables(self):
        with tempfile.TemporaryDirectory() as directory:
            root = self.tree(directory)
            computed = checkLoweringData.computeLists(root)
            self.assertEqual(computed["emitter"], {"x86_64:I32Const", "x86_64:I32Sub", "arm64:I32Add"})
            self.assertEqual(computed["meaning"], {"x86_64:I32Const", "x86_64:I32Sub"})
            self.assertEqual(self.run_main("--root", directory, "--write"), (0, ""))
            self.assertEqual(self.run_main("--root", directory)[0], 0)

    def test_aRowThatJoinsAListIsRefused(self):
        with tempfile.TemporaryDirectory() as directory:
            self.tree(directory, "[emitter]\nx86_64:I32Const\nx86_64:I32Sub\n[meaning]\nx86_64:I32Const\n"
                                 "x86_64:I32Sub\n")
            code, errors = self.run_main("--root", directory)
            self.assertEqual(code, 1)
            self.assertIn("[emitter] arm64:I32Add joins the list", errors)

    def test_aRowThatLeftAListMustBeRemovedFromIt(self):
        with tempfile.TemporaryDirectory() as directory:
            self.tree(directory, "[emitter]\narm64:I32Add\nx86_64:I32Add\nx86_64:I32Const\nx86_64:I32Sub\n"
                                 "[meaning]\nx86_64:I32Const\nx86_64:I32Sub\n")
            code, errors = self.run_main("--root", directory)
            self.assertEqual(code, 1)
            self.assertIn("[emitter] x86_64:I32Add has left the list", errors)

    def test_theListsOnlyShrinkAgainstTheBase(self):
        with tempfile.TemporaryDirectory() as directory:
            root = self.tree(directory)
            self.run_main("--root", directory, "--write")
            base = root / "base.txt"
            base.write_text("[emitter]\nx86_64:I32Const\nx86_64:I32Sub\n[meaning]\nx86_64:I32Const\nx86_64:I32Sub\n",
                            encoding="utf-8")
            code, errors = self.run_main("--root", directory, "--base", str(base))
            self.assertEqual(code, 1)
            self.assertIn("[emitter] arm64:I32Add is new against the base", errors)

    def test_everyMeaningMacroNamesItsOperation(self):
        text = MEANINGS + ("ISOLINE_IMMEDIATE_TRAPPING_OPERATION_MEANING(CheckTable, 40, "
                           "([](auto& build) { return x; }))\n")
        self.assertEqual(checkLoweringData.meaningsOf(text), {"I32Add", "I8x16Ne", "CheckTable"})
        self.assertEqual(checkLoweringData.meaningsOf("ISOLINE_OPERATION_MEANING_ROW(Name, Trap, Source)\n"), set())

    def test_nestedArgumentsAreOneArgument(self):
        self.assertEqual(checkLoweringData.splitArguments("A, B(c, d), E"), ["A", "B(c, d)", "E"])


if __name__ == "__main__":
    unittest.main()
