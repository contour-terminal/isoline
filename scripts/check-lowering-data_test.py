#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Tests for check-lowering-data.py over small fixture trees."""

import contextlib
import importlib.util
import io
import pathlib
import shutil
import subprocess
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

X86_PROVIDERS = """\
// a comment
ISOLINE_X86_64_STEP_PROVIDER(ZeroExtended, EmitsCode, "its operand zero-extended")
ISOLINE_X86_64_STEP_PROVIDER(Reserve,      EmitsNothing, "creates a register")
"""

ARM64_PROVIDERS = """\
ISOLINE_ARM64_STEP_PROVIDER(SameAs,    EmitsNothing, "the register of its operand")
ISOLINE_ARM64_STEP_PROVIDER(TableView, EmitsCode, "the table's view")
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
                               (checkLoweringData.MEANINGS, MEANINGS),
                               (checkLoweringData.PROVIDERS["x86_64"][0], X86_PROVIDERS),
                               (checkLoweringData.PROVIDERS["arm64"][0], ARM64_PROVIDERS)):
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
            self.assertEqual(computed["provider"], {"x86_64:ZeroExtended", "arm64:TableView"})
            self.assertEqual(self.run_main("--root", directory, "--write"), (0, ""))
            self.assertEqual(self.run_main("--root", directory)[0], 0)

    def test_aRowThatJoinsAListIsRefused(self):
        with tempfile.TemporaryDirectory() as directory:
            self.tree(directory, "[emitter]\nx86_64:I32Const\nx86_64:I32Sub\n[meaning]\nx86_64:I32Const\n"
                                 "x86_64:I32Sub\n" + self.PROVIDERS)
            code, errors = self.run_main("--root", directory)
            self.assertEqual(code, 1)
            self.assertIn("[emitter] arm64:I32Add joins the list", errors)

    def test_aRowThatLeftAListMustBeRemovedFromIt(self):
        with tempfile.TemporaryDirectory() as directory:
            self.tree(directory, "[emitter]\narm64:I32Add\nx86_64:I32Add\nx86_64:I32Const\nx86_64:I32Sub\n"
                                 "[meaning]\nx86_64:I32Const\nx86_64:I32Sub\n" + self.PROVIDERS)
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

    def git(self, root, *arguments):
        subprocess.run(["git", "-C", str(root), "-c", "user.name=lint", "-c", "user.email=lint@example.invalid",
                        "-c", "commit.gpgsign=false", *arguments], check=True, capture_output=True)

    def gitTree(self, directory, baseLists):
        """A git checkout whose origin/master has @p baseLists as its lists file, its HEAD a commit after it."""
        root = self.tree(directory, baseLists)
        self.git(root, "init", "-q")
        self.git(root, "add", "-A")
        self.git(root, "commit", "-q", "-m", "base")
        self.git(root, "update-ref", "refs/remotes/origin/master", "HEAD")
        return root

    PROVIDERS = "[provider]\narm64:TableView\nx86_64:ZeroExtended\n"
    BASE_LISTS = ("[emitter]\nx86_64:I32Const\nx86_64:I32Sub\n[meaning]\nx86_64:I32Const\nx86_64:I32Sub\n"
                  + PROVIDERS)

    @unittest.skipIf(shutil.which("git") is None, "needs git")
    def test_theBaseIsTheMergeBaseWithOriginMaster(self):
        # The lists grew by a line that matches the tables: refused against the merge base, without --base.
        with tempfile.TemporaryDirectory() as directory:
            root = self.gitTree(directory, self.BASE_LISTS)
            self.run_main("--root", directory, "--write")
            self.git(root, "commit", "-q", "-am", "grow")
            code, errors = self.run_main("--root", directory)
            self.assertEqual(code, 1)
            self.assertIn("[emitter] arm64:I32Add is new against the base", errors)
            self.assertEqual(self.run_main("--root", directory, "--no-git-base")[0], 0)

    @unittest.skipIf(shutil.which("git") is None, "needs git")
    def test_shrinkingAgainstTheMergeBaseIsAccepted(self):
        with tempfile.TemporaryDirectory() as directory:
            root = self.gitTree(directory, self.BASE_LISTS.replace("[emitter]\n", "[emitter]\narm64:I32Add\n"
                                                                   "x86_64:I8x16Ne\n"))
            self.run_main("--root", directory, "--write")
            self.git(root, "commit", "-q", "-am", "shrink")
            self.assertEqual(self.run_main("--root", directory), (0, ""))

    @unittest.skipIf(shutil.which("git") is None, "needs git")
    def test_withoutTheRefThereIsNoBase(self):
        with tempfile.TemporaryDirectory() as directory:
            root = self.gitTree(directory, self.BASE_LISTS)
            self.git(root, "update-ref", "-d", "refs/remotes/origin/master")
            self.run_main("--root", directory, "--write")
            self.assertEqual(self.run_main("--root", directory), (0, ""))

    @unittest.skipIf(shutil.which("git") is None, "needs git")
    def test_aFileTheMergeBaseLacksHasNoBase(self):
        with tempfile.TemporaryDirectory() as directory:
            root = self.gitTree(directory, self.BASE_LISTS)
            self.git(root, "rm", "-q", "--cached", str(checkLoweringData.LISTS))
            self.git(root, "commit", "-q", "-m", "no lists")
            self.git(root, "update-ref", "refs/remotes/origin/master", "HEAD")
            self.run_main("--root", directory, "--write")
            self.assertEqual(self.run_main("--root", directory), (0, ""))

    def test_outsideGitThereIsNoBase(self):
        with tempfile.TemporaryDirectory() as directory:
            self.tree(directory)
            self.run_main("--root", directory, "--write")
            self.assertEqual(self.run_main("--root", directory), (0, ""))

    def test_aSectionTheBaseHasNoHeadingForIsNotHeld(self):
        with tempfile.TemporaryDirectory() as directory:
            root = self.tree(directory)
            self.run_main("--root", directory, "--write")
            base = root / "base.txt"
            base.write_text("[emitter]\narm64:I32Add\nx86_64:I32Const\nx86_64:I32Sub\n", encoding="utf-8")
            self.assertEqual(self.run_main("--root", directory, "--base", str(base)), (0, ""))

    def test_aProviderThatEmitsCodeIsListed(self):
        # A provider that emits code joins [provider] only by its table's row: unlisted, it is refused.
        with tempfile.TemporaryDirectory() as directory:
            self.tree(directory, "[emitter]\narm64:I32Add\nx86_64:I32Const\nx86_64:I32Sub\n[meaning]\n"
                                 "x86_64:I32Const\nx86_64:I32Sub\n[provider]\narm64:TableView\n")
            code, errors = self.run_main("--root", directory, "--no-git-base")
            self.assertEqual(code, 1)
            self.assertIn("[provider] x86_64:ZeroExtended joins the list", errors)

    def test_theProvidersOnlyShrinkAgainstTheBase(self):
        with tempfile.TemporaryDirectory() as directory:
            root = self.tree(directory)
            self.run_main("--root", directory, "--write")
            base = root / "base.txt"
            base.write_text(self.BASE_LISTS.replace("arm64:TableView\n", "").replace(
                "[emitter]\n", "[emitter]\narm64:I32Add\n"), encoding="utf-8")
            code, errors = self.run_main("--root", directory, "--base", str(base))
            self.assertEqual(code, 1)
            self.assertIn("[provider] arm64:TableView is new against the base", errors)

    def test_aProviderRowNamesItsEffect(self):
        self.assertEqual(checkLoweringData.providersOf(X86_PROVIDERS, "ISOLINE_X86_64_STEP_PROVIDER"),
                         {"ZeroExtended": "EmitsCode", "Reserve": "EmitsNothing"})
        with self.assertRaises(SystemExit):
            checkLoweringData.providersOf("ISOLINE_X86_64_STEP_PROVIDER(Odd, Sometimes, \"x\")\n",
                                          "ISOLINE_X86_64_STEP_PROVIDER")

    def test_everyMeaningMacroNamesItsOperation(self):
        text = MEANINGS + ("ISOLINE_IMMEDIATE_TRAPPING_OPERATION_MEANING(CheckTable, 40, "
                           "([](auto& build) { return x; }))\n")
        self.assertEqual(checkLoweringData.meaningsOf(text), {"I32Add", "I8x16Ne", "CheckTable"})
        self.assertEqual(checkLoweringData.meaningsOf("ISOLINE_OPERATION_MEANING_ROW(Name, Trap, Source)\n"), set())

    def test_relaxedMeaningMacroCounts(self):
        # A relaxed operation's meaning, one row per choice (#528's E11), gives its rows a meaning, the macro's
        # first argument its operation, not its choice.
        relaxed = ("ISOLINE_RELAXED_OPERATION_MEANING(I32Sub, 0, 3, ([](auto& build) { return x; }))\n"
                   "ISOLINE_RELAXED_OPERATION_MEANING(I32Sub, 1, 3, ([](auto& build) { return x; }))\n")
        self.assertEqual(checkLoweringData.meaningsOf(relaxed), {"I32Sub"})
        with tempfile.TemporaryDirectory() as directory:
            root = self.tree(directory)
            (root / checkLoweringData.MEANINGS).write_text(MEANINGS + relaxed, encoding="utf-8")
            self.assertEqual(checkLoweringData.computeLists(root)["meaning"], {"x86_64:I32Const"})

    def test_includedMeaningFilesCount(self):
        # The per-stage files OperationMeanings.def includes give meanings as its own rows do.
        with tempfile.TemporaryDirectory() as directory:
            root = self.tree(directory)
            (root / checkLoweringData.MEANINGS).write_text(
                MEANINGS + "#include <isoline/compiler/intermediate/OperationMeaningsFloat.def>\n", encoding="utf-8")
            (root / checkLoweringData.MEANINGS).with_name("OperationMeaningsFloat.def").write_text(
                "ISOLINE_OPERATION_MEANING(I32Const, 1, ([](auto& build) { return x; }))\n", encoding="utf-8")
            self.assertEqual(checkLoweringData.computeLists(root)["meaning"], {"x86_64:I32Sub"})
            (root / checkLoweringData.MEANINGS).with_name("OperationMeaningsFloat.def").unlink()
            with self.assertRaises(SystemExit):
                checkLoweringData.computeLists(root)

    def test_stubCallIsData(self):
        # A stub call by its StubRows.def row (#528's E6) is data on both targets: its row leaves [emitter].
        with tempfile.TemporaryDirectory() as directory:
            root = self.tree(directory)
            for target in ("x86_64", "arm64"):
                table, macro, _ = checkLoweringData.TARGETS[target]
                (root / table).write_text(f"{macro}(F32Ceil, F32Ceil, Any, Baseline, 8, "
                                          "stubCall(StubRowId::FloatRoundF32Ceil))\n", encoding="utf-8")
            computed = checkLoweringData.computeLists(root)
            self.assertEqual(computed["emitter"], set())
            self.assertEqual(computed["meaning"], {"x86_64:F32Ceil", "arm64:F32Ceil"})

    def test_nestedArgumentsAreOneArgument(self):
        self.assertEqual(checkLoweringData.splitArguments("A, B(c, d), E"), ["A", "B(c, d)", "E"])


if __name__ == "__main__":
    unittest.main()
