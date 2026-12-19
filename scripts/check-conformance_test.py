#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Self-test of check-conformance.py on fixture trees: the block it expects, and when it fails."""

import contextlib
import importlib.util
import io
import pathlib
import sys
import tempfile
import unittest

SCRIPT = pathlib.Path(__file__).resolve().parent / "check-conformance.py"


def loadChecker():
    """Loads check-conformance.py by path: its name is not an importable module name."""
    sys.dont_write_bytecode = True  # leave no __pycache__ in the source tree
    spec = importlib.util.spec_from_file_location("check_conformance", SCRIPT)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


checker = loadChecker()
loadRealImporter = checker.loadImporter


def loadFixtureImporter():
    """The importer with an UNRUNNABLE row of the fixture's own, so the unrunnable block stays exercised: the real
    table is empty since P21 Task 9, when the reference interpreter began to run threads."""
    importer = loadRealImporter()
    importer.UNRUNNABLE = (importer.Unrunnable("threads", "P21 Task 9"),)
    return importer


checker.loadImporter = loadFixtureImporter


def skipEntry(ordinal, line, reason):
    return f"{ordinal} {line} skip {reason.encode('utf-8').hex()}\n"


UNRUNNABLE_REASON = "threads: runs from P21 Task 9: threads must be enabled for shared memories"

FILES = ("wasm3 core/tag 0 pending reference:3 interpreter:5\n"
         "wasm3 core/native 0\n"
         "wasm3 core/zebra 0 pending reference:0 interpreter:2\n"
         "wasm3 core/gc/array exclude GC: the GC proposal's own tests\n"
         "wasm3 core/alpha exclude threads: shared-everything threads\n")

# The block the fixture's data gives: the excluded files, by path.
BLOCK = ("wasm3 core/alpha: threads: shared-everything threads\n"
         "wasm3 core/gc/array: GC: the GC proposal's own tests\n")

# The files with pending commands (P20), each engine's count.
PENDING_BLOCK = ("wasm3 core/tag: reference 3, interpreter 5\n"
                 "wasm3 core/zebra: reference 0, interpreter 2\n")


# The divergences of the imported file, by wast line.
DIVERGENCE_BLOCK = ("wasm3 core/native:7: unknown local $x\n"
                    "wasm3 core/native:12: unknown operator nan:1\n")


# The parity divergences of the imported file.
PARITY_BLOCK = "wasm3 core/native:3: 0x1b sha256:0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef one type, as the reference\n"


# The component suites' blocks of the fixture: none when it has no tests/component-files.txt.
NO_COMPONENT_BLOCKS = {checker.COMPONENT_EXCLUSIONS: "", checker.COMPONENT_SKIPS: "", checker.COMPONENT_RECORDED: "",
                       checker.COMPONENT_DIVERGENCES: ""}


# The commands of the imported files that wait for a proposal Isoline does not run yet, counted per file: the
# skips of those that use a module loaded only, and those modules.
UNRUNNABLE_BLOCK = "wasm3 core/native: 2 skipped, 1 loaded only, threads: runs from P21 Task 9\n"

# The files imported in part.
SELECTION_BLOCK = "wasm3 core/native: lines 3 7 12\n"


def document(lines, divergenceLines=DIVERGENCE_BLOCK, parityLines=PARITY_BLOCK, pendingLines=PENDING_BLOCK,
             unrunnableLines=UNRUNNABLE_BLOCK, selectionLines=SELECTION_BLOCK, components=NO_COMPONENT_BLOCKS):
    def block(name, content):
        return f"{checker.begin(name)}\n```text\n{content}```\n{checker.end(name)}\n"

    return (f"# Conformance\n\nIntro.\n\n{block(checker.EXCLUSIONS, lines)}\nUnrunnable.\n\n"
            f"{block(checker.UNRUNNABLE_BLOCK, unrunnableLines)}\nPending.\n\n"
            f"{block(checker.PENDING, pendingLines)}\nThen.\n\n"
            f"{block(checker.SELECTIONS, selectionLines)}\nMiddle.\n\n"
            f"{block(checker.DIVERGENCES, divergenceLines)}\nAnd.\n\n"
            f"{block(checker.PARITY_DIVERGENCES, parityLines)}\nAfter.\n"
            + "".join(f"\n{block(name, content)}" for name, content in components.items()))


