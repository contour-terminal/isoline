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
ISOLINE_INTERPRETER_OPERATION(MemoryFill, "memory.fill", Bulk, 3, 1, Variable, Unforwardable)
"""

SELECTING = "  56:\tcmovns %r10,%r14\n  5a:\tmov    (%rcx,%r14,1),%r10d\n  5e:\tjmp    *%rax\n"
BRANCHING = "  3b:\tcmp    %r8,%rbx\n  3e:\tja     90 <x>\n  5a:\tmov    (%rcx,%r10,1),%r10d\n  5e:\tjmp    *%rax\n"
CALLING = ("  3d:\tcall   42 <x>\n\t\t\t3e: R_X86_64_PLT32\t"
           "_ZN7isoline11interpreter15memoryOperationILNS0_11OperationIdE1EEENS0_4FlowERNS0_5StateE-0x4\n"
           "  42:\tjmp    *%rax\n")
CALLEE = ".text._ZN7isoline11interpreter15memoryOperationILNS0_11OperationIdE1EEENS0_4FlowERNS0_5StateE"


def feeds(text, isa=check.X86, callee=lambda symbol, arguments: False):
    """Whether the fixture @p text, from its first instruction, feeds an access from a sign select."""
    code = check.parseInstructions(text, isa)
    return check.traceFeeds(code, min(code), callee, isa)


class SpectreSelectTest(unittest.TestCase):
    def test_checked_rows_are_the_memory_families_loads_and_stores_and_the_bulk_operations(self):
        self.assertEqual(check.checkedOperations(OPERATIONS), [(1, "I32Load"), (2, "I32Store"), (4, "MemoryFill")])

    def test_a_handler_without_a_select_is_refused(self):
        sections = {check.handlerSection(1): SELECTING, check.handlerSection(2): BRANCHING}
        problems = check.findings(lambda section: sections.get(section, ""), [(1, "I32Load"), (2, "I32Store")])
        self.assertEqual(problems, ["I32Store: no sign select feeds an access: the Spectre mask was folded or lost"])

    def test_a_missing_handler_is_refused(self):
        self.assertEqual(check.findings(lambda section: "", [(1, "I32Load")]), ["I32Load: no handler in the object"])

    def test_the_select_must_feed_the_access_address(self):
        # The select's value is the access's index: the mask guards the access.
        self.assertTrue(feeds(SELECTING))
        # A select whose value no access reads proves nothing: the access is through the unmasked offset.
        self.assertFalse(feeds("  56:\tcmovns %r10,%r14\n  5a:\tmov    (%rcx,%r10,1),%r10d\n  5e:\tjmp    *%rax\n"))
        # Overwritten before the access, the select's value is lost.
        self.assertFalse(feeds("  56:\tcmovns %r10,%r14\n  5a:\tmov    %rdx,%r14\n  5d:\tmov    (%rcx,%r14,1),%eax\n"))
        # Zeroed by the idiom, too.
        self.assertFalse(feeds("  56:\tcmovs  %r10,%r14\n  5a:\txor    %r14d,%r14d\n  5d:\tmov    (%rcx,%r14,1),%eax\n"))
        # Carried through arithmetic and a 32-bit move, it still is the address; a store's address counts too.
        self.assertTrue(feeds("  56:\tcmovs  %rbx,%r10\n  5a:\tadd    %rcx,%r10\n  5d:\tmov    %r10d,%r11d\n"
                              "  60:\tmov    %eax,(%r11)\n"))
        # A lea of it, as a memset's destination is formed.
        self.assertTrue(feeds("  56:\tcmovs  %rbx,%r10\n  5a:\tlea    (%rcx,%r10,1),%rdi\n  5e:\tmov    %al,(%rdi)\n"))
        # The value a store writes is no address.
        self.assertFalse(feeds("  56:\tcmovs  %rbx,%r10\n  5a:\tmov    %r10,(%rsi,%rax,8)\n  5e:\tjmp    *%rax\n"))

    def test_only_a_select_on_the_sign_is_a_mask(self):
        # A choice of memory (cmove) or std::min() (cmovb) is no mask, whatever address it feeds.
        self.assertFalse(feeds("  56:\tcmove  %r10,%r14\n  5a:\tmov    (%rcx,%r14,1),%r10d\n"))
        self.assertFalse(feeds("  56:\tcmovb  %r10,%r14\n  5a:\tmov    (%rcx,%r14,1),%r10d\n"))
        self.assertTrue(feeds("  56:\tcmovge %r10,%r14\n  5a:\tmov    (%rcx,%r14,1),%r10d\n"))

    def test_a_select_on_the_trap_path_proves_nothing(self):
        # The check branches to the trap, which selects; the access on the fall-through path is unmasked.
        self.assertFalse(feeds("  10:\tsub    %r10,%r11\n  13:\tjs     30 <x+0x30>\n  15:\tmov    (%rcx,%r10,1),%eax\n"
                               "  19:\tjmp    *%rax\n  30:\tcmovs  %rbx,%r10\n  34:\tjmp    40 <trap>\n"))

    def test_the_masks_sign_spread_counts(self):
        # GCC keeps runtime::rangeMask()'s arithmetic as written: the sign spread, not a cmov.
        self.assertTrue(feeds("  48:\tsar    $0x3f,%rax\n  4c:\tnot    %rax\n  4f:\tand    %rdx,%rax\n"
                              "  52:\tmov    (%r11,%rax,1),%eax\n"))
        self.assertFalse(feeds("  48:\tsar    $0x3e,%rax\n  4c:\tnot    %rax\n  4f:\tand    %rdx,%rax\n"
                               "  52:\tmov    (%r11,%rax,1),%eax\n"))
        # The handler's whole trace finds it too.
        spread = {check.handlerSection(1): "  48:\tsar    $0x3f,%rax\n  4c:\tnot    %rax\n  4f:\tand    %rdx,%rax\n"
                                           "  52:\tmov    (%r11,%rax,1),%eax\n  55:\tjmp    *%rcx\n"}
        self.assertEqual(check.findings(lambda section: spread.get(section, ""), [(1, "I32Load")]), [])

    def test_a_spill_keeps_the_taint_and_a_call_clobbers_its_registers(self):
        spilled = ("  10:\tcmovs  %rbx,%rdi\n  14:\tmov    %rdi,0x30(%rsp)\n  19:\tcall   *0x18(%rax)\n"
                   "  1c:\tmov    0x30(%rsp),%rdi\n  21:\tmov    (%rdi),%eax\n")
        self.assertTrue(feeds(spilled))
        clobbered = "  10:\tcmovs  %rbx,%rdi\n  14:\tcall   *0x18(%rax)\n  17:\tmov    (%rdi),%eax\n"
        self.assertFalse(feeds(clobbered))

    def test_a_bulk_call_counts_its_address_arguments(self):
        memset = "  10:\tcmovs  %r11,%rdi\n  14:\tadd    %rcx,%rdi\n  17:\tcall   1c <x>\n\t\t\t18: R_X86_64_PLT32\tmemset-0x4\n"
        self.assertTrue(feeds(memset))
        # memset's count is no address: masked alone, it proves nothing.
        count = "  10:\tcmovs  %r11,%rdx\n  14:\tcall   19 <x>\n\t\t\t15: R_X86_64_PLT32\tmemset-0x4\n"
        self.assertFalse(feeds(count))
        # memmove's source is.
        source = "  10:\tcmovs  %r11,%rsi\n  14:\tcall   19 <x>\n\t\t\t15: R_X86_64_PLT32\tmemmove-0x4\n"
        self.assertTrue(feeds(source))

    def test_the_select_of_a_callee_counts(self):
        sections = {check.handlerSection(1): CALLING, CALLEE: SELECTING}
        self.assertEqual(check.findings(lambda section: sections.get(section, ""), [(1, "I32Load")]), [])
        sections[CALLEE] = BRANCHING
        self.assertEqual(len(check.findings(lambda section: sections.get(section, ""), [(1, "I32Load")])), 1)

    def test_a_callee_accesses_through_its_tainted_arguments(self):
        # GCC 14 leaves storeLittleEndian() out of line: the masked address is its first argument.
        store = (".text._ZN7isoline11interpreter17storeLittleEndianIjEEvPSt4bytej")
        caller = ("  10:\tsar    $0x3f,%rdi\n  14:\tnot    %rdi\n  17:\tand    %rcx,%rdi\n  1a:\tadd    %r8,%rdi\n"
                  "  1d:\tcall   22 <x>\n\t\t\t1e: R_X86_64_PLT32\t_ZN7isoline11interpreter17storeLittleEndianIjEEvPSt4bytej-0x4\n"
                  "  22:\tjmp    *%rax\n")
        sections = {check.handlerSection(1): caller, store: "   0:\tmov    %esi,(%rdi)\n   2:\tret\n"}
        self.assertEqual(check.findings(lambda section: sections.get(section, ""), [(1, "I32Load")]), [])
        # The same callee, handed an unmasked address, proves nothing.
        sections[check.handlerSection(1)] = caller.replace("sar    $0x3f,%rdi", "shr    $0x3f,%rdi")
        self.assertEqual(len(check.findings(lambda section: sections.get(section, ""), [(1, "I32Load")])), 1)

    def test_a_function_whose_address_the_trace_takes_counts(self):
        # GCC's switch hands runOutOfLine<Id>() to the runStep() it jumps to.
        code = ("  10:\tmov    $0x0,%esi\n\t\t\t11: R_X86_64_32\t_ZN7isoline11interpreter12runOutOfLineIEEv\n"
                "  15:\tjmp    *%rax\n")
        self.assertTrue(feeds(code, callee=lambda symbol, arguments: symbol == "_ZN7isoline11interpreter12runOutOfLineIEEv"))
        self.assertFalse(feeds(code))

    def test_aarch64_selects_and_sign_spreads_count(self):
        isa = check.AArch64
        self.assertTrue(feeds("  40:\tcsel\tx10, x9, xzr, ge\n  44:\tldr\tw11, [x3, x10]\n  48:\tbr\tx6\n", isa))
        self.assertFalse(feeds("  40:\tcsel\tx10, x9, xzr, eq\n  44:\tldr\tw11, [x3, x10]\n  48:\tbr\tx6\n", isa))
        self.assertFalse(feeds("  40:\tcsel\tx10, x9, xzr, ge\n  44:\tldr\tw11, [x3, x9]\n  48:\tbr\tx6\n", isa))
        # Clang folds the spread into its use as a shifted operand; a store's data register is no address.
        self.assertTrue(feeds("  80:\tbic\tx2, x9, x10, asr #63\n  84:\tadd\tx0, x19, x2\n  88:\tbl\t0x88 <x>\n"
                              "\t\t0000000000000088:  R_AARCH64_CALL26\tmemset\n", isa))
        self.assertTrue(feeds("  6c:\tasr\tx10, x10, #63\n  70:\tmvn\tw10, w10\n  74:\tand\tx2, x10, x9\n"
                              "  78:\tstr\tw8, [x3, x2]\n", isa))
        self.assertFalse(feeds("  6c:\tasr\tx10, x10, #63\n  70:\tmvn\tw10, w10\n  74:\tand\tx2, x10, x9\n"
                               "  78:\tstr\tx2, [x3, x9]\n", isa))

    def test_llvm_objdumps_format_is_read(self):
        # llvm-objdump pads the address with spaces before the tab, prefixes targets with 0x and spaces operands.
        code = check.parseInstructions(
            "      10:      \tjs\t0x30 <x+0x30>\n      12:      \tjmp\t*%rax\n"
            "      30:      \tcmovsq\t%rbx, %r10\n      34:      \tmovl\t(%rcx,%r10), %eax\n"
            "      37:      \tcallq\t0x3c <x>\n\t\t0000000000000038:  R_X86_64_PLT32\tmemset-0x4\n")
        self.assertEqual(code[0x37].relocations, ["memset-0x4"])
        self.assertTrue(check.traceFeeds(code, 0x10, lambda symbol, arguments: False))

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
            "  30:\tcmovns %r10,%r14\n  34:\tmov    (%rcx,%r14,1),%eax\n  38:\tjmp    *%rcx\n"
            "  40:\tmov    (%rcx,%r14,1),%eax\n  44:\tjmp    *%rax\n")
        never = lambda symbol, arguments: False
        self.assertTrue(check.traceFeeds(code, 0x10, never))
        # The code past an indirect jump is the next operation's: a trace stops there.
        self.assertFalse(check.traceFeeds(code, 0x40, never))
        self.assertFalse(check.traceFeeds(code, 0x15, never))

    def test_a_loop_trace_counts_a_callees_proof(self):
        code = check.parseInstructions(
            "  10:\tcall   15 <x>\n\t\t\t11: R_X86_64_PLT32\t_ZN7isoline11interpreter3fooEv-0x4\n"
            "  15:\tjmp    *%rax\n")
        self.assertTrue(check.traceFeeds(code, 0x10, lambda symbol, arguments: symbol == "_ZN7isoline11interpreter3fooEv"))
        self.assertFalse(check.traceFeeds(code, 0x10, lambda symbol, arguments: False))

    def test_a_loop_row_without_a_select_is_refused(self):
        table = "".join(f"{offset * 8:016x} R_X86_64_64       .text+0x{entry:x}\n" for offset, entry in enumerate((0x40, 0x10, 0x40)))
        text = ("  10:\tcmovns %r10,%r14\n  14:\tmov    (%rcx,%r14,1),%eax\n  18:\tjmp    *%rcx\n"
                "  40:\tmov    (%rcx),%eax\n  44:\tjmp    *%rax\n")
        problems = check.loopFindings("switch", lambda section: text if section == ".text" else "", lambda: [table],
                                      [(1, "I32Load"), (2, "I32Store")], 3)
        self.assertEqual(problems,
                         ["switch I32Store: no sign select feeds an access: the Spectre mask was folded or lost"])
        self.assertEqual(check.loopFindings("switch", lambda section: "", lambda: [""], [(1, "I32Load")], 3),
                         ["switch: no table of 3 operation entries in the object"])


if __name__ == "__main__":
    sys.exit(unittest.main())
