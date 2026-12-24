#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""The Spectre select check's decisions, on disassembly fixtures: no compiler or object needed."""

import contextlib
import importlib.util
import io
import pathlib
import sys
import types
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
ISOLINE_INTERPRETER_OPERATION(TableGet, "table.get", Special, 2, 1, Variable, Unforwardable)
ISOLINE_INTERPRETER_OPERATION(CallIndirect, "call_indirect", Call, 2, 2, Control, Unforwardable)
"""

SELECTING = "  56:\tcmovns %r10,%r14\n  5a:\tmov    (%rcx,%r14,1),%r10d\n  5e:\tjmp    *%rax\n"
BRANCHING = ("  3b:\tcmp    %r8,%rbx\n  3e:\tja     90 <x>\n  5a:\tmov    (%rcx,%r10,1),%r10d\n  5e:\tjmp    *%rax\n"
             "  90:\tud2\n")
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
        self.assertEqual(check.checkedOperations(OPERATIONS),
                         [(1, "I32Load"), (2, "I32Store"), (4, "MemoryFill"), (5, "TableGet"), (6, "CallIndirect")])

    def test_the_inline_atomic_rows_are_generated_from_their_table(self):
        operations = OPERATIONS + (
            "#define ISOLINE_INTERPRETER_INLINE_ATOMIC_WIDTHS(Sharing, Prefix, Immediates, Stem, Text, Suffix) \\\n"
            "    ISOLINE_INTERPRETER_OPERATION( \\\n"
            "        Sharing##Stem##8, Prefix Text \"8\" Suffix, Special, 1, Immediates, InlineAtomics, Unforwardable) \\\n"
            "    ISOLINE_INTERPRETER_OPERATION( \\\n"
            "        Sharing##Stem##64, Prefix Text \"64\" Suffix, Special, 1, Immediates, InlineAtomics, Unforwardable)\n"
            "#define ISOLINE_INTERPRETER_INLINE_ATOMIC(Operation, Stem, Text, Suffix) \\\n"
            "    ISOLINE_INTERPRETER_INLINE_ATOMIC_WIDTHS(Atomic, \"atomic.\", 1, Stem, Text, Suffix) \\\n"
            "    ISOLINE_INTERPRETER_INLINE_ATOMIC_WIDTHS(Shared, \"shared.\", 2, Stem, Text, Suffix)\n"
            "#include <isoline/interpreter/InlineAtomics.def>\n"
            "ISOLINE_INTERPRETER_OPERATION(MemoryFill2, \"memory.fill2\", Bulk, 3, 1, Variable, Unforwardable)\n")
        inlineAtomics = ('ISOLINE_INTERPRETER_INLINE_ATOMIC(Load, Load, "load", "")\n'
                         'ISOLINE_INTERPRETER_INLINE_ATOMIC(Exchange, Xchg, "rmw", ".xchg")\n')
        self.assertEqual(check.checkedOperations(operations, inlineAtomics)[5:],
                         [(7, "AtomicLoad8"), (8, "AtomicLoad64"), (9, "SharedLoad8"), (10, "SharedLoad64"),
                          (11, "AtomicXchg8"), (12, "AtomicXchg64"), (13, "SharedXchg8"), (14, "SharedXchg64"),
                          (15, "MemoryFill2")])

    def test_every_access_through_a_loaded_base_must_be_masked(self):
        # A shared row's base is loaded through the context (rdx), and the mask (r11) is added to it: one masked
        # access proves nothing of a second, through a copy of that base and the guest's own address (r10).
        masked = ("  10:\tmov    0x8(%rdx),%rax\n  14:\tmov    0x10(%rax),%r9\n  18:\tmov    %r9,%r8\n"
                  "  1b:\tmov    (%rsi),%r10\n  1e:\tmov    %r10,%r11\n  21:\tsar    $0x3f,%r11\n"
                  "  25:\tand    %r10,%r11\n  28:\tadd    %r11,%r9\n  2b:\txchg   %eax,(%r9)\n")
        sections = {check.handlerSection(1): masked + "  2e:\tjmp    *%rax\n"}
        self.assertEqual(check.findings(lambda section: sections.get(section, ""), [(1, "SharedXchg32")]), [])
        sections = {check.handlerSection(1): masked + "  2e:\tmov    (%r8,%r10,1),%ecx\n  32:\tjmp    *%rax\n"}
        self.assertEqual(check.findings(lambda section: sections.get(section, ""), [(1, "SharedXchg32")]),
                         ["SharedXchg32: an access through the memory's base no sign select masks, at "
                          "2e: mov (%r8,%r10,1), %ecx"])
        # A row whose mask offsets no loaded base proves nothing of the accesses through one.
        unbased = masked.replace("  28:\tadd    %r11,%r9\n  2b:\txchg   %eax,(%r9)\n", "  28:\txchg   %eax,(%r11)\n")
        sections = {check.handlerSection(1): unbased + "  2e:\tjmp    *%rax\n"}
        self.assertEqual(check.findings(lambda section: sections.get(section, ""), [(1, "SharedXchg32")]),
                         ["SharedXchg32: no loaded base the mask offsets: its accesses through it are not proven"])

    def test_a_handler_without_a_select_is_refused(self):
        sections = {check.handlerSection(1): SELECTING, check.handlerSection(2): BRANCHING}
        problems = check.findings(lambda section: sections.get(section, ""), [(1, "I32Load"), (2, "I32Store")])
        # Its access through memory 0's base (rcx, the handler's fourth argument) is unmasked too.
        self.assertEqual(problems, ["I32Store: no sign select feeds an access: the Spectre mask was folded or lost",
                                    "I32Store: an access through the memory's base no sign select masks, at "
                                    "5a: mov (%rcx,%r10,1), %r10d"])

    def test_every_access_through_the_base_must_be_masked(self):
        # One masked access proves nothing of a second, through the base and the guest's own offset.
        twice = SELECTING.replace("  5e:\tjmp    *%rax\n", "  5e:\tmov    (%rcx,%rdx,1),%r11d\n  62:\tjmp    *%rax\n")
        sections = {check.handlerSection(1): twice}
        self.assertEqual(check.findings(lambda section: sections.get(section, ""), [(1, "I32Load")]),
                         ["I32Load: an access through the memory's base no sign select masks, at "
                          "5e: mov (%rcx,%rdx,1), %r11d"])
        # On every path: a branch around the masked access to an unmasked one.
        around = ("  50:\tjne    5e <x>\n" + SELECTING.replace("  5e:\tjmp    *%rax\n", "")
                  + "  5e:\tmov    (%rcx,%rdx,1),%r11d\n  62:\tjmp    *%rax\n")
        sections = {check.handlerSection(1): around}
        self.assertEqual(len(check.findings(lambda section: sections.get(section, ""), [(1, "I32Load")])), 1)
        # Without a base, as in the loops, the masked access alone proves the row.
        self.assertTrue(feeds(twice))
        # A trace past its budget proves nothing.
        code = check.parseInstructions(SELECTING)
        self.assertFalse(check.traceAccesses(code, min(code), lambda *arguments: False, base=frozenset({"rcx"}),
                                             budget=1).proves())

    def test_a_trace_cut_by_its_budget_is_a_finding_never_a_proof(self):
        # The masked handler proves its row with the whole budget, and nothing once the budget cuts its trace:
        # an incomplete trace is a finding even where every access it saw was masked.
        code = check.parseInstructions(SELECTING)
        whole = check.traceAccesses(code, min(code), lambda *arguments: False, base=frozenset({"rcx"}))
        self.assertTrue(whole.proves())
        self.assertEqual(check.problemsOf("I32Load", whole), [])
        cut = check.traceAccesses(code, min(code), lambda *arguments: False, base=frozenset({"rcx"}), budget=1)
        self.assertFalse(cut.complete)
        self.assertFalse(cut.proves())
        self.assertEqual(check.problemsOf("I32Load", cut),
                         [f"I32Load: the trace passed its budget of {check.TRACE_BUDGET} states: nothing proven"])
        # The budget is the one the checked rows trace with.
        self.assertEqual(check.TRACE_BUDGET, 24000)

    def test_every_access_function_instantiation_is_checked(self):
        # accessMemory<Id, Bytes>(state, base, size, offset, lane): the base is its second argument, rsi.
        prefix = ".text._ZN7isoline11interpreter12accessMemoryILNS0_11OperationIdE"
        masked = prefix + "5ENS0_10PlainBytesEEENS0_4FlowE"
        unmasked = prefix + "6ENS0_10PlainBytesEEENS0_4FlowE"
        shared = prefix + "5ENS0_11SharedBytesEEENS0_4FlowE"
        maskedCode = "  10:\tcmovns %r10,%r14\n  14:\tmov    (%rsi,%r14,1),%eax\n  18:\tret\n"
        unmaskedCode = "  10:\tcmovns %r10,%r14\n  14:\tmov    (%rsi,%rdx,1),%eax\n  18:\tret\n"
        sections = {masked: maskedCode, unmasked: unmaskedCode, shared: maskedCode}
        problems, checked = check.functionFindings(lambda section: sections.get(section, ""), set(sections))
        self.assertEqual(checked, 3)
        self.assertEqual(len(problems), 2)
        self.assertTrue(all(problem.startswith(unmasked[len(".text."):]) for problem in problems))
        # A shared memory's access unmasked is a finding like an unshared one's.
        sections[shared] = unmaskedCode
        problems, checked = check.functionFindings(lambda section: sections.get(section, ""), set(sections))
        self.assertEqual(len([problem for problem in problems if problem.startswith(shared[len(".text."):])]), 2)
        # A kind with no instantiation is a finding: its table's rows would go unchecked.
        sections = {masked: maskedCode}
        problems, checked = check.functionFindings(lambda section: sections.get(section, ""), set(sections))
        self.assertEqual((problems, checked), (["accessMemory<SharedBytes>: no instantiation in the objects"], 1))
        # So is an instantiation of a kind not listed, and none at all is a finding of every kind.
        other = prefix + "5ENS0_10OtherBytesEEENS0_4FlowE"
        sections = {masked: maskedCode, shared: maskedCode, other: maskedCode}
        problems, checked = check.functionFindings(lambda section: sections.get(section, ""), set(sections))
        self.assertEqual(problems, [f"{other[len('.text.'):]}: an instantiation of no kind CHECKED_FUNCTIONS lists"])
        problems, checked = check.functionFindings(lambda section: "", set())
        self.assertEqual((problems, checked), (["accessMemory<PlainBytes>: no instantiation in the objects",
                                                "accessMemory<SharedBytes>: no instantiation in the objects"], 0))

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

    def test_the_accumulators_sign_spread_into_rdx_counts(self):
        # GCC 16's tail-call dispatch spreads the sign of the items left with cqo (rax into rdx): the
        # SharedCmpxchg handlers' `cqo; not rdx; and rdx,r12; lock cmpxchg [r11+rdx]` (#140).
        self.assertTrue(feeds("  40:\tcqto\n  42:\tnot    %rdx\n  45:\tand    %r12,%rdx\n"
                              "  48:\tlock cmpxchg %rcx,(%r11,%rdx,1)\n"))
        # The 64- and 32-bit spreads, in AT&T's spelling and in Intel's, spread into the d register (writing edx
        # zero-extends rdx, so cltd defines all of it).
        for spread in ("cqto", "cqo", "cltd", "cdq"):
            with self.subTest(spread=spread):
                self.assertTrue(feeds(f"  40:\t{spread}\n  42:\tnot    %rdx\n  45:\tand    %r12,%rdx\n"
                                      "  48:\tmov    (%r11,%rdx,1),%eax\n"))
        # The 16-bit spread writes only dx, leaving rdx's upper bits as they were: no mask.
        self.assertFalse(feeds("  40:\tmov    %r12,%rdx\n  43:\tcwtd\n  45:\tand    %r12,%rdx\n"
                               "  48:\tmov    (%r11,%rdx,1),%eax\n"))
        # cqo is mostly the sign extension before a division: a one-operand divide or multiply writes rdx:rax, and a
        # remainder, a quotient or a product is no mask, whatever it was computed from.
        for widening in ("idivq  %rcx", "divq   %rcx", "mulq   %rcx", "imulq  %rcx", "idivl  %ecx"):
            with self.subTest(widening=widening):
                self.assertFalse(feeds(f"  40:\tcqto\n  42:\t{widening}\n  45:\tmov    (%r11,%rdx,1),%eax\n"))
                self.assertFalse(feeds(f"  40:\tcqto\n  42:\t{widening}\n  45:\tmov    (%r11,%rax,1),%eax\n"))
        # Two- and three-operand imul write only their destination, as before.
        self.assertTrue(feeds("  40:\tcqto\n  42:\timul   %rcx,%rax\n  46:\tmov    (%r11,%rdx,1),%eax\n"))
        # The spread's value overwritten before the access proves nothing.
        self.assertFalse(feeds("  40:\tcqto\n  42:\tmov    %r12,%rdx\n  45:\tlock cmpxchg %rcx,(%r11,%rdx,1)\n"))
        # Nor does a spread whose value no access reads: the access is through rax, which it only read.
        self.assertFalse(feeds("  40:\tcqto\n  42:\tnot    %rdx\n  45:\tlock cmpxchg %rcx,(%r11,%rax,1)\n"))
        # The handler's whole trace finds it too.
        spread = {check.handlerSection(1): "  40:\tcqto\n  42:\tnot    %rdx\n  45:\tand    %r12,%rdx\n"
                                           "  48:\tlock cmpxchg %rcx,(%r11,%rdx,1)\n  4d:\tjmp    *%rbx\n"}
        self.assertEqual(check.findings(lambda section: spread.get(section, ""), [(1, "I32Load")]), [])

    def test_a_spill_keeps_the_taint_and_a_call_clobbers_its_registers(self):
        spilled = ("  10:\tcmovs  %rbx,%rdi\n  14:\tmov    %rdi,0x30(%rsp)\n  19:\tcall   *0x18(%rax)\n"
                   "  1c:\tmov    0x30(%rsp),%rdi\n  21:\tmov    (%rdi),%eax\n")
        self.assertTrue(feeds(spilled))
        clobbered = "  10:\tcmovs  %rbx,%rdi\n  14:\tcall   *0x18(%rax)\n  17:\tmov    (%rdi),%eax\n"
        self.assertFalse(feeds(clobbered))

    def test_a_bulk_call_counts_its_address_arguments_and_its_count(self):
        call = "  1b:\tcall   20 <x>\n\t\t\t1c: R_X86_64_PLT32\t{}-0x4\n"
        destination = "  10:\tcmovs  %r11,%rdi\n  14:\tadd    %rcx,%rdi\n"
        count = "  17:\tand    %rdi,%rdx\n"
        # memset's destination and its count, both masked, prove it.
        self.assertTrue(feeds(destination + count + call.format("memset")))
        # The destination alone does not: an unmasked count writes past it.
        self.assertFalse(feeds(destination + call.format("memset")))
        # Nor the count alone.
        self.assertFalse(feeds("  10:\tcmovs  %r11,%rdx\n" + call.format("memset")))
        # memmove's source is an address too: the destination and the count leave it unmasked.
        self.assertFalse(feeds(destination + count + call.format("memmove")))
        source = "  18:\tlea    (%rdi,%rdx,1),%rsi\n"
        self.assertTrue(feeds(destination + count + source + call.format("memmove")))
        # A masked byte on one path proves nothing of a memmove on another whose count is unmasked (copySegment()
        # with its count's mask dropped: the count == 1 path copies one byte through the masked source).
        paths = ("  10:\tcmovs  %r11,%rdi\n  14:\tlea    (%rdi,%r9,1),%rsi\n  18:\tcmp    $0x1,%rdx\n"
                 "  1a:\tje     30 <x>\n" + call.format("memmove") + "  20:\tret\n"
                 "  30:\tmovzbl (%rsi),%eax\n  33:\tmov    %al,(%rdi)\n  35:\tret\n")
        code = check.parseInstructions(paths)
        verdict = check.traceAccesses(code, min(code), lambda *arguments: False)
        self.assertTrue(verdict.fed)
        self.assertEqual(verdict.unmasked, ["1b: memmove without every address and its count masked"])
        self.assertFalse(verdict.proves())
        # Through memory 0's base, an unmasked destination is an unmasked access.
        sections = {check.handlerSection(4): "  10:\tmov    %rcx,%rdi\n" + count + call.format("memset")
                    + "  20:\tjmp    *%rax\n"}
        problems = check.findings(lambda section: sections.get(section, ""), [(4, "MemoryFill")])
        self.assertIn("MemoryFill: an access through the memory's base no sign select masks, at "
                      "1b: memset without every address and its count masked", problems)

    def test_the_runtimes_bulk_kernel_entries_are_bulk_calls(self):
        # unsharedFill(), sharedFill() and sharedCopy() reach the host tier's assembly kernel through a table of
        # function pointers no trace follows: the call is the access, held to memset's and memmove's rule.
        unsharedFill = "_ZN7isoline7runtime12unsharedFillEPSt4bytehm"
        sharedFill = "_ZN7isoline7runtime10sharedFillEPSt4bytehm"
        sharedCopy = "_ZN7isoline7runtime10sharedCopyEPSt4bytePKS1_m"
        call = "  1b:\tcall   20 <x>\n\t\t\t1c: R_X86_64_PLT32\t{}-0x4\n"
        destination = "  10:\tcmovs  %r11,%rdi\n  14:\tadd    %rcx,%rdi\n"
        count = "  17:\tand    %rdi,%rdx\n"
        source = "  18:\tlea    (%rdi,%rdx,1),%rsi\n"
        for fill in (unsharedFill, sharedFill):
            self.assertTrue(feeds(destination + count + call.format(fill)), fill)
            self.assertFalse(feeds(destination + call.format(fill)), fill)
        self.assertFalse(feeds(destination + count + call.format(sharedCopy)))
        self.assertTrue(feeds(destination + count + source + call.format(sharedCopy)))
        # Through memory 0's base, an unmasked destination is an unmasked access, as memset's is.
        sections = {check.handlerSection(4): "  10:\tmov    %rcx,%rdi\n" + count + call.format(unsharedFill)
                    + "  20:\tjmp    *%rax\n"}
        problems = check.findings(lambda section: sections.get(section, ""), [(4, "MemoryFillMemory0")])
        self.assertIn(f"MemoryFillMemory0: an access through the memory's base no sign select masks, at "
                      f"1b: {unsharedFill} without every address and its count masked", problems)
        # Clang's AArch64 memory.fill.memory0: the sign spread masks the count and the offset added to the base.
        self.assertTrue(feeds("  70:\tasr\tx10, x10, #63\n  78:\tand\tx2, x10, x9\n  7c:\tand\tx24, x10, x8\n"
                              "  c4:\tadd\tx0, x19, x24\n  cc:\tbl\t0xcc <x>\n"
                              f"\t\t00000000000000cc:  R_AARCH64_CALL26\t{unsharedFill}\n", check.AArch64))

    def test_an_access_call_proves_its_row_by_its_address_argument(self):
        call = "  1b:\tcall   20 <x>\n\t\t\t1c: R_X86_64_PLT32\t{}-0x4\n  20:\tjmp    *%rax\n"
        execute = "_ZN7isoline7runtime19executeAtomicAccessERKNS_6binary15AtomicAccessRowERKNS0_12AtomicMemoryEmRKSt5arrayImLm3EE"
        wait = "_ZNK7isoline7runtime5Store10atomicWaitERKNS0_18SharedLinearMemoryEmNS0_13ExpectedValueEl"
        notify = "_ZN7isoline7runtime11WaiterTable6notifyEmj"
        # The access's effective address (the third argument, rdx), masked, proves the row.
        self.assertTrue(feeds("  10:\tcmovs  %r11,%rdx\n" + call.format(execute)))
        # Masked into another argument, it does not: the access reads at the unmasked address.
        unmasked = "  10:\tcmovs  %r11,%rsi\n" + call.format(execute)
        code = check.parseInstructions(unmasked)
        verdict = check.traceAccesses(code, min(code), lambda *arguments: False)
        self.assertEqual(verdict.unmasked, [f"1b: {execute} at an unmasked address"])
        self.assertFalse(verdict.proves())
        # A wait's result is returned in memory: its address is the fourth argument on x86-64 (rcx), past the
        # result's pointer.
        self.assertTrue(feeds("  10:\tcmovs  %r11,%rcx\n" + call.format(wait)))
        self.assertFalse(feeds("  10:\tcmovs  %r11,%rdx\n" + call.format(wait)))
        # A notify's is the second, past the table (rsi).
        self.assertTrue(feeds("  10:\tcmovs  %r11,%rsi\n" + call.format(notify)))
        # On AArch64 the result's pointer is x8: a wait's address is the third argument (x2).
        self.assertEqual(check.accessCall(wait, check.AArch64), "x2")
        self.assertEqual(check.accessCall(wait, check.X86), "rcx")
        self.assertIsNone(check.accessCall("_ZN7isoline7runtime5Store6memoryEm", check.X86))
        # AArch64's outline atomics: a read-modify-write's address is x1, a compare-exchange's x2.
        outline = ("  cc:\tcsel\tx8, xzr, x28, mi\n  d0:\tadd\t{}, x27, x8\n  d4:\tbl\t0xd4 <x>\n"
                   "\t\t00000000000000d4:  R_AARCH64_CALL26\t{}\n")
        for helper in ("__aarch64_ldadd4_acq_rel", "__aarch64_ldclr8_acq_rel", "__aarch64_ldset1_acq_rel",
                       "__aarch64_ldeor2_acq_rel", "__aarch64_swp4_acq_rel"):
            self.assertTrue(feeds(outline.format("x1", helper), check.AArch64), helper)
            self.assertFalse(feeds(outline.format("x2", helper), check.AArch64), helper)
        self.assertTrue(feeds(outline.format("x2", "__aarch64_cas8_acq_rel"), check.AArch64))
        self.assertFalse(feeds(outline.format("x1", "__aarch64_cas8_acq_rel"), check.AArch64))
        # A 16-byte compare-exchange takes its values as register pairs: its address is x4.
        self.assertEqual(check.accessCall("__aarch64_cas16_acq_rel", check.AArch64), "x4")
        self.assertTrue(feeds(outline.format("x4", "__aarch64_cas16_acq_rel"), check.AArch64))
        self.assertFalse(feeds(outline.format("x2", "__aarch64_cas16_acq_rel"), check.AArch64))

    def test_the_select_of_a_callee_counts(self):
        sections = {check.handlerSection(1): CALLING, CALLEE: SELECTING}
        self.assertEqual(check.findings(lambda section: sections.get(section, ""), [(1, "I32Load")]), [])
        sections[CALLEE] = BRANCHING
        problems = check.findings(lambda section: sections.get(section, ""), [(1, "I32Load")])
        self.assertEqual(problems[0], "I32Load: no sign select feeds an access: the Spectre mask was folded or lost")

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
        problems = check.findings(lambda section: sections.get(section, ""), [(1, "I32Load")])
        self.assertEqual(problems[0], "I32Load: no sign select feeds an access: the Spectre mask was folded or lost")
        # The address it hands on is memory 0's base and the guest's offset: the callee's access is unmasked.
        self.assertIn("I32Load: an access through the memory's base no sign select masks, at 0: mov %esi, (%rdi)",
                      problems)

    def test_a_jump_by_relocation_is_a_tail_call(self):
        # GCC 16 ends callFunction() with a jump to the out-of-line callThrough(): in an object, the jump's
        # displacement awaits its relocation and names the next instruction, which is not where it goes.
        through = ".text._ZN7isoline11interpreter11callThroughEv"
        handler = SELECTING.replace("  5e:\tjmp    *%rax\n", "  5e:\tjmp    63 <x>\n\t\t\t5f: R_X86_64_PLT32\t"
                                    "_ZN7isoline11interpreter11callThroughEv-0x4\n"
                                    "  63:\tmov    (%rcx,%rdx,1),%r11d\n  67:\tjmp    *%rax\n")
        sections = {check.handlerSection(1): handler, through: "   0:\tret\n"}
        self.assertEqual(check.findings(lambda section: sections.get(section, ""), [(1, "I32Load")]), [])
        # The callee is traced with the registers the jump hands it: its access through the base is unmasked.
        sections[through] = "   0:\tmov    (%rcx,%rdx,1),%r11d\n   4:\tret\n"
        self.assertEqual(check.findings(lambda section: sections.get(section, ""), [(1, "I32Load")]),
                         ["I32Load: an access through the memory's base no sign select masks, at "
                          "0: mov (%rcx,%rdx,1), %r11d"])

    def test_a_jump_between_the_hot_and_the_cold_part_is_followed(self):
        # GCC's hot/cold split leaves a jump by relocation against a section symbol: into .text.unlikely, and from
        # there back into .text. Both are followed with every register's taint, and the unmasked access the handler
        # reaches only through the two of them is reported.
        handler = ("  50:\tcmp    %r8,%rdx\n  53:\tjb     59 <x>\n\t\t\t55: R_X86_64_PC32\t.text.unlikely+0x10\n"
                   + SELECTING)
        cold = "  14:\tjmp    19 <x.cold+0x5>\n\t\t\t15: R_X86_64_PC32\t.text+0x3b1d\n"
        hot = "3b21:\tmov    (%rcx,%rdx,1),%r11d\n3b25:\tjmp    *%rax\n"
        sections = {check.handlerSection(1): handler, ".text.unlikely": cold, ".text": hot}
        self.assertEqual(check.findings(lambda section: sections.get(section, ""), [(1, "I32Load")]),
                         ["I32Load: an access through the memory's base no sign select masks, at "
                          "3b21: mov (%rcx,%rdx,1), %r11d"])
        # The taint crosses the edges too: a select in the hot part masks the access in the cold one.
        sections[check.handlerSection(1)] = ("  50:\tcmovns %r10,%rdx\n  54:\tjmp    59 <x>\n"
                                              "\t\t\t55: R_X86_64_PC32\t.text.unlikely+0x10\n")
        self.assertEqual(check.findings(lambda section: sections.get(section, ""), [(1, "I32Load")]), [])
        # A conditional branch by relocation goes there and on to the next instruction: neither is skipped.
        sections[check.handlerSection(1)] = ("  50:\tcmovns %r10,%rdx\n  54:\tjb     59 <x>\n"
                                              "\t\t\t56: R_X86_64_PC32\t.text.unlikely+0x10\n"
                                              "  5a:\tmov    (%rcx,%r8,1),%r11d\n  5e:\tjmp    *%rax\n")
        self.assertEqual(check.findings(lambda section: sections.get(section, ""), [(1, "I32Load")]),
                         ["I32Load: an access through the memory's base no sign select masks, at "
                          "5a: mov (%rcx,%r8,1), %r11d"])

    def test_a_branch_whose_code_is_not_found_is_a_finding(self):
        # Into a section the objects do not have, past the instructions of its own, or to a cold part no section
        # names: what it reaches is not proven, so neither is the row.
        for branch in ("  5e:\tjmp    63 <x>\n\t\t\t5f: R_X86_64_PC32\t.text.unlikely+0x10\n",
                       "  5e:\tjmp    80 <x+0x80>\n",
                       "  5e:\tjne    63 <x>\n\t\t\t60: R_X86_64_PC32\t_ZN7isoline1fEv.cold-0x4\n  62:\tret\n"):
            with self.subTest(branch=branch):
                sections = {check.handlerSection(1): SELECTING.replace("  5e:\tjmp    *%rax\n", branch)}
                problems = check.findings(lambda section: sections.get(section, ""), [(1, "I32Load")])
                self.assertEqual(len(problems), 1)
                self.assertRegex(problems[0], r"^I32Load: no code found for the branch or call at 5e: j(mp|ne) to "
                                              r"\S+: nothing past it is proven$")

    def test_a_conditional_jump_to_a_function_is_a_tail_call(self):
        # GCC tail-calls conditionally (jne callThrough): the callee is traced with the registers the jump hands it,
        # and the fall-through goes on with them unclobbered.
        through = ".text._ZN7isoline11interpreter11callThroughEv"
        handler = ("  50:\tcmovns %r10,%rdx\n  54:\tjne    59 <x>\n\t\t\t55: R_X86_64_PLT32\t"
                   "_ZN7isoline11interpreter11callThroughEv-0x4\n  59:\tmov    (%rcx,%rdx,1),%r11d\n  5d:\tret\n")
        sections = {check.handlerSection(1): handler, through: "   0:\tmov    (%rcx,%rdx,1),%r11d\n   4:\tret\n"}
        self.assertEqual(check.findings(lambda section: sections.get(section, ""), [(1, "I32Load")]), [])
        sections[through] = "   0:\tmov    (%rcx,%rsi,1),%r11d\n   4:\tret\n"
        self.assertEqual(check.findings(lambda section: sections.get(section, ""), [(1, "I32Load")]),
                         ["I32Load: an access through the memory's base no sign select masks, at "
                          "0: mov (%rcx,%rsi,1), %r11d"])

    def test_a_call_the_assembler_names_by_its_section_is_traced(self):
        # A call of a local isoline function (a .part clone) is relocated against its section: traced as a callee,
        # where the section's label names an isoline function; another's (the C++ library's) is not.
        caller = ("  50:\tmov    %rcx,%rdi\n  53:\tcall   58 <x>\n\t\t\t54: R_X86_64_PLT32\t.text+0x1c\n"
                  "  58:\tcmovns %r10,%rdx\n  5c:\tmov    (%rcx,%rdx,1),%r11d\n  60:\tret\n")
        local = ("0000000000000020 <_ZN7isoline7runtime5Store6memoryEj.part.0>:\n"
                 "  20:\tmov    (%rdi),%eax\n  22:\tret\n")
        sections = {check.handlerSection(1): caller, ".text": local}
        self.assertEqual(check.findings(lambda section: sections.get(section, ""), [(1, "I32Load")]),
                         ["I32Load: an access through the memory's base no sign select masks, at 20: mov (%rdi), %eax"])
        sections[".text"] = local.replace("_ZN7isoline7runtime5Store6memoryEj.part.0", "_ZNSt6vectorImE9push_backEv")
        self.assertEqual(check.findings(lambda section: sections.get(section, ""), [(1, "I32Load")]), [])

    def test_object_code_follows_a_branch_into_its_own_objects_cold_part(self):
        # Two objects, each with a .text.unlikely: the cold part a jump of callFunction() goes to is its own object's,
        # found by its section symbol or by the *.cold symbol, and the function by its symbol in .text.
        def disassembly(body):
            return f"\nobject:     file format elf64-x86-64\n\nDisassembly of section x:\n\n0000000000000000 <f>:\n{body}"
        outputs = {
            ("-h", "a.o"): "  0 .text  1\n  1 .text.unlikely 1\n",
            ("-h", "b.o"): "  0 .text  1\n  1 .text.unlikely 1\n",
            ("-t", "a.o"): ("0000000000000010 g     F .text\t0000000000000020 _ZN7isoline1fEv\n"
                            "0000000000000004 l     F .text.unlikely\t0000000000000008 _ZN7isoline1fEv.cold\n"),
            ("-t", "b.o"): "",
            ("-dr", "--no-show-raw-insn", "-j", ".text", "a.o"): disassembly(
                "  10:\tcmovns %r10,%rdx\n  14:\tjmp    19 <f+0x9>\n\t\t\t15: R_X86_64_PC32\t.text.unlikely\n"),
            ("-dr", "--no-show-raw-insn", "-j", ".text.unlikely", "a.o"): disassembly(
                "   4:\tmov    (%rcx,%rdx,1),%eax\n   8:\tret\n"),
            ("-dr", "--no-show-raw-insn", "-j", ".text.unlikely", "b.o"): disassembly(
                "   4:\tmov    (%rcx,%rsi,1),%eax\n   8:\tret\n"),
        }
        code = check.ObjectCode(lambda *command: outputs.get(command, ""), ["b.o", "a.o"], "b.o")
        place = code.function(".text._ZN7isoline1fEv")
        self.assertEqual((place.origin, place.address, place.function), (("a.o", ".text"), 0x10, "_ZN7isoline1fEv"))
        cold = code.locate(place.origin, ".text.unlikely", 4)
        self.assertEqual((cold.origin, cold.function), (("a.o", ".text.unlikely"), "_ZN7isoline1fEv.cold"))
        self.assertEqual(code.locate(place.origin, "_ZN7isoline1fEv.cold", 0).address, 4)
        self.assertIsNone(code.locate(place.origin, ".text.unlikely", 6))
        verdict = check.placeVerdict(code, place, base=frozenset({"rcx"}))
        self.assertTrue(verdict.proves())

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


    def test_only_debug_loops_have_the_debug_familys_entries(self):
        rows = check.operationRows(
            'ISOLINE_INTERPRETER_OPERATION(Nop, "nop", Nullary, 0, 0, Control, Unforwardable)\n'
            'ISOLINE_INTERPRETER_DEBUG_OPERATION(DebugStop, "debug.stop", Special, 0, 1, Debug, Unforwardable)\n')
        self.assertEqual(rows, [("Nop", "Nullary", "Control"), ("DebugStop", "Special", "Debug")])
        for dispatch, length in [("switch", 1), ("threaded", 1), ("switch-debug", 2), ("threaded-debug", 2)]:
            with self.subTest(dispatch=dispatch):
                self.assertIn(dispatch, check.DISPATCH_OBJECTS)
                self.assertEqual(check.tableLength(dispatch, rows), length)


class FakeObjdump:
    """Disassemblers by path, each answering objdump -f with its architecture line and every other listing with
    @p listing: what main() runs in place of subprocess.run()."""

    # The file format each architecture's objects print, as GNU's or LLVM's objdump names them; GNU objdump built
    # without the object's target names a generic format and an unknown architecture.
    FORMATS = {"UNKNOWN!": "elf64-little", "aarch64": "elf64-littleaarch64", "i386:x86-64": "elf64-x86-64",
               "s390:64-bit": "elf64-s390", "systemz": "elf64-s390"}

    def __init__(self, architectures, listing=""):
        self.architectures = architectures  # tool -> the architecture objdump -f names; None: not an object it reads
        self.listing = listing
        self.calls = []

    def __call__(self, command, **_):
        tool, *arguments = command
        self.calls.append(command)
        if arguments[0] != "-f":
            return types.SimpleNamespace(stdout=self.listing, stderr="", returncode=0)
        architecture = self.architectures[tool]
        if architecture is None:
            return types.SimpleNamespace(stdout="", stderr=f"{tool}: error: '{arguments[-1]}': The file was not "
                                         "recognized as a valid object file", returncode=1)
        text = (f"{arguments[-1]}:     file format {self.FORMATS[architecture]}\n"
                f"architecture: {architecture}, flags 0x00000011:\n")
        return types.SimpleNamespace(stdout=text, stderr="", returncode=0)


def runMain(objdump, which, dispatches="tailcall", directory="/build"):
    """main() over one object of each dispatch named, in @p directory, with @p objdump and @p which: (status,
    stdout, stderr)."""
    objects = ";".join(f"{directory}/{check.DISPATCH_OBJECTS[name]}.cpp.o" for name in dispatches.split(";"))
    out, err = io.StringIO(), io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
        status = check.main(["--dispatches", dispatches, "--object", objects, "--objdump", "gnu-objdump"],
                            execute=objdump, which=which)
    return status, out.getvalue(), err.getvalue()


LLVM_OBJDUMP = {"llvm-objdump": "/usr/bin/llvm-objdump"}.get


class DisassemblerTest(unittest.TestCase):
    """isoline#125: a disassembler that cannot read the objects must fail the check, never pass it."""

    def test_an_object_no_disassembler_reads_fails(self):
        objdump = FakeObjdump({"gnu-objdump": "UNKNOWN!"})
        status, out, err = runMain(objdump, which=lambda name: None)
        self.assertEqual(status, 1)
        self.assertNotIn("feed their accesses", out)
        self.assertIn("UNKNOWN!", err)
        self.assertIn("tried gnu-objdump (llvm-objdump not on PATH)", err)

    def test_an_object_every_disassembler_on_path_cannot_read_fails_naming_each(self):
        objdump = FakeObjdump({"gnu-objdump": "UNKNOWN!", "/usr/bin/llvm-objdump": None})
        status, out, err = runMain(objdump, which=LLVM_OBJDUMP)
        self.assertEqual(status, 1)
        self.assertNotIn("feed their accesses", out)
        self.assertIn("UNKNOWN!", err)
        self.assertIn("tried gnu-objdump, /usr/bin/llvm-objdump;", err)

    def test_an_object_no_isa_row_covers_is_skipped_with_the_reason(self):
        # s390x: a disassembler reads it, but the check has no Isa to trace it with, so it proves nothing either
        # way. A visible skip (SKIP_RETURN_CODE), where a failure would turn the s390x preset red every night.
        for architectures, which, reader in [({"gnu-objdump": "s390:64-bit"}, lambda name: None, "gnu-objdump"),
                                             ({"gnu-objdump": "UNKNOWN!", "/usr/bin/llvm-objdump": "systemz"},
                                              LLVM_OBJDUMP, "/usr/bin/llvm-objdump")]:
            with self.subTest(reader=reader):
                status, out, err = runMain(FakeObjdump(architectures), which=which)
                self.assertEqual(status, check.SKIP_STATUS)
                self.assertNotIn("feed their accesses", out)
                self.assertIn(architectures[reader], out)
                self.assertIn(reader, out)
                self.assertIn("skipped", out)

    def test_llvm_objdump_reads_what_the_requested_one_cannot(self):
        objdump = FakeObjdump({"gnu-objdump": "UNKNOWN!", "/usr/bin/llvm-objdump": "aarch64"})
        self.assertEqual(check.chooseDisassembler("gnu-objdump", "/build/TailCallMemory.cpp.o", objdump,
                                                  LLVM_OBJDUMP),
                         ("/usr/bin/llvm-objdump", check.AArch64))
        # The requested disassembler keeps its place where it reads the object.
        objdump.architectures["gnu-objdump"] = "aarch64"
        self.assertEqual(check.chooseDisassembler("gnu-objdump", "/build/TailCallMemory.cpp.o", objdump,
                                                  LLVM_OBJDUMP),
                         ("gnu-objdump", check.AArch64))

    def test_an_architecture_the_path_names_is_not_one_the_disassembler_read(self):
        # A cross build's directory names its target; GNU objdump without that target still reads nothing.
        path = "/out/clang-aarch64-cross-release/TailCallMemory.cpp.o"
        objdump = FakeObjdump({"gnu-objdump": "UNKNOWN!", "/usr/bin/llvm-objdump": "aarch64"})
        self.assertEqual(check.chooseDisassembler("gnu-objdump", path, objdump, LLVM_OBJDUMP),
                         ("/usr/bin/llvm-objdump", check.AArch64))
        self.assertIsNone(check.isaOf(f"{path}:     file format elf64-little\narchitecture: UNKNOWN!, flags 0x11:\n"))
        # Both fields name x86-64 differently between GNU's (i386:x86-64) and LLVM's (x86_64) objdump.
        self.assertIs(check.isaOf(f"{path}:     file format elf64-x86-64\narchitecture: i386:x86-64, flags 0x11:\n"),
                      check.X86)
        self.assertIs(check.isaOf(f"{path}:\tfile format elf64-x86-64\narchitecture: x86_64\n"), check.X86)

    def test_the_run_says_which_disassembler_it_used(self):
        objdump = FakeObjdump({"gnu-objdump": "UNKNOWN!", "/usr/bin/llvm-objdump": "aarch64"})
        status, out, err = runMain(objdump, which=LLVM_OBJDUMP)
        self.assertIn("disassembled by /usr/bin/llvm-objdump", out)
        # The fake lists no function, so the run gets as far as the code, by llvm-objdump, and fails there.
        self.assertEqual(status, 1)
        self.assertIn("/usr/bin/llvm-objdump lists no functions", err)
        lastProbe = max(index for index, call in enumerate(objdump.calls) if call[1] == "-f")
        listings = objdump.calls[lastProbe + 1:]
        self.assertTrue(listings)
        self.assertTrue(all(call[0] == "/usr/bin/llvm-objdump" for call in listings))

    def test_an_object_whose_disassembly_has_no_functions_fails(self):
        # Read, but its symbol table lists no function: nothing would be traced, so nothing is proven.
        objdump = FakeObjdump({"gnu-objdump": "aarch64"}, listing="")
        status, out, err = runMain(objdump, which=lambda name: None)
        self.assertEqual(status, 1)
        self.assertNotIn("feed their accesses", out)
        self.assertIn("no functions", err)


if __name__ == "__main__":
    sys.exit(unittest.main())
