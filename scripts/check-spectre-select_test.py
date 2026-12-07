#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""The Spectre select check's decisions, on disassembly fixtures: no compiler or object needed."""

import importlib.util
import pathlib
import sys
import unittest
import unittest.mock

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

SELECTING = "  54:\txor    %r14,%r14\n  55:\ttest   %r10,%r10\n  56:\tcmovns %r10,%r14\n  5a:\tmov    (%rcx,%r14,1),%r10d\n  5e:\tjmp    *%rax\n"
BRANCHING = ("  3b:\tcmp    %r8,%rbx\n  3e:\tja     90 <x>\n  5a:\tmov    (%rcx,%r10,1),%r10d\n  5e:\tjmp    *%rax\n"
             "  90:\tud2\n")
CALLING = ("  3d:\tcall   42 <x>\n\t\t\t3e: R_X86_64_PLT32\t"
           "_ZN7isoline11interpreter15memoryOperationILNS0_11OperationIdE1EEENS0_4FlowERNS0_5StateE-0x4\n"
           "  42:\tjmp    *%rax\n")
# A shared row's handler: its base is loaded through the context (rdx), and the mask (r11) is added to it before the
# access; the guest's own address (r10) is loaded from the frame (rsi).
LOADED_MASKED = ("  10:\tmov    0x8(%rdx),%rax\n  14:\tmov    0x10(%rax),%r9\n  18:\tmov    %r9,%r8\n"
                 "  1b:\tmov    (%rsi),%r10\n  1e:\tmov    %r10,%r11\n  21:\tsar    $0x3f,%r11\n"
                 "  23:\tnot    %r11\n  25:\tand    %r10,%r11\n  28:\tadd    %r11,%r9\n  2b:\tmov    (%r9),%ecx\n")
# Its AArch64 twin: the base (x9) through the context (x2), the guest's address (x10) from the frame (x1).
AARCH64_LOADED = ("  10:\tldr\tx8, [x2, #8]\n  14:\tldr\tx9, [x8, #16]\n  16:\tstr\tx0, [sp, #24]\n"
                  "  18:\tldr\tx10, [x1]\n  1c:\tasr\tx11, x10, #63\n  20:\tbic\tx11, x10, x11\n"
                  "  24:\tadd\tx9, x9, x11\n  28:\tldr\tw12, [x9]\n")
CALLEE = ".text._ZN7isoline11interpreter15memoryOperationILNS0_11OperationIdE1EEENS0_4FlowERNS0_5StateE"


def findings(tail, isa=check.X86, handler=LOADED_MASKED):
    """The findings of a shared row whose handler is @p handler followed by @p tail."""
    sections = {check.handlerSection(1): handler + tail}
    return check.findings(lambda section: sections.get(section, ""), [(1, "SharedXchg32", True)], isa)


def unmasked(access):
    """A shared row's finding of an unmasked @p access."""
    return [f"SharedXchg32: an access through the memory's base no sign select masks, at {access}"]


def feeds(text, isa=check.X86, callee=lambda symbol, arguments: False):
    """Whether the fixture @p text, from its first instruction, feeds an access from a sign select."""
    code = check.parseInstructions(text, isa)
    return check.traceFeeds(code, min(code), callee, isa)


