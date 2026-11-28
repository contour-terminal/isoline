#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""The Spectre select check's decisions, on disassembly fixtures: no compiler or object needed."""

import importlib.util
import pathlib
import sys
import unittest

_spec = importlib.util.spec_from_file_location(
    "check_spectre_select", pathlib.Path(__file__).resolve().parent / "check-spectre-select.py")
check = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(check)

OPERATIONS = """\
ISOLINE_INTERPRETER_OPERATION(Nop, "nop", Nullary, 0, 0, Control, Unforwardable)
ISOLINE_INTERPRETER_OPERATION(I32Load, "i32.load", Load, 2, 1, Memory, AfterOperands)
ISOLINE_INTERPRETER_OPERATION(I32Store, "i32.store", Store, 2, 1, Memory, Unforwardable)
ISOLINE_INTERPRETER_OPERATION(LoadIndexed, "load.indexed", Load, 2, 2, Variable, Unforwardable)
"""

SELECTING = "  56:\tcmovns %r10,%r14\n  5a:\tmov    (%rcx,%r14,1),%r10d\n"
BRANCHING = "  3b:\tcmp    %r8,%rbx\n  3e:\tja     90 <x>\n  5a:\tmov    (%rcx,%r10,1),%r10d\n"
CALLING = ("  3d:\tcall   42 <x>\n\t\t\t3e: R_X86_64_PLT32\t"
           "_ZN7isoline11interpreter15memoryOperationILNS0_11OperationIdE1EEENS0_4FlowERNS0_5StateE-0x4\n")
CALLEE = ".text._ZN7isoline11interpreter15memoryOperationILNS0_11OperationIdE1EEENS0_4FlowERNS0_5StateE"


class SpectreSelectTest(unittest.TestCase):
    def test_checked_rows_are_the_memory_families_loads_and_stores(self):
        self.assertEqual(check.checkedOperations(OPERATIONS), [(1, "I32Load"), (2, "I32Store")])

    def test_a_handler_without_a_select_is_refused(self):
        sections = {check.handlerSection(1): SELECTING, check.handlerSection(2): BRANCHING}
        problems = check.findings(lambda section: sections.get(section, ""), [(1, "I32Load"), (2, "I32Store")])
        self.assertEqual(problems, ["I32Store: no conditional select: the Spectre mask was folded into a branch"])

    def test_a_missing_handler_is_refused(self):
        self.assertEqual(check.findings(lambda section: "", [(1, "I32Load")]), ["I32Load: no handler in the object"])

    def test_the_select_of_a_callee_counts(self):
        sections = {check.handlerSection(1): CALLING, CALLEE: SELECTING}
        self.assertEqual(check.findings(lambda section: sections.get(section, ""), [(1, "I32Load")]), [])
        sections[CALLEE] = BRANCHING
        self.assertEqual(len(check.findings(lambda section: sections.get(section, ""), [(1, "I32Load")])), 1)

    def test_the_masks_sign_spread_counts(self):
        # GCC keeps runtime::rangeMask()'s arithmetic as written: the sign spread, not a cmov.
        spread = {check.handlerSection(1): "  48:\tsar    $0x3f,%rax\n  4c:\tnot    %rax\n  4f:\tand    %rdx,%rax\n"}
        self.assertEqual(check.findings(lambda section: spread.get(section, ""), [(1, "I32Load")]), [])
        shift = {check.handlerSection(1): "  48:\tsar    $0x3e,%rax\n"}
        self.assertEqual(len(check.findings(lambda section: shift.get(section, ""), [(1, "I32Load")])), 1)
        aarch64 = {check.handlerSection(1): "  40:\tasr\tx9, x9, #63\n"}
        self.assertEqual(check.findings(lambda section: aarch64.get(section, ""), [(1, "I32Load")]), [])
        code = check.parseInstructions("  10:\tsar    $0x3f,%rax\n  14:\tjmp    *%rcx\n")
        self.assertTrue(check.traceSelects(code, 0x10, lambda symbol: False))

    def test_an_aarch64_select_counts(self):
        sections = {check.handlerSection(1): "  40:\tcsel\tx10, x9, xzr, ge\n"}
        self.assertEqual(check.findings(lambda section: sections.get(section, ""), [(1, "I32Load")]), [])

    def test_a_loop_table_locates_each_operations_entry(self):
        absolute = "".join(f"{offset * 8:016x} R_X86_64_64       .text+0x{0x100 + offset * 0x10:x}\n" for offset in range(3))
        self.assertEqual(check.operationEntries(absolute, 3), (".text", [0x100, 0x110, 0x120]))
        # A relative entry (target - table) has its target plus its distance from the table as addend.
        relative = "".join(f"{offset * 4:016x} R_X86_64_PC32     .text+0x{0x100 + offset * 0x10 + offset * 4:x}\n"
                           for offset in range(3))
        self.assertEqual(check.operationEntries(relative, 3), (".text", [0x100, 0x110, 0x120]))
        # A table of another length is not the operations'.
        self.assertIsNone(check.operationEntries(absolute, 4))
        self.assertIsNone(check.operationEntries(absolute, 2))

    def test_a_loop_trace_follows_branches_up_to_the_next_dispatch(self):
        code = check.parseInstructions(
            "  10:\tcmp    %r8,%rbx\n  13:\tja     30 <x+0x30>\n  15:\tjmp    *%rax\n"
            "  30:\tcmovns %r10,%r14\n  34:\tjmp    *%rcx\n  40:\tmov    (%rcx),%eax\n  44:\tjmp    *%rax\n")
        never = lambda symbol: False
        self.assertTrue(check.traceSelects(code, 0x10, never))
        # The code past an indirect jump is the next operation's: a trace stops there.
        self.assertFalse(check.traceSelects(code, 0x40, never))
        self.assertFalse(check.traceSelects(code, 0x15, never))

    def test_a_loop_trace_counts_a_callees_select(self):
        code = check.parseInstructions(
            "  10:\tcall   15 <x>\n\t\t\t11: R_X86_64_PLT32\t_ZN7isoline11interpreter3fooEv-0x4\n"
            "  15:\tjmp    *%rax\n")
        self.assertTrue(check.traceSelects(code, 0x10, lambda symbol: symbol == "_ZN7isoline11interpreter3fooEv"))
        self.assertFalse(check.traceSelects(code, 0x10, lambda symbol: False))

    def test_a_loop_row_without_a_select_is_refused(self):
        table = "".join(f"{offset * 8:016x} R_X86_64_64       .text+0x{entry:x}\n" for offset, entry in enumerate((0x40, 0x10, 0x40)))
        text = ("  10:\tcmovns %r10,%r14\n  14:\tjmp    *%rcx\n  40:\tmov    (%rcx),%eax\n  44:\tjmp    *%rax\n")
        problems = check.loopFindings("switch", lambda section: text if section == ".text" else "", lambda: [table],
                                      [(1, "I32Load"), (2, "I32Store")], 3)
        self.assertEqual(problems, ["switch I32Store: no conditional select: the Spectre mask was folded into a branch"])
        self.assertEqual(check.loopFindings("switch", lambda section: "", lambda: [""], [(1, "I32Load")], 3),
                         ["switch: no table of 3 operation entries in the object"])


if __name__ == "__main__":
    sys.exit(unittest.main())
