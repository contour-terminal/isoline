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

X86_INSTRUCTIONS = """\
/// x86-64's pseudo-instructions.
enum class Pseudo : uint8_t
{
    Branch,     ///< Terminator: on a General Use, to its first label, else its second.
    Return = 4, ///< Terminator: the epilogue and ret, reading the internal result registers, then
                ///< the bytes ret pops, Immediate, Use.
    /* An atomic loop, a block comment, with commas. */
    AtomicLoop
};
"""

ARM64_INSTRUCTIONS = """\
enum class Pseudo : uint8_t
{
    /// A General Def, then the constant, then its OperandWidth: one to four words.
    MoveConstant,
    Entry, // emits nothing where it stands
};
"""

X86_EXPANSIONS = """\
// every pseudo has rows
ISOLINE_X86_64_EXPANSION_ROW(Branch, steps)
ISOLINE_X86_64_EXPANSION_ROW(Return, steps)
ISOLINE_X86_64_EXPANSION_ROW(AtomicLoop, steps)
"""

ARM64_EXPANSIONS = """\
ISOLINE_ARM64_EXPANSION_ROW(MoveConstant, steps)
ISOLINE_ARM64_EXPANSION_ROW(Entry, steps)
"""

X86_TARGET = """\
/// The routines.
enum class RoutineKind : uint8_t
{
    EntryTrampoline, ///< The entry trampoline, the trap exit's start, its frame.
    HostAdapter,     ///< A typed leaf host adapter.
};
"""

ARM64_TARGET = X86_TARGET.replace("HostAdapter, ", "TypedEntry,  ")

X86_ROUTINES = """\
ISOLINE_X86_64_ROUTINE(EntryTrampoline, rows)
ISOLINE_X86_64_ROUTINE(HostAdapter, rows)
"""