class SpectreSelectTest(unittest.TestCase):
    def test_checked_rows_are_the_memory_families_loads_and_stores_and_the_bulk_operations(self):
        self.assertEqual(check.checkedOperations(OPERATIONS),
                         [(1, "I32Load", False), (2, "I32Store", False), (4, "MemoryFill", False),
                          (5, "TableGet", False), (6, "CallIndirect", False)])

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
                         [(7, "AtomicLoad8", False), (8, "AtomicLoad64", False), (9, "SharedLoad8", True),
                          (10, "SharedLoad64", True), (11, "AtomicXchg8", False), (12, "AtomicXchg64", False),
                          (13, "SharedXchg8", True), (14, "SharedXchg64", True), (15, "MemoryFill2", False)])

    def test_a_row_loads_its_base_by_its_sharing_not_by_its_name(self):
        # A stem of two capitalised words names a shared row no name pattern of one word matches: the row's sharing,
        # from Operations.def, holds it to a loaded base, and an unshared row of the same stem to its argument.
        operations = OPERATIONS + (
            "#define ISOLINE_INTERPRETER_INLINE_ATOMIC_WIDTHS(Sharing, Prefix, Immediates, Stem, Text, Suffix) \\\n"
            "    ISOLINE_INTERPRETER_OPERATION( \\\n"
            "        Sharing##Stem##32, Prefix Text \"32\" Suffix, Special, 1, Immediates, InlineAtomics, \\\n"
            "        Unforwardable)\n"
            "#define ISOLINE_INTERPRETER_INLINE_ATOMIC(Operation, Stem, Text, Suffix) \\\n"
            "    ISOLINE_INTERPRETER_INLINE_ATOMIC_WIDTHS(Atomic, \"atomic.\", 1, Stem, Text, Suffix) \\\n"
            "    ISOLINE_INTERPRETER_INLINE_ATOMIC_WIDTHS(Shared, \"shared.\", 2, Stem, Text, Suffix)\n"
            "#include <isoline/interpreter/InlineAtomics.def>\n")
        inlineAtomics = 'ISOLINE_INTERPRETER_INLINE_ATOMIC(CompareExchange, CmpXchg, "rmw", ".cmpxchg")\n'
        rows = check.checkedOperations(operations, inlineAtomics)[5:]
        self.assertEqual(rows, [(7, "AtomicCmpXchg32", False), (8, "SharedCmpXchg32", True)])
        # An unmasked access through a loaded pointer: the shared row is refused, the unshared one, whose base is
        # its argument, is not.
        unmasked = LOADED_MASKED + "  2e:\tmov    (%r8,%r10,1),%ecx\n  32:\tjmp    *%rax\n"
        sections = {check.handlerSection(value): unmasked for value, _, _ in rows}
        self.assertEqual(check.findings(lambda section: sections.get(section, ""), rows),
                         ["SharedCmpXchg32: an access through the memory's base no sign select masks, at "
                          "2e: mov (%r8,%r10,1), %ecx"])

    def test_every_access_through_a_loaded_base_must_be_masked(self):
        # One masked access proves nothing of a second, through a copy of that base and the guest's own address
        # (r10).
        masked = LOADED_MASKED
        sections = {check.handlerSection(1): masked + "  2e:\tjmp    *%rax\n"}
        self.assertEqual(check.findings(lambda section: sections.get(section, ""), [(1, "SharedXchg32", True)]), [])
        sections = {check.handlerSection(1): masked + "  2e:\tmov    (%r8,%r10,1),%ecx\n  32:\tjmp    *%rax\n"}
        self.assertEqual(check.findings(lambda section: sections.get(section, ""), [(1, "SharedXchg32", True)]),
                         ["SharedXchg32: an access through the memory's base no sign select masks, at "
                          "2e: mov (%r8,%r10,1), %ecx"])

    def test_a_base_reloaded_past_the_access_is_unmasked(self):
        # The base is read again from its field (0x10(%rax)) after the atomic access, as LLVM reloads a plain load
        # past a seq_cst operation: an access through that second load, unmasked, is as much the base's.
        reloaded = LOADED_MASKED + ("  2e:\tmov    0x10(%rax),%rdi\n  32:\tmov    (%rdi,%r10,1),%ecx\n"
                                    "  36:\tjmp    *%rax\n")
        sections = {check.handlerSection(1): reloaded}
        self.assertEqual(check.findings(lambda section: sections.get(section, ""), [(1, "SharedXchg32", True)]),
                         ["SharedXchg32: an access through the memory's base no sign select masks, at "
                          "32: mov (%rdi,%r10,1), %ecx"])

    def test_a_base_reloaded_through_another_register_is_unmasked(self):
        def findings(tail):
            sections = {check.handlerSection(1): LOADED_MASKED + tail + "  3e:\tjmp    *%rax\n"}
            return check.findings(lambda section: sections.get(section, ""), [(1, "SharedXchg32", True)])
        # The context's field is reloaded too, into another register: the base's field through it is the base's.
        self.assertEqual(findings("  2e:\tmov    0x8(%rdx),%rcx\n  32:\tmov    0x10(%rcx),%rdi\n"
                                  "  36:\tmov    (%rdi,%r10,1),%ecx\n"),
                         ["SharedXchg32: an access through the memory's base no sign select masks, at "
                          "36: mov (%rdi,%r10,1), %ecx"])

    def test_a_base_reloaded_from_the_stack_is_unknown(self):
        # The base is spilled and reloaded before the mask offsets it: what the stack holds is not known, so the
        # mask's value offset by it is no longer the mask's, and nothing after the atomic store is known either.
        spilled = ("  10:\tmov    0x8(%rdx),%rax\n  14:\tmov    0x10(%rax),%r9\n  18:\tmov    %r9,0x30(%rsp)\n"
                   "  1d:\tmov    (%rsi),%r10\n  20:\tmov    %r10,%r11\n  23:\tsar    $0x3f,%r11\n"
                   "  25:\tnot    %r11\n  27:\tand    %r10,%r11\n  2a:\tmov    0x30(%rsp),%r9\n  2f:\tadd    %r11,%r9\n"
                   "  32:\txchg   %ecx,(%r9)\n  34:\tmov    0x10(%rax),%rdi\n  38:\tmov    (%rdi,%r10,1),%ecx\n"
                   "  3c:\tjmp    *%rax\n")
        sections = {check.handlerSection(1): spilled}
        self.assertEqual(check.findings(lambda section: sections.get(section, ""), [(1, "SharedXchg32", True)]),
                         ["SharedXchg32: no sign select feeds an access: the Spectre mask was folded or lost",
                          *unmasked("32: xchg %ecx, (%r9)"), *unmasked("38: mov (%rdi,%r10,1), %ecx")])

    def test_an_aarch64_pre_indexed_load_keeps_its_base_a_pointer(self):
        # [x8, #16]! reads the field [x8, #16] does: the base, reloaded so, is the base.
        handler = ("  10:\tldr\tx8, [x2, #8]\n  14:\tldr\tx9, [x8, #16]\n  18:\tldr\tx10, [x1]\n"
                   "  1c:\tasr\tx11, x10, #63\n  20:\tbic\tx11, x10, x11\n  24:\tadd\tx9, x9, x11\n"
                   "  28:\tldr\tw12, [x9]\n  2c:\tldr\tx13, [x8, #16]!\n  30:\tldr\tw14, [x13, x10]\n"
                   "  34:\tret\n")
        sections = {check.handlerSection(1): handler}
        self.assertEqual(check.findings(lambda section: sections.get(section, ""), [(1, "SharedXchg32", True)],
                                        check.AArch64),
                         ["SharedXchg32: an access through the memory's base no sign select masks, at "
                          "30: ldr w14, [x13, x10]"])

    def test_a_select_of_the_guests_address_is_unmasked(self):
        # cmovne may choose the guest's raw address (r10) over the mask's value (r11): the choice is not the mask's.
        self.assertEqual(findings("  2e:\tmov    %r11,%rbx\n  31:\ttest   %ecx,%ecx\n  33:\tcmovne %r10,%rbx\n"
                                  "  37:\tmov    (%r8,%rbx,1),%ecx\n  3b:\tjmp    *%rax\n"),
                         unmasked("37: mov (%r8,%rbx,1), %ecx"))
        # csel, its AArch64 twin, likewise: x10 is the guest's address, x11 the mask's value, x15 the base.
        self.assertEqual(findings("  2c:\tldr\tx15, [x8, #16]\n  30:\tcmp\tw3, #0\n  34:\tcsel\tx13, x10, x11, ne\n"
                                  "  38:\tldr\tw14, [x15, x13]\n  3c:\tret\n", check.AArch64, AARCH64_LOADED),
                         unmasked("38: ldr w14, [x15, x13]"))

    def test_a_bic_of_the_guests_address_is_unmasked(self):
        # x10 & ~x11 clears the mask's bits from the guest's address: what is left is the guest's.
        self.assertEqual(findings("  2c:\tldr\tx15, [x8, #16]\n  30:\tbic\tx13, x10, x11\n"
                                  "  34:\tldr\tw14, [x15, x13]\n  38:\tret\n", check.AArch64, AARCH64_LOADED),
                         unmasked("34: ldr w14, [x15, x13]"))

    def test_an_unfolded_aarch64_mask_is_a_sign_select(self):
        # asr x11, x10, #63; bic x11, x10, x11 is rangeMask() unfolded: x10 with its own sign spread cleared.
        self.assertEqual(findings("  2c:\tret\n", check.AArch64, AARCH64_LOADED), [])

    def test_a_bic_of_another_registers_sign_spread_is_no_mask(self):
        # The sign spread is x12's, not the guest's address's (x10): clearing it from x10 masks nothing.
        handler = ("  10:\tldr\tx8, [x2, #8]\n  14:\tldr\tx9, [x8, #16]\n  18:\tldr\tx10, [x1]\n"
                   "  1c:\tldr\tx12, [x1, #8]\n  20:\tasr\tx11, x12, #63\n  24:\tbic\tx11, x10, x11\n"
                   "  28:\tadd\tx9, x9, x11\n  2c:\tldr\tw13, [x9]\n  30:\tret\n")
        self.assertEqual(findings("", check.AArch64, handler),
                         ["SharedXchg32: no sign select feeds an access: the Spectre mask was folded or lost",
                          *unmasked("2c: ldr w13, [x9]")])

    def test_a_bic_of_a_redefined_sources_sign_spread_is_no_mask(self):
        # x10 is loaded again between the spread and the bic: the spread is of a value x10 no longer holds.
        handler = ("  10:\tldr\tx8, [x2, #8]\n  14:\tldr\tx9, [x8, #16]\n  18:\tldr\tx10, [x1]\n"
                   "  1c:\tasr\tx11, x10, #63\n  20:\tldr\tx10, [x1, #8]\n  24:\tbic\tx11, x10, x11\n"
                   "  28:\tadd\tx9, x9, x11\n  2c:\tldr\tw13, [x9]\n  30:\tret\n")
        self.assertEqual(findings("", check.AArch64, handler),
                         ["SharedXchg32: no sign select feeds an access: the Spectre mask was folded or lost",
                          *unmasked("2c: ldr w13, [x9]")])

    def test_the_mask_is_made_only_of_the_guests_own_sign_spread(self):
        # A shared row that loads its base (x9) and the guest's offset (x10), masks the offset into x13 by the code
        # between, and accesses the base offset by it: accepted where that code is a mask, refused where it is not.
        def accepted(body, isa=check.AArch64):
            prefix, tail = {check.AArch64: (("ldr x8, [x2, #8]", "ldr x9, [x8, #16]", "ldr x10, [x1]"),
                                            ("add x9, x9, x13", "ldr w14, [x9]", "ret")),
                            check.X86: (("mov 0x8(%rdx),%rax", "mov 0x10(%rax),%r9", "mov %r9,%r8", "mov (%rsi),%r10"),
                                        ("add %r11,%r9", "mov (%r9),%ecx", "jmp *%rax"))}[isa]
            lines = [*prefix, *body.split("; "), *tail]
            text = "".join(f"  {0x10 + 4 * index:x}:\t{line.replace(' ', chr(9), 1)}\n" for index, line in enumerate(lines))
            sections = {check.handlerSection(1): text}
            return check.findings(lambda section: sections.get(section, ""), [(1, "SharedXchg32", True)], isa) == []
        cases = {
            "rangeMask() unfolded": ("asr x11, x10, #63; bic x13, x10, x11", True),
            "GCC's asr, mvn and and": ("asr x11, x10, #63; mvn x11, x11; and x13, x10, x11", True),
            "the spread folded into its use": ("bic x13, x10, x10, asr #63", True),
            "a copy made after the spread": ("asr x11, x10, #63; mov x12, x10; bic x13, x12, x11", True),
            "bics": ("asr x11, x10, #63; bics x13, x10, x11", True),
            "a spread of the mask's value cleared from it": (
                "asr x11, x10, #63; bic x12, x10, x11; asr x11, x12, #63; bic x13, x12, x11", True),
            "the spread anded, not its complement": ("asr x11, x10, #63; and x13, x10, x11", False),
            "another value's spread anded": ("ldr x12, [x1, #8]; asr x11, x12, #63; and x13, x10, x11", False),
            "another value's spread's complement anded": (
                "ldr x12, [x1, #8]; asr x11, x12, #63; mvn x11, x11; and x13, x10, x11", False),
            "the offset redefined before its spread's complement": (
                "asr x11, x10, #63; ldr x10, [x1, #8]; mvn x11, x11; and x13, x10, x11", False),
            "a complement by eor": ("ldr x12, [x1, #8]; asr x11, x12, #63; eor x11, x11, #0xffffffffffffffff; "
                                    "and x13, x10, x11", False),
            "another value's spread folded into a bic": ("ldr x12, [x1, #8]; bic x13, x10, x12, asr #63", False),
            "... into an orr": ("ldr x12, [x1, #8]; orr x13, x10, x12, asr #63", False),
            "... into an add": ("ldr x12, [x1, #8]; add x13, x10, x12, asr #63", False),
            "a select on another value's sign": ("ldr x12, [x1, #8]; cmp x12, #0; csel x13, x10, xzr, ge", False),
            "csinv of the mask's value and the offset": (
                "asr x11, x10, #63; bic x12, x10, x11; cmp w3, #0; csinv x13, x12, x10, ne", False),
            "the offset's low half written": ("asr x11, x10, #63; mov w10, w12; bic x13, x10, x11", False),
            "the offset's half written by movk": ("asr x11, x10, #63; movk x10, #0x1, lsl #16; bic x13, x10, x11",
                                                  False),
            "a 32-bit bic": ("asr x11, x10, #63; bic w13, w10, w11", False),
            "the spread written back by a post-indexed load": ("asr x11, x10, #63; ldr x0, [x11], #8; bic x13, x10, x11",
                                                               False),
            "... by a pre-indexed one": ("asr x11, x10, #63; ldr x0, [x11, #8]!; bic x13, x10, x11", False),
            "the offset written back": ("asr x11, x10, #63; ldr x0, [x10], #8; bic x13, x10, x11", False),
            "the offset reloaded past a branch": ("asr x11, x10, #63; cbz x3, 0x24; ldr x10, [x1, #8]; "
                                                  "bic x13, x10, x11", False),
            "the spread in place of the offset": ("asr x10, x10, #63; bic x13, x10, x10", False),
            "the offset reloaded by a pair's load": ("asr x11, x10, #63; ldp x10, x12, [x1]; bic x13, x10, x11", False),
            "a call between": ("asr x11, x10, #63; bl 0x0; bic x13, x10, x11", False),
        }
        for name, (body, expected) in cases.items():
            with self.subTest(name):
                self.assertEqual(accepted(body), expected)
        # x86-64: GCC keeps rangeMask()'s sar, not and and; a sign spread of a 32-bit register is by 31 at most.
        cases = {
            "GCC's sar, not and and": ("mov %r10,%r11; sar $0x3f,%r11; not %r11; and %r10,%r11", True),
            "the mask's value anded with the offset, a subset of its bits": (
                "mov %r10,%r11; sar $0x3f,%r11; not %r11; and %r10,%r11; mov %r11,%rbx; and %r10,%rbx; "
                "mov %rbx,%r11", True),
            "a select on the offset's sign": ("xor %r11,%r11; test %r10,%r10; cmovns %r10,%r11", True),
            "the spread anded, not its complement": ("mov %r10,%r11; sar $0x3f,%r11; and %r10,%r11", False),
            "a 32-bit sar by 31": ("mov %r10,%r11; sar $0x1f,%r11d; and %r10,%r11", False),
            "a 32-bit sar by 63": ("mov %r10,%r11; sar $0x3f,%r11d; not %r11; and %r10,%r11", False),
            "andn": ("mov %r10,%r11; sar $0x3f,%r11; andn %r10,%r11,%r11", False),
            "another value's spread anded": ("mov 0x8(%rsi),%r12; mov %r12,%r11; sar $0x3f,%r11; and %r10,%r11", False),
            "another value's spread's complement anded": (
                "mov 0x8(%rsi),%r12; mov %r12,%r11; sar $0x3f,%r11; not %r11; and %r10,%r11", False),
            "a select on another value's sign": ("mov 0x8(%rsi),%r12; xor %r11,%r11; test %r12,%r12; "
                                                  "cmovns %r10,%r11", False),
            "a select of the offset where it is negative": ("xor %r11,%r11; test %r10,%r10; cmovs %r10,%r11", False),
        }
        for name, (body, expected) in cases.items():
            with self.subTest(name):
                self.assertEqual(accepted(body, check.X86), expected)

    def test_a_shared_rows_trace_cut_by_its_budget_is_refused(self):
        sections = {check.handlerSection(1): LOADED_MASKED + "  2e:\tjmp    *%rax\n"}
        with unittest.mock.patch.object(check, "TRACE_BUDGET", 4):
            problems = check.findings(lambda section: sections.get(section, ""), [(1, "SharedXchg32", True)])
        self.assertEqual(problems, ["SharedXchg32: the trace passed its budget of 4 states: nothing proven"])

    def test_an_exchange_writes_its_source_too(self):
        # The context's pointer swapped into another register, and the base reloaded through it: neither access
        # is the interpreter's own.
        self.assertEqual(findings("  2e:\tmov    $0x0,%rbx\n  35:\txchg   %rax,%rbx\n  38:\tmov    0x10(%rbx),%rdi\n"
                                  "  3c:\tmov    (%rdi,%r10,1),%ecx\n  40:\tjmp    *%rax\n"),
                         unmasked("38: mov 0x10(%rbx), %rdi") + unmasked("3c: mov (%rdi,%r10,1), %ecx"))

    def test_a_pointer_formed_by_lea_is_followed(self):
        # A pointer to the context's field, and the base reloaded through it, offset by the guest's address.
        self.assertEqual(findings("  2e:\tlea    0x8(%rdx),%rbx\n  32:\tmov    (%rbx),%rcx\n"
                                  "  35:\tmov    0x10(%rcx),%rdi\n  39:\tmov    (%rdi,%r10,1),%ecx\n"
                                  "  3d:\tjmp    *%rax\n"),
                         unmasked("39: mov (%rdi,%r10,1), %ecx"))

    def test_a_pairs_load_reloads_the_base(self):
        self.assertEqual(findings("  2c:\tldp\tx12, x13, [x8, #8]\n  30:\tldr\tw14, [x13, x10]\n  34:\tret\n",
                                  check.AArch64, AARCH64_LOADED),
                         unmasked("30: ldr w14, [x13, x10]"))

    def test_a_pairs_store_into_a_slot_is_unknown(self):
        # It overwrites part of a slot another store wrote: the base, reloaded from there.
        self.assertEqual(findings("  2a:\tstp\tx1, x9, [sp, #16]\n  2c:\tldr\tx13, [sp, #24]\n"
                                  "  30:\tldr\tw14, [x13, x10]\n  34:\tret\n", check.AArch64, AARCH64_LOADED),
                         unmasked("30: ldr w14, [x13, x10]"))

    def test_a_relocated_operand_is_no_exemption(self):
        # A table the binary holds, read at the guest's index, and a relocated immediate stored at the base plus it.
        self.assertEqual(findings("  2e:\tmov    0x0(,%r10,8),%rbx\n\t\t\t32: R_X86_64_32S\ttable\n"
                                  "  36:\tjmp    *%rax\n"),
                         unmasked("2e: mov 0x0(,%r10,8), %rbx"))
        self.assertEqual(findings("  2e:\tmovq   $0x0,(%r8,%r10,1)\n\t\t\t32: R_X86_64_32S\tsym\n"
                                  "  36:\tjmp    *%rax\n"),
                         unmasked("2e: movq $0x0, (%r8,%r10,1)"))

    def test_a_guest_value_stored_and_reloaded_is_unknown(self):
        # Stored into the context, through a pointer, and loaded back: no later load of the path is known.
        self.assertEqual(findings("  2e:\tmov    %r10,0x40(%rdx)\n  32:\tmov    0x40(%rdx),%rbx\n"
                                  "  36:\tmov    (%r8,%rbx,1),%ecx\n  3a:\tjmp    *%rax\n"),
                         unmasked("36: mov (%r8,%rbx,1), %ecx"))

    def test_cmpxchg16b_writes_rdx(self):
        self.assertEqual(findings("  2e:\tlock cmpxchg16b (%r9)\n  33:\tmov    (%r8,%rdx,1),%ecx\n"
                                  "  37:\tjmp    *%rax\n"),
                         unmasked("33: mov (%r8,%rdx,1), %ecx"))

    def test_the_mask_offset_by_a_guest_value_is_no_mask(self):
        # Every register of the address must be the mask's or safe: the mask's value plus the guest's is neither.
        self.assertEqual(findings("  2e:\tmov    %r11,%rbx\n  31:\tadd    %r10,%rbx\n  34:\tmov    (%r8,%rbx,1),%ecx\n"
                                  "  38:\tjmp    *%rax\n"),
                         unmasked("34: mov (%r8,%rbx,1), %ecx"))

    def test_an_aarch64_register_list_load_writes_its_registers(self):
        # A lane load from the frame into v0, which held a constant: the masked base offset by it is unmasked.
        self.assertEqual(findings("  2c:\tmovi\tv0.2d, #0x0\n  30:\tld1\t{v0.d}[0], [x1]\n  34:\tfmov\tx13, d0\n"
                                  "  38:\tldr\tw14, [x9, x13]\n  3c:\tret\n", check.AArch64, AARCH64_LOADED),
                         unmasked("38: ldr w14, [x9, x13]"))

    def test_a_handler_without_a_select_is_refused(self):
        sections = {check.handlerSection(1): SELECTING, check.handlerSection(2): BRANCHING}
        problems = check.findings(lambda section: sections.get(section, ""),
                                  [(1, "I32Load", False), (2, "I32Store", False)])
        # Its access through memory 0's base (rcx, the handler's fourth argument) is unmasked too.
        self.assertEqual(problems, ["I32Store: no sign select feeds an access: the Spectre mask was folded or lost",
                                    "I32Store: an access through the memory's base no sign select masks, at "
                                    "5a: mov (%rcx,%r10,1), %r10d"])

    def test_every_access_through_the_base_must_be_masked(self):
        # One masked access proves nothing of a second, through the base and the guest's own offset.
        twice = SELECTING.replace("  5e:\tjmp    *%rax\n", "  5e:\tmov    (%rcx,%rdx,1),%r11d\n  62:\tjmp    *%rax\n")
        sections = {check.handlerSection(1): twice}
        self.assertEqual(check.findings(lambda section: sections.get(section, ""), [(1, "I32Load", False)]),
                         ["I32Load: an access through the memory's base no sign select masks, at "
                          "5e: mov (%rcx,%rdx,1), %r11d"])
        # On every path: a branch around the masked access to an unmasked one.
        around = ("  50:\tjne    5e <x>\n" + SELECTING.replace("  5e:\tjmp    *%rax\n", "")
                  + "  5e:\tmov    (%rcx,%rdx,1),%r11d\n  62:\tjmp    *%rax\n")
        sections = {check.handlerSection(1): around}
        self.assertEqual(len(check.findings(lambda section: sections.get(section, ""), [(1, "I32Load", False)])), 1)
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
        maskedCode = "  e:\txor    %r14,%r14\n  f:\ttest   %r10,%r10\n  10:\tcmovns %r10,%r14\n  14:\tmov    (%rsi,%r14,1),%eax\n  18:\tret\n"
        unmaskedCode = "  e:\txor    %r14,%r14\n  f:\ttest   %r10,%r10\n  10:\tcmovns %r10,%r14\n  14:\tmov    (%rsi,%rdx,1),%eax\n  18:\tret\n"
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
        self.assertEqual(check.findings(lambda section: "", [(1, "I32Load", False)]),
                         ["I32Load: no handler in the object"])

    def test_the_select_must_feed_the_access_address(self):
        # The select's value is the access's index: the mask guards the access.
        self.assertTrue(feeds(SELECTING))
        # A select whose value no access reads proves nothing: the access is through the unmasked offset.
        self.assertFalse(feeds("  54:\txor    %r14,%r14\n  55:\ttest   %r10,%r10\n  56:\tcmovns %r10,%r14\n  5a:\tmov    (%rcx,%r10,1),%r10d\n  5e:\tjmp    *%rax\n"))
        # Overwritten before the access, the select's value is lost.
        self.assertFalse(feeds("  54:\txor    %r14,%r14\n  55:\ttest   %r10,%r10\n  56:\tcmovns %r10,%r14\n  5a:\tmov    %rdx,%r14\n  5d:\tmov    (%rcx,%r14,1),%eax\n"))
        # Zeroed by the idiom, too.
        self.assertFalse(feeds("  54:\txor    %r10,%r10\n  55:\ttest   %r14,%r14\n  56:\tcmovs  %r10,%r14\n  5a:\txor    %r14d,%r14d\n  5d:\tmov    (%rcx,%r14,1),%eax\n"))
        # Carried through arithmetic and a 32-bit move, it still is the address; a store's address counts too.
        self.assertTrue(feeds("  54:\txor    %rbx,%rbx\n  55:\ttest   %r10,%r10\n  56:\tcmovs  %rbx,%r10\n  5a:\tadd    %rcx,%r10\n  5d:\tmov    %r10d,%r11d\n"
                              "  60:\tmov    %eax,(%r11)\n"))
        # A lea of it, as a memset's destination is formed.
        self.assertTrue(feeds("  54:\txor    %rbx,%rbx\n  55:\ttest   %r10,%r10\n  56:\tcmovs  %rbx,%r10\n  5a:\tlea    (%rcx,%r10,1),%rdi\n  5e:\tmov    %al,(%rdi)\n"))
        # The value a store writes is no address.
        self.assertFalse(feeds("  54:\txor    %rbx,%rbx\n  55:\ttest   %r10,%r10\n  56:\tcmovs  %rbx,%r10\n  5a:\tmov    %r10,(%rsi,%rax,8)\n  5e:\tjmp    *%rax\n"))

    def test_only_a_select_on_the_sign_is_a_mask(self):
        # A choice of memory (cmove) or std::min() (cmovb) is no mask, whatever address it feeds.
        self.assertFalse(feeds("  56:\tcmove  %r10,%r14\n  5a:\tmov    (%rcx,%r14,1),%r10d\n"))
        self.assertFalse(feeds("  56:\tcmovb  %r10,%r14\n  5a:\tmov    (%rcx,%r14,1),%r10d\n"))
        self.assertTrue(feeds("  54:\txor    %r14,%r14\n  55:\ttest   %r10,%r10\n  56:\tcmovge %r10,%r14\n  5a:\tmov    (%rcx,%r14,1),%r10d\n"))

    def test_a_select_on_the_trap_path_proves_nothing(self):
        # The check branches to the trap, which selects; the access on the fall-through path is unmasked.
        self.assertFalse(feeds("  10:\tsub    %r10,%r11\n  13:\tjs     30 <x+0x30>\n  15:\tmov    (%rcx,%r10,1),%eax\n"
                               "  19:\tjmp    *%rax\n  2e:\txor    %rbx,%rbx\n  2f:\ttest   %r10,%r10\n  30:\tcmovs  %rbx,%r10\n  34:\tjmp    40 <trap>\n"))

    def test_the_masks_sign_spread_counts(self):
        # GCC keeps runtime::rangeMask()'s arithmetic as written: the sign spread, not a cmov.
        self.assertTrue(feeds("  44:\tsub    %rdx,%rax\n  48:\tsar    $0x3f,%rax\n  4c:\tnot    %rax\n  4f:\tand    %rdx,%rax\n"
                              "  52:\tmov    (%r11,%rax,1),%eax\n"))
        self.assertFalse(feeds("  44:\tsub    %rdx,%rax\n  48:\tsar    $0x3e,%rax\n  4c:\tnot    %rax\n  4f:\tand    %rdx,%rax\n"
                               "  52:\tmov    (%r11,%rax,1),%eax\n"))
        # The handler's whole trace finds it too.
        spread = {check.handlerSection(1): "  44:\tsub    %rdx,%rax\n  48:\tsar    $0x3f,%rax\n  4c:\tnot    %rax\n  4f:\tand    %rdx,%rax\n"
                                           "  52:\tmov    (%r11,%rax,1),%eax\n  55:\tjmp    *%rcx\n"}
        self.assertEqual(check.findings(lambda section: spread.get(section, ""), [(1, "I32Load", False)]), [])

    def test_a_spill_keeps_the_taint_and_a_call_clobbers_its_registers(self):
        spilled = ("  e:\txor    %rbx,%rbx\n  f:\ttest   %rdi,%rdi\n  10:\tcmovs  %rbx,%rdi\n  14:\tmov    %rdi,0x30(%rsp)\n  19:\tcall   *0x18(%rax)\n"
                   "  1c:\tmov    0x30(%rsp),%rdi\n  21:\tmov    (%rdi),%eax\n")
        self.assertTrue(feeds(spilled))
        clobbered = "  e:\txor    %rbx,%rbx\n  f:\ttest   %rdi,%rdi\n  10:\tcmovs  %rbx,%rdi\n  14:\tcall   *0x18(%rax)\n  17:\tmov    (%rdi),%eax\n"
        self.assertFalse(feeds(clobbered))

    def test_a_bulk_call_counts_its_address_arguments_and_its_count(self):
        call = "  1b:\tcall   20 <x>\n\t\t\t1c: R_X86_64_PLT32\t{}-0x4\n"
        destination = "  e:\txor    %r11,%r11\n  f:\ttest   %rdi,%rdi\n  10:\tcmovs  %r11,%rdi\n  14:\tadd    %rcx,%rdi\n"
        count = "  17:\tand    %rdi,%rdx\n"
        # memset's destination and its count, both masked, prove it.
        self.assertTrue(feeds(destination + count + call.format("memset")))
        # The destination alone does not: an unmasked count writes past it.
        self.assertFalse(feeds(destination + call.format("memset")))
        # Nor the count alone.
        self.assertFalse(feeds("  e:\txor    %r11,%r11\n  f:\ttest   %rdx,%rdx\n  10:\tcmovs  %r11,%rdx\n" + call.format("memset")))
        # memmove's source is an address too: the destination and the count leave it unmasked.
        self.assertFalse(feeds(destination + count + call.format("memmove")))
        source = "  18:\tlea    (%rdi,%rdx,1),%rsi\n"
        self.assertTrue(feeds(destination + count + source + call.format("memmove")))
        # A masked byte on one path proves nothing of a memmove on another whose count is unmasked (copySegment()
        # with its count's mask dropped: the count == 1 path copies one byte through the masked source).
        paths = ("  e:\txor    %r11,%r11\n  f:\ttest   %rdi,%rdi\n  10:\tcmovs  %r11,%rdi\n  14:\tlea    (%rdi,%r9,1),%rsi\n  18:\tcmp    $0x1,%rdx\n"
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
        problems = check.findings(lambda section: sections.get(section, ""), [(4, "MemoryFill", False)])
        self.assertIn("MemoryFill: an access through the memory's base no sign select masks, at "
                      "1b: memset without every address and its count masked", problems)

    def test_an_access_call_proves_its_row_by_its_address_argument(self):
        call = "  1b:\tcall   20 <x>\n\t\t\t1c: R_X86_64_PLT32\t{}-0x4\n  20:\tjmp    *%rax\n"
        execute = "_ZN7isoline7runtime19executeAtomicAccessERKNS_6binary15AtomicAccessRowERKNS0_12AtomicMemoryEmRKSt5arrayImLm3EE"
        wait = "_ZNK7isoline7runtime5Store10atomicWaitERKNS0_18SharedLinearMemoryEmNS0_13ExpectedValueEl"
        notify = "_ZN7isoline7runtime11WaiterTable6notifyEmj"
        # The access's effective address (the third argument, rdx), masked, proves the row.
        self.assertTrue(feeds("  e:\txor    %r11,%r11\n  f:\ttest   %rdx,%rdx\n  10:\tcmovs  %r11,%rdx\n" + call.format(execute)))
        # Masked into another argument, it does not: the access reads at the unmasked address.
        unmasked = "  e:\txor    %r11,%r11\n  f:\ttest   %rsi,%rsi\n  10:\tcmovs  %r11,%rsi\n" + call.format(execute)
        code = check.parseInstructions(unmasked)
        verdict = check.traceAccesses(code, min(code), lambda *arguments: False)
        self.assertEqual(verdict.unmasked, [f"1b: {execute} at an unmasked address"])
        self.assertFalse(verdict.proves())
        # A wait's result is returned in memory: its address is the fourth argument on x86-64 (rcx), past the
        # result's pointer.
        self.assertTrue(feeds("  e:\txor    %r11,%r11\n  f:\ttest   %rcx,%rcx\n  10:\tcmovs  %r11,%rcx\n" + call.format(wait)))
        self.assertFalse(feeds("  e:\txor    %r11,%r11\n  f:\ttest   %rdx,%rdx\n  10:\tcmovs  %r11,%rdx\n" + call.format(wait)))
        # A notify's is the second, past the table (rsi).
        self.assertTrue(feeds("  e:\txor    %r11,%r11\n  f:\ttest   %rsi,%rsi\n  10:\tcmovs  %r11,%rsi\n" + call.format(notify)))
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
        self.assertEqual(check.findings(lambda section: sections.get(section, ""), [(1, "I32Load", False)]), [])
        sections[CALLEE] = BRANCHING
        problems = check.findings(lambda section: sections.get(section, ""), [(1, "I32Load", False)])
        self.assertEqual(problems[0], "I32Load: no sign select feeds an access: the Spectre mask was folded or lost")

    def test_a_callee_accesses_through_its_tainted_arguments(self):
        # GCC 14 leaves storeLittleEndian() out of line: the masked address is its first argument.
        store = (".text._ZN7isoline11interpreter17storeLittleEndianIjEEvPSt4bytej")
        caller = ("  0c:\tsub    %rcx,%rdi\n  10:\tsar    $0x3f,%rdi\n  14:\tnot    %rdi\n  17:\tand    %rcx,%rdi\n  1a:\tadd    %r8,%rdi\n"
                  "  1d:\tcall   22 <x>\n\t\t\t1e: R_X86_64_PLT32\t_ZN7isoline11interpreter17storeLittleEndianIjEEvPSt4bytej-0x4\n"
                  "  22:\tjmp    *%rax\n")
        sections = {check.handlerSection(1): caller, store: "   0:\tmov    %esi,(%rdi)\n   2:\tret\n"}
        self.assertEqual(check.findings(lambda section: sections.get(section, ""), [(1, "I32Load", False)]), [])
        # The same callee, handed an unmasked address, proves nothing.
        sections[check.handlerSection(1)] = caller.replace("sar    $0x3f,%rdi", "shr    $0x3f,%rdi")
        problems = check.findings(lambda section: sections.get(section, ""), [(1, "I32Load", False)])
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
        self.assertEqual(check.findings(lambda section: sections.get(section, ""), [(1, "I32Load", False)]), [])
        # The callee is traced with the registers the jump hands it: its access through the base is unmasked.
        sections[through] = "   0:\tmov    (%rcx,%rdx,1),%r11d\n   4:\tret\n"
        self.assertEqual(check.findings(lambda section: sections.get(section, ""), [(1, "I32Load", False)]),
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
        self.assertEqual(check.findings(lambda section: sections.get(section, ""), [(1, "I32Load", False)]),
                         ["I32Load: an access through the memory's base no sign select masks, at "
                          "3b21: mov (%rcx,%rdx,1), %r11d"])
        # The taint crosses the edges too: a select in the hot part masks the access in the cold one.
        sections[check.handlerSection(1)] = ("  4e:\txor    %rdx,%rdx\n  4f:\ttest   %r10,%r10\n  50:\tcmovns %r10,%rdx\n  54:\tjmp    59 <x>\n"
                                              "\t\t\t55: R_X86_64_PC32\t.text.unlikely+0x10\n")
        self.assertEqual(check.findings(lambda section: sections.get(section, ""), [(1, "I32Load", False)]), [])
        # A conditional branch by relocation goes there and on to the next instruction: neither is skipped.
        sections[check.handlerSection(1)] = ("  4e:\txor    %rdx,%rdx\n  4f:\ttest   %r10,%r10\n  50:\tcmovns %r10,%rdx\n  54:\tjb     59 <x>\n"
                                              "\t\t\t56: R_X86_64_PC32\t.text.unlikely+0x10\n"
                                              "  5a:\tmov    (%rcx,%r8,1),%r11d\n  5e:\tjmp    *%rax\n")
        self.assertEqual(check.findings(lambda section: sections.get(section, ""), [(1, "I32Load", False)]),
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
                problems = check.findings(lambda section: sections.get(section, ""), [(1, "I32Load", False)])
                self.assertEqual(len(problems), 1)
                self.assertRegex(problems[0], r"^I32Load: no code found for the branch or call at 5e: j(mp|ne) to "
                                              r"\S+: nothing past it is proven$")

    def test_a_conditional_jump_to_a_function_is_a_tail_call(self):
        # GCC tail-calls conditionally (jne callThrough): the callee is traced with the registers the jump hands it,
        # and the fall-through goes on with them unclobbered.
        through = ".text._ZN7isoline11interpreter11callThroughEv"
        handler = ("  4e:\txor    %rdx,%rdx\n  4f:\ttest   %r10,%r10\n  50:\tcmovns %r10,%rdx\n  54:\tjne    59 <x>\n\t\t\t55: R_X86_64_PLT32\t"
                   "_ZN7isoline11interpreter11callThroughEv-0x4\n  59:\tmov    (%rcx,%rdx,1),%r11d\n  5d:\tret\n")
        sections = {check.handlerSection(1): handler, through: "   0:\tmov    (%rcx,%rdx,1),%r11d\n   4:\tret\n"}
        self.assertEqual(check.findings(lambda section: sections.get(section, ""), [(1, "I32Load", False)]), [])
        sections[through] = "   0:\tmov    (%rcx,%rsi,1),%r11d\n   4:\tret\n"
        self.assertEqual(check.findings(lambda section: sections.get(section, ""), [(1, "I32Load", False)]),
                         ["I32Load: an access through the memory's base no sign select masks, at "
                          "0: mov (%rcx,%rsi,1), %r11d"])

    def test_a_call_the_assembler_names_by_its_section_is_traced(self):
        # A call of a local isoline function (a .part clone) is relocated against its section: traced as a callee,
        # where the section's label names an isoline function; another's (the C++ library's) is not.
        caller = ("  50:\tmov    %rcx,%rdi\n  53:\tcall   58 <x>\n\t\t\t54: R_X86_64_PLT32\t.text+0x1c\n"
                  "  56:\txor    %rdx,%rdx\n  57:\ttest   %rbx,%rbx\n  58:\tcmovns %rbx,%rdx\n  5c:\tmov    (%rcx,%rdx,1),%r11d\n  60:\tret\n")
        local = ("0000000000000020 <_ZN7isoline7runtime5Store6memoryEj.part.0>:\n"
                 "  20:\tmov    (%rdi),%eax\n  22:\tret\n")
        sections = {check.handlerSection(1): caller, ".text": local}
        self.assertEqual(check.findings(lambda section: sections.get(section, ""), [(1, "I32Load", False)]),
                         ["I32Load: an access through the memory's base no sign select masks, at 20: mov (%rdi), %eax"])
        sections[".text"] = local.replace("_ZN7isoline7runtime5Store6memoryEj.part.0", "_ZNSt6vectorImE9push_backEv")
        self.assertEqual(check.findings(lambda section: sections.get(section, ""), [(1, "I32Load", False)]), [])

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
                "  10:\txor    %rdx,%rdx\n  11:\ttest   %r10,%r10\n  12:\tcmovns %r10,%rdx\n  14:\tjmp    19 <f+0x9>\n\t\t\t15: R_X86_64_PC32\t.text.unlikely\n"),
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
        # Clang's select: zero where the bytes left (x12, computed from the guest's offset x9) are negative.
        sign = "  38:\tsub\tx12, x4, x9\n  3c:\tcmp\tx12, #0\n"
        self.assertTrue(feeds(sign + "  40:\tcsel\tx10, x9, xzr, ge\n  44:\tldr\tw11, [x3, x10]\n  48:\tbr\tx6\n", isa))
        self.assertFalse(feeds(sign + "  40:\tcsel\tx10, x9, xzr, eq\n  44:\tldr\tw11, [x3, x10]\n  48:\tbr\tx6\n", isa))
        self.assertFalse(feeds(sign + "  40:\tcsel\tx10, x9, xzr, ge\n  44:\tldr\tw11, [x3, x9]\n  48:\tbr\tx6\n", isa))
        # The guest's offset where it is negative, zero where it is not, is no mask.
        self.assertFalse(feeds(sign + "  40:\tcsel\tx10, x9, xzr, lt\n  44:\tldr\tw11, [x3, x10]\n  48:\tbr\tx6\n", isa))
        # Nor is a select on the sign of a value not computed from the one it chooses.
        self.assertFalse(feeds("  3c:\tcmp\tx5, #0\n  40:\tcsel\tx10, x9, xzr, ge\n  44:\tldr\tw11, [x3, x10]\n"
                               "  48:\tbr\tx6\n", isa))
        # Clang folds the spread into its use as a shifted operand; a store's data register is no address.
        self.assertTrue(feeds("  7c:\tsub\tx10, x4, x9\n  80:\tbic\tx2, x9, x10, asr #63\n  84:\tadd\tx0, x19, x2\n"
                              "  88:\tbl\t0x88 <x>\n\t\t0000000000000088:  R_AARCH64_CALL26\tmemset\n", isa))
        self.assertTrue(feeds("  68:\tsub\tx10, x4, x9\n  6c:\tasr\tx10, x10, #63\n  70:\tmvn\tx10, x10\n"
                              "  74:\tand\tx2, x10, x9\n  78:\tstr\tw8, [x3, x2]\n", isa))
        self.assertFalse(feeds("  68:\tsub\tx10, x4, x9\n  6c:\tasr\tx10, x10, #63\n  70:\tmvn\tx10, x10\n"
                               "  74:\tand\tx2, x10, x9\n  78:\tstr\tx2, [x3, x9]\n", isa))
        # csetm on the sign is the spread, from what set the flags.
        self.assertTrue(feeds("  68:\tsubs\tx10, x4, x9\n  6c:\tcsetm\tx10, lt\n  70:\tbic\tx2, x9, x10\n"
                              "  78:\tstr\tw8, [x3, x2]\n", isa))
        # The complement of the low half of a spread is no spread's: a 32-bit write is a value of its own.
        self.assertFalse(feeds("  68:\tsub\tx10, x4, x9\n  6c:\tasr\tx10, x10, #63\n  70:\tmvn\tw10, w10\n"
                               "  74:\tand\tx2, x10, x9\n  78:\tstr\tw8, [x3, x2]\n", isa))

    def test_llvm_objdumps_format_is_read(self):
        # llvm-objdump pads the address with spaces before the tab, prefixes targets with 0x and spaces operands.
        code = check.parseInstructions(
            "      10:      \tjs\t0x2e <x+0x2e>\n      12:      \tjmp\t*%rax\n"
            "      2e:      \txorq\t%rbx, %rbx\n      2f:      \ttestq\t%r10, %r10\n      30:      \tcmovsq\t%rbx, %r10\n      34:      \tmovl\t(%rcx,%r10), %eax\n"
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
            "  10:\tcmp    %r8,%rbx\n  13:\tja     2e <x+0x2e>\n  15:\tjmp    *%rax\n"
            "  2e:\txor    %r14,%r14\n  2f:\ttest   %r10,%r10\n  30:\tcmovns %r10,%r14\n  34:\tmov    (%rcx,%r14,1),%eax\n  38:\tjmp    *%rcx\n"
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
        table = "".join(f"{offset * 8:016x} R_X86_64_64       .text+0x{entry:x}\n" for offset, entry in enumerate((0x40, 0xe, 0x40)))
        text = ("  e:\txor    %r14,%r14\n  f:\ttest   %r10,%r10\n  10:\tcmovns %r10,%r14\n  14:\tmov    (%rcx,%r14,1),%eax\n  18:\tjmp    *%rcx\n"
                "  40:\tmov    (%rcx),%eax\n  44:\tjmp    *%rax\n")
        problems = check.loopFindings("switch", lambda section: text if section == ".text" else "", lambda: [table],
                                      [(1, "I32Load", False), (2, "I32Store", False)], 3)
        self.assertEqual(problems,
                         ["switch I32Store: no sign select feeds an access: the Spectre mask was folded or lost"])
        self.assertEqual(check.loopFindings("switch", lambda section: "", lambda: [""], [(1, "I32Load", False)], 3),
                         ["switch: no table of 3 operation entries in the object"])


if __name__ == "__main__":
    sys.exit(unittest.main())