class CheckTest(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.root = pathlib.Path(self.directory.name)
        spec = self.root / "tests" / "spec"
        for path in ("tag", "zebra"):
            (spec / "wasm3" / "core" / path).mkdir(parents=True)
            (spec / "wasm3" / "core" / path / f"{path}.oracle").write_text("commands 9\n", encoding="utf-8")
        (spec / "files.txt").write_text("# a comment\n" + FILES, encoding="utf-8")
        (spec / "wasm3" / "core" / "native").mkdir(parents=True)
        (spec / "wasm3" / "core" / "native" / "native.oracle").write_text(
            "commands 11\n"
            f"5 12 message {'unknown operator nan:1'.encode().hex()}\n"
            "1 3 wasm native.0.wasm\n"
            f"1 3 parity {'0x1b sha256:0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef one type, as the reference'.encode().hex()}\n"
            f"4 7 message {'unknown local $x'.encode().hex()}\n"
            + f"8 16 unrunnable {f'{UNRUNNABLE_REASON} (wast line 16)'.encode().hex()}\n"
            + skipEntry(9, 17, f"{UNRUNNABLE_REASON} (root wast line 16; wast line 17)")
            + skipEntry(10, 18, f"{UNRUNNABLE_REASON} (root wast line 16; wast line 18)"),
            encoding="utf-8")
        (spec / "selections.txt").write_text("wasm3 core/native 12 3 7\n", encoding="utf-8")
        (self.root / "docs").mkdir()
        self.doc = self.root / "docs" / "conformance.md"

    def tearDown(self):
        self.directory.cleanup()

    def check(self, *arguments):
        output = io.StringIO()
        with contextlib.redirect_stdout(output):
            status = checker.main(["--root", str(self.root), *arguments])
        return status, output.getvalue()

    def test_theBlocksListExactlyTheExclusionsAndDivergences(self):
        self.assertEqual(checker.generated(self.root / "tests" / "spec"),
                         {checker.EXCLUSIONS: BLOCK.splitlines(),
                          checker.PENDING: PENDING_BLOCK.splitlines(),
                          checker.UNRUNNABLE_BLOCK: UNRUNNABLE_BLOCK.splitlines(),
                          checker.SELECTIONS: SELECTION_BLOCK.splitlines(),
                          checker.DIVERGENCES: DIVERGENCE_BLOCK.splitlines(),
                          checker.PARITY_DIVERGENCES: PARITY_BLOCK.splitlines(),
                          **{name: [] for name in NO_COMPONENT_BLOCKS}})

    def test_theComponentBlocks(self):
        # A component file's skips by reason, its recorded ones by line, its divergences; an exclusion.
        tests = self.root / "tests"
        (tests / "component-files.txt").write_text(
            "component-model values/x 4 all none\ncomponent-wasmtime gone exclude it needs Wasmtime\n", encoding="utf-8")
        (tests / "component-model" / "values" / "x").mkdir(parents=True)
        (tests / "component-model" / "values" / "x" / "x.oracle").write_text(
            "commands 6\n" + skipEntry(0, 3, "async (P12)") + skipEntry(1, 9, "async (P12)")
            + skipEntry(2, 12, "gated 🧵") + skipEntry(3, 20, "oracle unavailable since 01234567")
            + skipEntry(5, 34, "wasmtime restriction (restrictions.wast:1)")
            + f"4 30 message {'unexpected token'.encode().hex()}\n", encoding="utf-8")
        generated = checker.generated(tests / "spec")
        self.assertEqual(generated[checker.COMPONENT_EXCLUSIONS], ["component-wasmtime gone: it needs Wasmtime"])
        self.assertEqual(generated[checker.COMPONENT_SKIPS],
                         ["component-model values/x: 2 × async (P12)", "component-model values/x: 1 × gated 🧵"])
        self.assertEqual(generated[checker.COMPONENT_RECORDED],
                         ["component-model values/x:20: oracle unavailable since 01234567",
                          "component-model values/x:34: wasmtime restriction (restrictions.wast:1)"])
        self.assertEqual(generated[checker.COMPONENT_DIVERGENCES], ["component-model values/x:30: message unexpected token"])

    def test_aCurrentDocumentPasses(self):
        self.doc.write_text(document(BLOCK), encoding="utf-8")
        self.assertEqual(self.check()[0], 0)

    def test_aDocumentMissingALineFails(self):
        self.doc.write_text(document(BLOCK.splitlines(keepends=True)[0]), encoding="utf-8")
        status, output = self.check()
        self.assertEqual(status, 1)
        self.assertIn("+wasm3 core/gc/array: GC: the GC proposal's own tests", output)

    def test_aDocumentMissingAPendingCountFails(self):
        self.doc.write_text(document(BLOCK, pendingLines=PENDING_BLOCK.splitlines(keepends=True)[0]), encoding="utf-8")
        status, output = self.check()
        self.assertEqual(status, 1)
        self.assertIn("+wasm3 core/zebra: reference 0, interpreter 2", output)

    def test_aDocumentMissingADivergenceFails(self):
        self.doc.write_text(document(BLOCK, DIVERGENCE_BLOCK.splitlines(keepends=True)[0]),
                            encoding="utf-8")
        status, output = self.check()
        self.assertEqual(status, 1)
        self.assertIn("+wasm3 core/native:12: unknown operator nan:1", output)

    def test_aDocumentMissingAParityDivergenceFails(self):
        self.doc.write_text(document(BLOCK, DIVERGENCE_BLOCK, ""), encoding="utf-8")
        status, output = self.check()
        self.assertEqual(status, 1)
        self.assertIn("+wasm3 core/native:3: 0x1b sha256:0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef one type, as the reference", output)

    def test_aDocumentMissingAnUnrunnableCountFails(self):
        self.doc.write_text(document(BLOCK, unrunnableLines=""), encoding="utf-8")
        status, output = self.check()
        self.assertEqual(status, 1)
        self.assertIn("+wasm3 core/native: 2 skipped, 1 loaded only, threads: runs from P21 Task 9", output)

    def test_aDocumentMissingASelectionFails(self):
        self.doc.write_text(document(BLOCK, selectionLines=""), encoding="utf-8")
        status, output = self.check()
        self.assertEqual(status, 1)
        self.assertIn("+wasm3 core/native: lines 3 7 12", output)

    def test_aNativeSkipWithoutItsLineFails(self):
        oracle = self.root / "tests" / "spec" / "wasm3" / "core" / "native" / "native.oracle"
        oracle.write_text(f"commands 1\n0 1 skip {f'{UNRUNNABLE_REASON}'.encode().hex()}\n", encoding="utf-8")
        with self.assertRaises(SystemExit) as failure:
            checker.generated(self.root / "tests" / "spec")
        self.assertIn("a skip without its wast line", str(failure.exception.code))

    def test_aDocumentWithAnExtraLineFails(self):
        self.doc.write_text(document(BLOCK + "wasm3 core/gone: GC\n"), encoding="utf-8")
        status, output = self.check()
        self.assertEqual(status, 1)
        self.assertIn("-wasm3 core/gone: GC", output)

    def test_updateRewritesOnlyTheBlock(self):
        self.doc.write_text(document("", "", "", pendingLines="", unrunnableLines="", selectionLines=""),
                            encoding="utf-8")
        self.assertEqual(self.check("--update")[0], 0)
        self.assertEqual(self.doc.read_text(encoding="utf-8"), document(BLOCK))
        self.assertEqual(self.check()[0], 0)

    def test_aDocumentWithoutTheMarkersFails(self):
        for text in ("# Conformance\n", document(BLOCK).replace(checker.end(checker.DIVERGENCES), "")):
            with self.subTest(text=text):
                self.doc.write_text(text, encoding="utf-8")
                with self.assertRaises(SystemExit):
                    self.check()

    def test_aModuleLoadedOnlyForNoPendingProposalFails(self):
        oracle = self.root / "tests" / "spec" / "wasm3" / "core" / "tag" / "tag.oracle"
        reason = "gc: rec group usage requires `gc` proposal to be enabled (wast line 40)"
        oracle.write_text(f"commands 1\n0 40 unrunnable {reason.encode().hex()}\n", encoding="utf-8")
        with self.assertRaises(SystemExit) as failure:
            checker.generated(self.root / "tests" / "spec")
        self.assertIn("a module loaded only for no pending proposal", str(failure.exception.code))

    def test_aCoreSkipFails(self):
        # The importer writes no skip but an UNRUNNABLE row's, the GC cut's included: one is an .oracle edited by
        # hand, as is one that names a module given as text, as the retired .isotest translation did.
        oracle = self.root / "tests" / "spec" / "wasm3" / "core" / "tag" / "tag.oracle"
        for reason in ("gc: rec group usage requires `gc` proposal to be enabled (wast line 40)",
                       "assert_malformed of a text module (wast line 40)"):
            with self.subTest(reason=reason):
                oracle.write_text("commands 1\n" + skipEntry(0, 40, reason), encoding="utf-8")
                with self.assertRaises(SystemExit) as failure:
                    checker.generated(self.root / "tests" / "spec")
                self.assertIn(f"a skip of wast line 40, which no importer writes: {reason}",
                              str(failure.exception.code))

    def test_pending_refused_at_gate(self):
        # Pending commands pass the everyday check, which lists them, and fail the gate, which names each file.
        self.doc.write_text(document(BLOCK), encoding="utf-8")
        self.assertEqual(self.check()[0], 0)
        status, output = self.check("--gate")
        self.assertEqual(status, 1)
        self.assertIn("pending commands are refused at the gate", output)
        self.assertIn("  wasm3 core/tag: reference 3, interpreter 5\n", output)
        self.assertIn("  wasm3 core/zebra: reference 0, interpreter 2\n", output)
        # Once every engine runs every command, the gate passes.
        files = self.root / "tests" / "spec" / "files.txt"
        files.write_text(FILES.replace(" pending reference:3 interpreter:5", "")
                         .replace(" pending reference:0 interpreter:2", ""), encoding="utf-8")
        self.doc.write_text(document(BLOCK, pendingLines=""), encoding="utf-8")
        self.assertEqual(self.check("--gate")[0], 0)


if __name__ == "__main__":
    unittest.main()