ARM64_ROUTINES = """\
ISOLINE_ARM64_ROUTINE(EntryTrampoline, rows)
ISOLINE_ARM64_ROUTINE(TypedEntry, rows)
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
                               (checkLoweringData.PROVIDERS["arm64"][0], ARM64_PROVIDERS),
                               (checkLoweringData.EXPANSIONS["x86_64"][0], X86_INSTRUCTIONS),
                               (checkLoweringData.EXPANSIONS["x86_64"][1], X86_EXPANSIONS),
                               (checkLoweringData.EXPANSIONS["arm64"][0], ARM64_INSTRUCTIONS),
                               (checkLoweringData.EXPANSIONS["arm64"][1], ARM64_EXPANSIONS),
                               (checkLoweringData.ROUTINES["x86_64"][0], X86_TARGET),
                               (checkLoweringData.ROUTINES["x86_64"][1], X86_ROUTINES),
                               (checkLoweringData.ROUTINES["arm64"][0], ARM64_TARGET),
                               (checkLoweringData.ROUTINES["arm64"][1], ARM64_ROUTINES)):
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
            # The file's first version: the merge base is there, so a required base is satisfied.
            self.assertEqual(self.run_main("--root", directory, "--require-base"), (0, ""))

    @unittest.skipIf(shutil.which("git") is None, "needs git")
    def test_aRequiredBaseThatIsMissingFails(self):
        # CI's shallow checkouts have no merge base: where --require-base asks for one, finding none fails.
        with tempfile.TemporaryDirectory() as directory:
            root = self.gitTree(directory, self.BASE_LISTS)
            self.git(root, "update-ref", "-d", "refs/remotes/origin/master")
            self.run_main("--root", directory, "--write")
            code, errors = self.run_main("--root", directory, "--require-base")
            self.assertEqual(code, 1)
            self.assertIn("no base to compare with", errors)
            self.assertEqual(self.run_main("--root", directory, "--require-base", "--no-git-base")[0], 1)

    @unittest.skipIf(shutil.which("git") is None, "needs git")
    def test_aRequiredBaseThatIsFoundIsHeld(self):
        with tempfile.TemporaryDirectory() as directory:
            root = self.gitTree(directory, self.BASE_LISTS)
            self.run_main("--root", directory, "--write")
            self.git(root, "commit", "-q", "-am", "grow")
            code, errors = self.run_main("--root", directory, "--require-base")
            self.assertEqual(code, 1)
            self.assertIn("[emitter] arm64:I32Add is new against the base", errors)
            base = root / "base.txt"
            base.write_text((root / checkLoweringData.LISTS).read_text(encoding="utf-8"), encoding="utf-8")
            self.assertEqual(self.run_main("--root", directory, "--require-base", "--base", str(base)), (0, ""))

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

    def test_contractMeaningMacroCounts(self):
        # A contract meaning (#541's E19) gives its operation a meaning, its first argument the operation; its
        # contract names the stub the operation calls, which contractMeaningsOf() reads, over lines; a row whose
        # contract names no stub, or of other than four arguments, is refused.
        contract = ("ISOLINE_CONTRACT_OPERATION_MEANING(I32Const,\n"
                    "    contractOf(RuntimeStub::AllocateObject, { ContractEffect::Traps,\n"
                    "                                              ContractEffect::Collects }),\n"
                    "    4, ([](auto& build) { return x; }))\n")
        self.assertEqual(checkLoweringData.meaningsOf(contract), {"I32Const"})
        self.assertEqual(checkLoweringData.contractMeaningsOf(contract), {"I32Const": "AllocateObject"})
        with tempfile.TemporaryDirectory() as directory:
            root = self.tree(directory)
            (root / checkLoweringData.MEANINGS).write_text(MEANINGS + contract, encoding="utf-8")
            self.assertEqual(checkLoweringData.computeLists(root)["meaning"], {"x86_64:I32Sub"})
            for malformed in ("ISOLINE_CONTRACT_OPERATION_MEANING(I32Const, 4, ([](auto& build) { return x; }))\n",
                              "ISOLINE_CONTRACT_OPERATION_MEANING(I32Const, contractOf(Stub), 4, ([](auto& b) {}))\n"):
                (root / checkLoweringData.MEANINGS).write_text(MEANINGS + malformed, encoding="utf-8")
                with self.assertRaises(SystemExit):
                    checkLoweringData.computeLists(root)

    def test_callContractNamesItsCalleeKind(self):
        # A call's contract meaning (#541's L4) names the callee kind its operands name instead of a stub; a kind
        # not of CALLEE_KINDS (Stub, which names its stub, or none at all) is refused.
        call = ("ISOLINE_CONTRACT_OPERATION_MEANING(I32Const,\n"
                "    contractOf(CalleeKind::Function, CallEffects, CallOperands::Omitted),\n"
                "    2, ([](auto& build) { return x; }))\n")
        self.assertEqual(checkLoweringData.meaningsOf(call), {"I32Const"})
        self.assertEqual(checkLoweringData.contractMeaningsOf(call), {"I32Const": "CalleeKind::Function"})
        with tempfile.TemporaryDirectory() as directory:
            root = self.tree(directory)
            (root / checkLoweringData.MEANINGS).write_text(MEANINGS + call, encoding="utf-8")
            self.assertEqual(checkLoweringData.computeLists(root)["meaning"], {"x86_64:I32Sub"})
            for kind in ("Stub", "Unknown"):
                malformed = call.replace("CalleeKind::Function", f"CalleeKind::{kind}")
                (root / checkLoweringData.MEANINGS).write_text(MEANINGS + malformed, encoding="utf-8")
                with self.assertRaises(SystemExit):
                    checkLoweringData.computeLists(root)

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

    def test_expansionListsEveryPseudoWithoutRows(self):
        # A pseudo is listed unless its target's ExpansionRows.def has a row for it; without the file, none has.
        with tempfile.TemporaryDirectory() as directory:
            root = self.tree(directory)
            self.assertEqual(checkLoweringData.computeLists(root)["expansion"], set())
            (root / checkLoweringData.EXPANSIONS["x86_64"][1]).write_text(
                X86_EXPANSIONS.replace("ISOLINE_X86_64_EXPANSION_ROW(AtomicLoop, steps)\n", ""), encoding="utf-8")
            (root / checkLoweringData.EXPANSIONS["arm64"][1]).unlink()
            self.assertEqual(checkLoweringData.computeLists(root)["expansion"],
                             {"x86_64:AtomicLoop", "arm64:MoveConstant", "arm64:Entry"})
            self.assertEqual(self.run_main("--root", directory, "--write"), (0, ""))
            self.assertIn("[expansion]\narm64:Entry\narm64:MoveConstant\nx86_64:AtomicLoop\n",
                          (root / checkLoweringData.LISTS).read_text(encoding="utf-8"))
            self.assertEqual(self.run_main("--root", directory, "--no-git-base")[0], 0)
            # A row of no pseudo of the enum is refused, as is a header without the enum.
            (root / checkLoweringData.EXPANSIONS["arm64"][1]).write_text(
                "ISOLINE_ARM64_EXPANSION_ROW(Missing, steps)\n", encoding="utf-8")
            with self.assertRaises(SystemExit):
                checkLoweringData.computeLists(root)
            (root / checkLoweringData.EXPANSIONS["arm64"][1]).unlink()
            (root / checkLoweringData.EXPANSIONS["arm64"][0]).write_text("enum class Other {};\n", encoding="utf-8")
            with self.assertRaises(SystemExit):
                checkLoweringData.computeLists(root)

    def test_routineListsEveryRoutineKind(self):
        # A routine is listed unless its target's Routines.def has a row for it; without the file, none has.
        with tempfile.TemporaryDirectory() as directory:
            root = self.tree(directory)
            self.assertEqual(checkLoweringData.computeLists(root)["routine"], set())
            (root / checkLoweringData.ROUTINES["x86_64"][1]).unlink()
            (root / checkLoweringData.ROUTINES["arm64"][1]).write_text("ISOLINE_ARM64_ROUTINE(TypedEntry, rows)\n",
                                                                         encoding="utf-8")
            self.assertEqual(checkLoweringData.computeLists(root)["routine"],
                             {"x86_64:EntryTrampoline", "x86_64:HostAdapter", "arm64:EntryTrampoline"})
            # Unlisted, a routine without rows joins the list, and is refused.
            self.run_main("--root", directory, "--write")
            lists = root / checkLoweringData.LISTS
            lists.write_text(lists.read_text(encoding="utf-8").replace("x86_64:HostAdapter\n", ""),
                             encoding="utf-8")
            code, errors = self.run_main("--root", directory, "--no-git-base")
            self.assertEqual(code, 1)
            self.assertIn("[routine] x86_64:HostAdapter joins the list: give the routine rows", errors)

    def test_newSectionIsNotHeldToItsBase(self):
        # A base of the three lists before #541 has no [expansion] or [routine] heading: both are new, seeded from
        # the tables once, and held to the base only from the commit that has them on.
        with tempfile.TemporaryDirectory() as directory:
            root = self.tree(directory)
            (root / checkLoweringData.EXPANSIONS["x86_64"][1]).unlink()
            (root / checkLoweringData.ROUTINES["arm64"][1]).unlink()
            self.run_main("--root", directory, "--write")
            base = root / "base.txt"
            base.write_text(self.BASE_LISTS.replace("[emitter]\n", "[emitter]\narm64:I32Add\n"), encoding="utf-8")
            self.assertEqual(self.run_main("--root", directory, "--base", str(base)), (0, ""))
            # Once the base has the sections, they only shrink.
            base.write_text((root / checkLoweringData.LISTS).read_text(encoding="utf-8").replace(
                "x86_64:Return\n", ""), encoding="utf-8")
            code, errors = self.run_main("--root", directory, "--base", str(base))
            self.assertEqual(code, 1)
            self.assertIn("[expansion] x86_64:Return is new against the base", errors)
            base.write_text((root / checkLoweringData.LISTS).read_text(encoding="utf-8").replace(
                "arm64:TypedEntry\n", ""), encoding="utf-8")
            code, errors = self.run_main("--root", directory, "--base", str(base))
            self.assertEqual(code, 1)
            self.assertIn("[routine] arm64:TypedEntry is new against the base", errors)

    def test_enumeratorsAreReadPastComments(self):
        self.assertEqual(checkLoweringData.enumeratorsOf(X86_INSTRUCTIONS, "Pseudo"), ["Branch", "Return", "AtomicLoop"])
        self.assertEqual(checkLoweringData.enumeratorsOf(ARM64_INSTRUCTIONS, "Pseudo"), ["MoveConstant", "Entry"])
        self.assertIsNone(checkLoweringData.enumeratorsOf(X86_TARGET, "Pseudo"))

    def test_nestedArgumentsAreOneArgument(self):
        self.assertEqual(checkLoweringData.splitArguments("A, B(c, d), E"), ["A", "B(c, d)", "E"])


if __name__ == "__main__":
    unittest.main()
