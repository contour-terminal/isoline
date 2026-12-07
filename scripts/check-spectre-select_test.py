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

# A handler's mask (handlerEntry(): rsi the frame, rcx the base, r8 the size): the guest's address (r9) loaded from the
# frame, the items left after it (r10), and a select on their sign of it or zero (r14), the access's address.
SELECTING = ("  51:\tmov    (%rsi),%r9\n  52:\tmov    %r8,%r10\n  53:\tsub    %r9,%r10\n"
             "  54:\txor    %r14,%r14\n  55:\ttest   %r10,%r10\n  56:\tcmovns %r9,%r14\n"
             "  5a:\tmov    (%rcx,%r14,1),%r10d\n  5e:\tjmp    *%rax\n")
BRANCHING = ("  3b:\tcmp    %r8,%rbx\n  3e:\tja     90 <x>\n  5a:\tmov    (%rcx,%r10,1),%r10d\n  5e:\tjmp    *%rax\n"
             "  90:\tud2\n")
CALLING = ("  3d:\tcall   42 <x>\n\t\t\t3e: R_X86_64_PLT32\t"
           "_ZN7isoline11interpreter15memoryOperationILNS0_11OperationIdE1EEENS0_4FlowERNS0_5StateE-0x4\n"
           "  42:\tjmp    *%rax\n")
# A shared row's handler: its SharedLinearMemory (rax) is loaded through the context (rdx), its base (r9, and a copy in
# r8) and its size (rbx) from that memory's fields (check.LOADED_FIELDS); the guest's own address (r10) is loaded from
# the frame (rsi), the items left after it (size - address) spread over the word, complemented and anded with it
# (rangeMask()), and the mask (r11) is added to the base before the access.
LOADED_MASKED = ("  10:\tmov    0x8(%rdx),%rax\n  14:\tmov    0x60(%rax),%r9\n  18:\tmov    %r9,%r8\n"
                 "  1b:\tmov    (%rsi),%r10\n  1e:\tmov    0x90(%rax),%rbx\n  20:\tmov    %rbx,%r11\n"
                 "  21:\tsub    %r10,%r11\n  22:\tsar    $0x3f,%r11\n"
                 "  23:\tnot    %r11\n  25:\tand    %r10,%r11\n  28:\tadd    %r11,%r9\n  2b:\tmov    (%r9),%ecx\n")
# Its AArch64 twin: the memory (x8) through the context (x2), its base (x9) and size (x13), the guest's address (x10)
# from the frame (x1), the items left's sign spread cleared from it (asr and bic).
AARCH64_LOADED = ("  10:\tldr\tx8, [x2, #8]\n  14:\tldr\tx9, [x8, #96]\n  16:\tstr\tx0, [sp, #24]\n"
                  "  18:\tldr\tx10, [x1]\n  19:\tldr\tx13, [x8, #152]\n  1a:\tsub\tx11, x13, x10\n"
                  "  1c:\tasr\tx11, x11, #63\n  20:\tbic\tx11, x10, x11\n"
                  "  24:\tadd\tx9, x9, x11\n  28:\tldr\tw12, [x9]\n")
# A bulk body boundedBody() proves: memset()'s byte loop, its index (rax) from 0 below its count (rdx), each byte at its
# destination (rdi) plus the index, past a branch on the count's being 0.
BOUNDED_FILL = ("  0:\ttest   %rdx,%rdx\n  3:\tje     20 <x>\n  5:\txor    %eax,%eax\n"
                "  7:\tmov    %sil,(%rdi,%rax,1)\n  b:\tinc    %rax\n  e:\tcmp    %rax,%rdx\n  11:\tjne    7 <x>\n"
                "  20:\tret\n")
CALLEE = ".text._ZN7isoline11interpreter15memoryOperationILNS0_11OperationIdE1EEENS0_4FlowERNS0_5StateE"


def findings(tail, isa=check.X86, handler=LOADED_MASKED):
    """The findings of a shared row whose handler is @p handler followed by @p tail."""
    sections = {check.handlerSection(1): handler + tail}
    return check.findings(lambda section: sections.get(section, ""), [(1, "SharedXchg32", True)], isa)


def unmasked(access):
    """A shared row's finding of an unmasked @p access."""
    return [f"SharedXchg32: an access through the memory's base no sign select masks, at {access}"]


def proving(*symbols):
    """A callee check under which the isoline functions @p symbols prove the mask, and every other proves nothing."""
    return lambda symbol, arguments, loadsBase: check.Verdict(fed=symbol in symbols)


def bounded(text, address="%r10", left="%r12"):
    """@p text past the guest's address loaded from the frame into @p address, and the items left after it into
    @p left (the size, r8, less the address): what a handler's mask is made of."""
    return f"  1:\tmov    (%rsi),{address}\n  2:\tmov    %r8,{left}\n  3:\tsub    {address},{left}\n" + text


def proves(code, start, callee=None, isa=check.X86):
    """Whether traceAccesses() of @p code ({address: Instruction}) from @p start proves the mask."""
    return check.traceAccesses(code, start, callee or proving(), isa, check.handlerEntry(isa)).proves()


def feeds(text, isa=check.X86, callee=None):
    """Whether the fixture @p text, from its first instruction, feeds an access from a sign select."""
    code = check.parseInstructions(text, isa)
    return proves(code, min(code), callee, isa)


class SpectreSelectTest(unittest.TestCase):
    def test_checked_rows_are_the_memory_families_loads_and_stores_and_the_bulk_operations(self):
        self.assertEqual(check.checkedOperations(OPERATIONS),
                         [(1, "I32Load", False), (2, "I32Store", False), (4, "MemoryFill", check.IDENTIFIED),
                          (5, "TableGet", check.IDENTIFIED), (6, "CallIndirect", check.IDENTIFIED)])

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
        # An unmasked access through a loaded pointer: the shared row is refused for it, the unshared one, whose base
        # is its argument, is not. The unshared row's select is no mask of its own: the size it is made of is a field
        # only a shared row reads its memory's from (LOADED_FIELDS), so nothing it feeds proves that row.
        unmasked = LOADED_MASKED + "  2e:\tmov    (%r8,%r10,1),%ecx\n  32:\tjmp    *%rax\n"
        sections = {check.handlerSection(value): unmasked for value, _, _ in rows}
        self.assertEqual(check.findings(lambda section: sections.get(section, ""), rows),
                         ["AtomicCmpXchg32: no sign select feeds an access: the Spectre mask was folded or lost",
                          "SharedCmpXchg32: an access through the memory's base no sign select masks, at "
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
        # [x8, #96]! reads the field [x8, #96] does: the base, reloaded so, is the base.
        handler = ("  10:\tldr\tx8, [x2, #8]\n  14:\tldr\tx9, [x8, #96]\n  18:\tldr\tx10, [x1]\n"
                   "  19:\tldr\tx15, [x8, #152]\n  1a:\tsub\tx16, x15, x10\n"
                   "  1c:\tasr\tx11, x16, #63\n  20:\tbic\tx11, x10, x11\n  24:\tadd\tx9, x9, x11\n"
                   "  28:\tldr\tw12, [x9]\n  2c:\tldr\tx13, [x8, #96]!\n  30:\tldr\tw14, [x13, x10]\n"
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
        # A shared row that loads its base (x9), the guest's offset (x10) and the items left after it (x16: the size,
        # x15, less the offset), masks the offset into x13 by the code between, and accesses the base offset by it:
        # accepted where that code is a mask, refused where it is not.
        def accepted(body, isa=check.AArch64):
            prefix, tail = {check.AArch64: (("ldr x8, [x2, #8]", "ldr x9, [x8, #96]", "ldr x10, [x1]",
                                             "ldr x15, [x8, #152]", "sub x16, x15, x10"),
                                            ("add x9, x9, x13", "ldr w14, [x9]", "ret")),
                            check.X86: (("mov 0x8(%rdx),%rax", "mov 0x60(%rax),%r9", "mov %r9,%r8", "mov (%rsi),%r10",
                                         "mov 0x90(%rax),%rbx", "mov %rbx,%r15", "sub %r10,%r15"),
                                        ("add %r11,%r9", "mov (%r9),%ecx", "jmp *%rax"))}[isa]
            lines = [*prefix, *body.split("; "), *tail]
            text = "".join(f"  {0x10 + 4 * index:x}:\t{line.replace(' ', chr(9), 1)}\n" for index, line in enumerate(lines))
            sections = {check.handlerSection(1): text}
            return check.findings(lambda section: sections.get(section, ""), [(1, "SharedXchg32", True)], isa) == []
        cases = {
            "rangeMask() unfolded": ("asr x11, x16, #63; bic x13, x10, x11", True),
            "GCC's asr, mvn and and": ("asr x11, x16, #63; mvn x11, x11; and x13, x10, x11", True),
            "the spread folded into its use": ("bic x13, x10, x16, asr #63", True),
            "a copy made after the spread": ("asr x11, x16, #63; mov x12, x10; bic x13, x12, x11", True),
            "bics": ("asr x11, x16, #63; bics x13, x10, x11", True),
            "a spread of the mask's value cleared from it": (
                "asr x11, x16, #63; bic x12, x10, x11; asr x11, x16, #63; bic x13, x12, x11", True),
            "the spread anded, not its complement": ("asr x11, x16, #63; and x13, x10, x11", False),
            "the offset's own spread, no bound": ("asr x11, x10, #63; bic x13, x10, x11", False),
            "another value's spread anded": ("ldr x12, [x1, #8]; asr x11, x12, #63; and x13, x10, x11", False),
            "another value's spread's complement anded": (
                "ldr x12, [x1, #8]; asr x11, x12, #63; mvn x11, x11; and x13, x10, x11", False),
            "the offset redefined before its spread's complement": (
                "asr x11, x16, #63; ldr x10, [x1, #8]; mvn x11, x11; and x13, x10, x11", False),
            "a complement by eor": ("ldr x12, [x1, #8]; asr x11, x12, #63; eor x11, x11, #0xffffffffffffffff; "
                                    "and x13, x10, x11", False),
            "another value's spread folded into a bic": ("ldr x12, [x1, #8]; bic x13, x10, x12, asr #63", False),
            "... into an orr": ("ldr x12, [x1, #8]; orr x13, x10, x12, asr #63", False),
            "... into an add": ("ldr x12, [x1, #8]; add x13, x10, x12, asr #63", False),
            "a select on another value's sign": ("ldr x12, [x1, #8]; cmp x12, #0; csel x13, x10, xzr, ge", False),
            "csinv of the mask's value and the offset": (
                "asr x11, x16, #63; bic x12, x10, x11; cmp w3, #0; csinv x13, x12, x10, ne", False),
            "the offset's low half written": ("asr x11, x16, #63; mov w10, w12; bic x13, x10, x11", False),
            "the offset's half written by movk": ("asr x11, x16, #63; movk x10, #0x1, lsl #16; bic x13, x10, x11",
                                                  False),
            "a 32-bit bic": ("asr x11, x16, #63; bic w13, w10, w11", False),
            "the spread written back by a post-indexed load": ("asr x11, x16, #63; ldr x0, [x11], #8; bic x13, x10, x11",
                                                               False),
            "... by a pre-indexed one": ("asr x11, x16, #63; ldr x0, [x11, #8]!; bic x13, x10, x11", False),
            "the offset written back": ("asr x11, x16, #63; ldr x0, [x10], #8; bic x13, x10, x11", False),
            "the offset reloaded past a branch": ("asr x11, x16, #63; cbz x3, 0x24; ldr x10, [x1, #8]; "
                                                  "bic x13, x10, x11", False),
            "the spread in place of the offset": ("asr x10, x16, #63; bic x13, x10, x10", False),
            "the offset reloaded by a pair's load": ("asr x11, x16, #63; ldp x10, x12, [x1]; bic x13, x10, x11", False),
            "a call between": ("asr x11, x16, #63; bl 0x0; bic x13, x10, x11", False),
        }
        for name, (body, expected) in cases.items():
            with self.subTest(name):
                self.assertEqual(accepted(body), expected)
        # x86-64: GCC keeps rangeMask()'s sar, not and and; a sign spread of a 32-bit register is by 31 at most.
        cases = {
            "GCC's sar, not and and": ("mov %r15,%r11; sar $0x3f,%r11; not %r11; and %r10,%r11", True),
            "the mask's value anded with the offset, a subset of its bits": (
                "mov %r15,%r11; sar $0x3f,%r11; not %r11; and %r10,%r11; mov %r11,%rbx; and %r10,%rbx; "
                "mov %rbx,%r11", True),
            "a select on the offset's sign": ("xor %r11,%r11; test %r15,%r15; cmovns %r10,%r11", True),
            "the spread anded, not its complement": ("mov %r15,%r11; sar $0x3f,%r11; and %r10,%r11", False),
            "the offset's own spread, no bound": ("mov %r10,%r11; sar $0x3f,%r11; not %r11; and %r10,%r11", False),
            "a select on the offset's own sign": ("xor %r11,%r11; test %r10,%r10; cmovns %r10,%r11", False),
            "a 32-bit sar by 31": ("mov %r15,%r11; sar $0x1f,%r11d; and %r10,%r11", False),
            "a 32-bit sar by 63": ("mov %r15,%r11; sar $0x3f,%r11d; not %r11; and %r10,%r11", False),
            "andn": ("mov %r15,%r11; sar $0x3f,%r11; andn %r10,%r11,%r11", False),
            "another value's spread anded": ("mov 0x8(%rsi),%r12; mov %r12,%r11; sar $0x3f,%r11; and %r10,%r11", False),
            "another value's spread's complement anded": (
                "mov 0x8(%rsi),%r12; mov %r12,%r11; sar $0x3f,%r11; not %r11; and %r10,%r11", False),
            "a select on another value's sign": ("mov 0x8(%rsi),%r12; xor %r11,%r11; test %r12,%r12; "
                                                  "cmovns %r10,%r11", False),
            "a select of the offset where it is negative": ("xor %r11,%r11; test %r15,%r15; cmovs %r10,%r11", False),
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
        # A masked offset proves nothing of a pointer the trace does not know for the base: the mask bounds it by
        # the size of a memory that pointer need not be.
        code = check.parseInstructions(SELECTING)
        entry = {register: value for register, value in check.handlerEntry(check.X86).items() if value != check.BASE}
        self.assertFalse(check.traceAccesses(code, min(code), proving(), check.X86, entry).proves())
        # A trace past its budget proves nothing.
        code = check.parseInstructions(SELECTING)
        self.assertFalse(check.traceAccesses(code, min(code), proving(), entry=check.handlerEntry(check.X86),
                                             budget=1).proves())

    def test_a_trace_cut_by_its_budget_is_a_finding_never_a_proof(self):
        # The masked handler proves its row with the whole budget, and nothing once the budget cuts its trace:
        # an incomplete trace is a finding even where every access it saw was masked.
        code = check.parseInstructions(SELECTING)
        whole = check.traceAccesses(code, min(code), proving(), entry=check.handlerEntry(check.X86))
        self.assertTrue(whole.proves())
        self.assertEqual(check.problemsOf("I32Load", whole), [])
        cut = check.traceAccesses(code, min(code), proving(), entry=check.handlerEntry(check.X86), budget=1)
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
        # The items left after the offset (rcx) are the size (rdx) less it.
        left = "  a:\tmov    %rdx,%r12\n  b:\tsub    %rcx,%r12\n"
        maskedCode = left + "  e:\txor    %r14,%r14\n  f:\ttest   %r12,%r12\n  10:\tcmovns %rcx,%r14\n  14:\tmov    (%rsi,%r14,1),%eax\n  18:\tret\n"
        unmaskedCode = left + "  e:\txor    %r14,%r14\n  f:\ttest   %r12,%r12\n  10:\tcmovns %rcx,%r14\n  14:\tmov    (%rsi,%rcx,1),%eax\n  18:\tret\n"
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
        self.assertFalse(feeds(bounded("  54:\txor    %r14,%r14\n  55:\ttest   %r12,%r12\n  56:\tcmovns %r10,%r14\n  5a:\tmov    (%rcx,%r10,1),%r10d\n  5e:\tjmp    *%rax\n")))
        # Overwritten before the access, the select's value is lost.
        self.assertFalse(feeds(bounded("  54:\txor    %r14,%r14\n  55:\ttest   %r12,%r12\n  56:\tcmovns %r10,%r14\n  5a:\tmov    %rdx,%r14\n  5d:\tmov    (%rcx,%r14,1),%eax\n")))
        # Zeroed by the idiom, too.
        self.assertFalse(feeds(bounded("  54:\txor    %r10,%r10\n  55:\ttest   %r14,%r14\n  56:\tcmovs  %r10,%r14\n  5a:\txor    %r14d,%r14d\n  5d:\tmov    (%rcx,%r14,1),%eax\n")))
        # Carried through arithmetic, it still is the address; a store's address counts too.
        self.assertTrue(feeds(bounded("  54:\txor    %rbx,%rbx\n  55:\ttest   %r12,%r12\n  56:\tcmovs  %rbx,%r10\n  5a:\tadd    %rcx,%r10\n"
                              "  5d:\tmov    %eax,(%r10)\n")))
        # A lea of it, as a memset's destination is formed.
        self.assertTrue(feeds(bounded("  54:\txor    %rbx,%rbx\n  55:\ttest   %r12,%r12\n  56:\tcmovs  %rbx,%r10\n  5a:\tlea    (%rcx,%r10,1),%rdi\n  5e:\tmov    %al,(%rdi)\n")))
        # The value a store writes is no address.
        self.assertFalse(feeds(bounded("  54:\txor    %rbx,%rbx\n  55:\ttest   %r12,%r12\n  56:\tcmovs  %rbx,%r10\n  5a:\tmov    %r10,(%rsi,%rax,8)\n  5e:\tjmp    *%rax\n")))

    def test_only_a_select_on_the_sign_is_a_mask(self):
        # A choice of memory (cmove) or std::min() (cmovb) is no mask, whatever address it feeds.
        self.assertFalse(feeds(bounded("  56:\tcmove  %r10,%r14\n  5a:\tmov    (%rcx,%r14,1),%r10d\n")))
        self.assertFalse(feeds(bounded("  56:\tcmovb  %r10,%r14\n  5a:\tmov    (%rcx,%r14,1),%r10d\n")))
        self.assertTrue(feeds(bounded("  54:\txor    %r14,%r14\n  55:\ttest   %r12,%r12\n  56:\tcmovge %r10,%r14\n"
                                      "  5a:\tmov    (%rcx,%r14,1),%r10d\n")))

    def test_a_select_on_the_trap_path_proves_nothing(self):
        # The check branches to the trap, which selects; the access on the fall-through path is unmasked.
        self.assertFalse(feeds("  10:\tsub    %r10,%r11\n  13:\tjs     30 <x+0x30>\n  15:\tmov    (%rcx,%r10,1),%eax\n"
                               "  19:\tjmp    *%rax\n  2e:\txor    %rbx,%rbx\n  2f:\ttest   %r10,%r10\n  30:\tcmovs  %rbx,%r10\n  34:\tjmp    40 <trap>\n"))

    def test_the_masks_sign_spread_counts(self):
        # GCC keeps runtime::rangeMask()'s arithmetic as written: the sign spread, not a cmov.
        # The items left (rax: the size less the address, rdx) spread over the word, complemented and anded with the
        # address.
        load = "  40:\tmov    (%rsi),%rdx\n  42:\tmov    %r8,%rax\n"
        self.assertTrue(feeds(load + "  44:\tsub    %rdx,%rax\n  48:\tsar    $0x3f,%rax\n  4c:\tnot    %rax\n"
                              "  4f:\tand    %rdx,%rax\n  52:\tmov    (%rcx,%rax,1),%eax\n"))
        self.assertFalse(feeds(load + "  44:\tsub    %rdx,%rax\n  48:\tsar    $0x3e,%rax\n  4c:\tnot    %rax\n"
                               "  4f:\tand    %rdx,%rax\n  52:\tmov    (%rcx,%rax,1),%eax\n"))
        # The handler's whole trace finds it too.
        spread = {check.handlerSection(1): load + "  44:\tsub    %rdx,%rax\n  48:\tsar    $0x3f,%rax\n  4c:\tnot    %rax\n"
                                           "  4f:\tand    %rdx,%rax\n  52:\tmov    (%rcx,%rax,1),%eax\n  55:\tjmp    *%r9\n"}
        self.assertEqual(check.findings(lambda section: spread.get(section, ""), [(1, "I32Load", False)]), [])

    def test_a_spill_keeps_the_mask_and_a_call_clobbers_its_registers(self):
        spilled = ("  e:\txor    %rbx,%rbx\n  f:\ttest   %r12,%r12\n  10:\tcmovs  %rbx,%rdi\n  14:\tmov    %rdi,0x30(%rsp)\n  19:\tcall   *0x18(%rax)\n"
                   "  1c:\tmov    0x30(%rsp),%rdi\n  21:\tmov    (%rdi),%eax\n")
        self.assertTrue(feeds(bounded(spilled, "%rdi")))
        clobbered = "  e:\txor    %rbx,%rbx\n  f:\ttest   %r12,%r12\n  10:\tcmovs  %rbx,%rdi\n  14:\tcall   *0x18(%rax)\n  17:\tmov    (%rdi),%eax\n"
        self.assertFalse(feeds(bounded(clobbered, "%rdi")))

    def test_a_bulk_call_counts_its_address_arguments_and_its_count(self):
        call = "  1b:\tcall   20 <x>\n\t\t\t1c: R_X86_64_PLT32\t{}-0x4\n"
        # The destination (rdi), the count (rdx) and the source (r9) from the frame; the items left past the
        # destination's range (r12) and the source's (r13): the size, r8, less the address and the count.
        load = ("  1:\tmov    (%rsi),%rdi\n  2:\tmov    0x8(%rsi),%rdx\n  3:\tmov    0x10(%rsi),%r9\n"
                "  4:\tmov    %r8,%r12\n  5:\tsub    %rdi,%r12\n  6:\tsub    %rdx,%r12\n"
                "  7:\tmov    %r8,%r13\n  8:\tsub    %r9,%r13\n  9:\tsub    %rdx,%r13\n  e:\txor    %r11,%r11\n"
                "  f:\ttest   %r12,%r12\n")
        destination = "  10:\tcmovs  %r11,%rdi\n"
        count = "  11:\tcmovs  %r11,%rdx\n"
        # The count need not be masked again: the source's items left count it unmasked, which bounds the masked one.
        source = "  12:\ttest   %r13,%r13\n  13:\tcmovs  %r11,%r9\n  17:\tlea    (%rcx,%r9,1),%rsi\n"
        base = "  16:\tadd    %rcx,%rdi\n"
        # memset's destination and its count, both masked, prove it.
        self.assertTrue(feeds(load + destination + count + base + call.format("memset")))
        # The destination alone does not: an unmasked count writes past it.
        self.assertFalse(feeds(load + destination + base + call.format("memset")))
        # Nor the count alone.
        self.assertFalse(feeds(load + count + base + call.format("memset")))
        # memmove's source is an address too: the destination and the count leave it unmasked.
        self.assertFalse(feeds(load + destination + count + base + "  17:\tmov    %r9,%rsi\n" + call.format("memmove")))
        self.assertTrue(feeds(load + destination + count + source + base + call.format("memmove")))
        # A masked byte on one path proves nothing of a memmove on another whose count is unmasked (copySegment()
        # with its count's mask dropped: the count == 1 path copies one byte through the masked source).
        paths = bounded("  e:\txor    %r11,%r11\n  f:\ttest   %r12,%r12\n  10:\tcmovs  %r11,%rdi\n"
                        "  12:\tadd    %rcx,%rdi\n  14:\tlea    (%rdi,%r9,1),%rsi\n  18:\tcmp    $0x1,%rdx\n"
                        "  1a:\tje     30 <x>\n" + call.format("memmove") + "  20:\tret\n"
                        "  30:\tmovzbl (%rdi),%eax\n  33:\tmov    %al,(%rdi)\n  35:\tret\n", "%rdi")
        code = check.parseInstructions(paths)
        verdict = check.traceAccesses(code, min(code), proving(), check.X86, check.handlerEntry(check.X86))
        self.assertTrue(verdict.fed)
        self.assertEqual(verdict.unmasked, ["1b: memmove without every address and its count masked"])
        self.assertFalse(verdict.proves())
        # Through memory 0's base, an unmasked destination is an unmasked access.
        sections = {check.handlerSection(4): "  10:\tmov    %rcx,%rdi\n" + load.replace("(%rsi),%rdi", "(%rsi),%rax")
                    + count + call.format("memset") + "  20:\tjmp    *%rax\n"}
        problems = check.findings(lambda section: sections.get(section, ""), [(4, "MemoryFill", check.IDENTIFIED)])
        self.assertIn("MemoryFill: an access through the memory's base no sign select masks, at "
                      "1b: memset without every address and its count masked", problems)

    def test_the_runtimes_own_bulk_loops_are_proven_by_their_bodies_alone(self):
        # sharedFill()/sharedCopy()/sharedWrite() are no C library: a call with every address and its count masked,
        # which proves memset, is a finding for each where its body is not read, or not proven bounded by its count.
        # The proof memset gives on the same path must not hide it.
        call = "  1b:\tcall   20 <x>\n\t\t\t1c: R_X86_64_PLT32\t{}-0x4\n"
        load = ("  1:\tmov    (%rsi),%rdi\n  2:\tmov    0x8(%rsi),%rdx\n  4:\tmov    %r8,%r12\n"
                "  5:\tsub    %rdi,%r12\n  6:\tsub    %rdx,%r12\n  e:\txor    %r11,%r11\n  f:\ttest   %r12,%r12\n"
                "  10:\tcmovs  %r11,%rdi\n  11:\tcmovs  %r11,%rdx\n  12:\tlea    (%rdi),%rsi\n"
                "  16:\tadd    %rcx,%rdi\n")
        self.assertTrue(feeds(load + call.format("memset")))
        self.assertEqual(set(check.UNPROVEN_BULK_CALLS) & set(check.BULK_CALLS), set())
        fill = "_ZN7isoline7runtime10sharedFillEPSt4bytehm"
        for symbol in check.UNPROVEN_BULK_CALLS:
            code = check.parseInstructions(load + call.format(symbol))
            verdict = check.traceAccesses(code, min(code), proving(symbol), check.X86, check.handlerEntry(check.X86))
            self.assertEqual(verdict.unmasked,
                             [f"1b: {symbol}, not proven bounded by its count: its body is not read"])
            self.assertFalse(verdict.proves())
        # A body that is proven (BOUNDED_FILL) is a memset: the call proves the mask, and an unmasked count is a
        # finding as memset's is.
        def traced(body, text):
            sections = {f".text.{fill}": body}
            code = check.SectionCode(lambda section: sections.get(section, ""))
            instructions = check.parseInstructions(text)
            return check.traceAccesses(instructions, min(instructions), proving(), check.X86,
                                       check.handlerEntry(check.X86), bulkProof=code.bulkProof)
        self.assertTrue(traced(BOUNDED_FILL, load + call.format(fill)).proves())
        unmaskedCount = traced(BOUNDED_FILL, load.replace("  11:\tcmovs  %r11,%rdx\n", "") + call.format(fill))
        self.assertEqual(unmaskedCount.unmasked, [f"1b: {fill} without every address and its count masked"])
        # One more pointer dereferenced is no such body.
        verdict = traced(BOUNDED_FILL.replace("  b:\tinc", "  a:\tmov    %sil,(%rcx)\n  b:\tinc"),
                         load + call.format(fill))
        self.assertFalse(verdict.proves())
        self.assertEqual(verdict.unmasked, [f"1b: {fill}, not proven bounded by its count: a: mov %sil, (%rcx): "
                                            "not an address argument and an index its count bounds"])

    def test_the_base_itself_is_where_the_masks_own_zero_accesses(self):
        # GCC's call_indirect: on the empty std::optional's path the masked index is a constant 0, scaled to bytes and
        # added to the table's base, which leaves the base itself: the address the mask's own zero accesses.
        masked = SELECTING.replace("  5e:\tjmp    *%rax\n", "")
        zero = "  60:\txor    %eax,%eax\n  62:\tshl    $0x4,%rax\n  66:\tadd    %rax,%rcx\n"
        access = "  69:\tcmpb   $0x0,(%rcx)\n  6c:\tmov    0xc(%rcx),%esi\n  6f:\tjmp    *%rdx\n"
        self.assertTrue(feeds(masked + zero + access))
        # Any other constant, or one not known, offsets it past the mask's zero.
        self.assertFalse(feeds(masked + zero.replace("xor    %eax,%eax", "mov    $0x1,%eax") + access))
        self.assertFalse(feeds(masked + "  60:\tadd    $0x4,%rcx\n" + access))
        # As does a join of the base with an offset of it, or an index the trace does not know to be 0.
        self.assertFalse(feeds(masked + "  60:\ttest   %rax,%rax\n  61:\tje     69 <x>\n  63:\tadd    $0x4,%rcx\n"
                               + access))
        self.assertFalse(feeds(masked + "  60:\tmov    0x8(%rsi),%rax\n  62:\tshl    $0x4,%rax\n"
                               "  66:\tadd    %rax,%rcx\n" + access))

    def test_a_bounded_body_steps_an_index_from_0_below_its_count(self):
        def proof(text, isa=check.X86, positions=(0,), count=2):
            instructions = check.parseInstructions(text, isa)
            return check.boundedBody(check.Place((None, ".text.f"), instructions, min(instructions)), isa,
                                     positions, count)
        self.assertIsNone(proof(BOUNDED_FILL))
        # Its AArch64 twin: cbz of the count, a strb at the destination plus the index.
        self.assertIsNone(proof("  0:\tcbz\tx2, 18\n  4:\tmov\tx9, xzr\n  8:\tstrb\tw1, [x0, x9]\n"
                                "  c:\tadd\tx9, x9, #0x1\n  10:\tcmp\tx9, x2\n  14:\tb.ne\t8\n  18:\tret\n",
                                check.AArch64))
        # A copy reads its source through its own argument and the same index.
        self.assertIsNone(proof(BOUNDED_FILL.replace("  7:\tmov    %sil,(%rdi,%rax,1)\n",
                                                     "  7:\tmovzbl (%rsi,%rax,1),%ecx\n  8:\tmov    %cl,(%rdi,%rax,1)\n"),
                                positions=(0, 1)))
        # Not where the count is not known above 0 at the first access: a count of 0 writes a byte.
        self.assertEqual(proof(BOUNDED_FILL.replace("  0:\ttest   %rdx,%rdx\n  3:\tje     20 <x>\n", "")),
                         "7: mov %sil, (%rdi,%rax,1): not an address argument and an index its count bounds")
        # Nor where a step of 2 is compared unequal to the count: an odd count is stepped past.
        self.assertIsNotNone(proof(BOUNDED_FILL.replace("  b:\tinc    %rax\n", "  b:\tadd    $0x2,%rax\n")))
        # Nor where a loaded value forms the address.
        self.assertIsNotNone(proof(BOUNDED_FILL.replace(
            "  7:\tmov    %sil,(%rdi,%rax,1)\n",
            "  7:\tmovzbl (%rdi,%rax,1),%ecx\n  8:\tmov    %sil,(%rdi,%rcx,1)\n")))
        # Nor where an argument that is no address does (the fill's value, rsi), or a write moves the destination.
        self.assertIsNotNone(proof(BOUNDED_FILL.replace("(%rdi,%rax,1)", "(%rsi,%rax,1)")))
        self.assertIsNotNone(proof(BOUNDED_FILL.replace("  b:\tinc    %rax\n", "  b:\tinc    %rax\n  c:\tinc    %rdi\n")))
        # Nor where an index is compared in 32 bits, or the count is.
        self.assertIsNotNone(proof(BOUNDED_FILL.replace("cmp    %rax,%rdx", "cmp    %eax,%edx")))
        # Nor where it calls anything, or jumps out of its code.
        self.assertEqual(proof(BOUNDED_FILL.replace("  20:\tret\n", "  20:\tcall   30 <x>\n  25:\tret\n")),
                         "20: call 30 <x>: a call")
        self.assertEqual(proof(BOUNDED_FILL.replace("je     20 <x>", "je     40 <x>")), "40: a branch out of its code")

    def test_an_access_call_proves_its_row_by_its_address_argument(self):
        call = "  1b:\tcall   20 <x>\n\t\t\t1c: R_X86_64_PLT32\t{}-0x4\n  20:\tjmp    *%rax\n"
        execute = "_ZN7isoline7runtime19executeAtomicAccessERKNS_6binary15AtomicAccessRowERKNS0_12AtomicMemoryEmRKSt5arrayImLm3EE"
        wait = "_ZNK7isoline7runtime5Store10atomicWaitERKNS0_18SharedLinearMemoryEmNS0_13ExpectedValueEl"
        notify = "_ZN7isoline7runtime11WaiterTable6notifyEmj"
        # The access's effective address (the third argument, rdx), masked, proves the row.
        select = "  e:\txor    %r11,%r11\n  f:\ttest   %r12,%r12\n  10:\tcmovs  %r11,{}\n"
        self.assertTrue(feeds(bounded(select.format("%rdx") + call.format(execute), "%rdx")))
        # Masked into another argument, it does not: the access reads at the unmasked address, a guest's too.
        unmasked = "  0:\tmov    0x8(%rsi),%rdx\n" + bounded(select.format("%rsi") + call.format(execute), "%rsi")
        code = check.parseInstructions(unmasked)
        verdict = check.traceAccesses(code, min(code), proving(), check.X86, check.handlerEntry(check.X86))
        self.assertEqual(verdict.unmasked, [f"1b: {execute} at an unmasked address"])
        self.assertFalse(verdict.proves())
        # A wait's result is returned in memory: its address is the fourth argument on x86-64 (rcx), past the
        # result's pointer.
        self.assertTrue(feeds(bounded(select.format("%rcx") + call.format(wait), "%rcx")))
        self.assertFalse(feeds("  0:\tmov    0x8(%rsi),%rcx\n" + bounded(select.format("%rdx") + call.format(wait), "%rdx")))
        # A notify's is the second, past the table (rsi).
        self.assertTrue(feeds(bounded(select.format("%rsi") + call.format(notify), "%rsi")))
        # On AArch64 the result's pointer is x8: a wait's address is the third argument (x2).
        self.assertEqual(check.accessCall(wait, check.AArch64), "x2")
        self.assertEqual(check.accessCall(wait, check.X86), "rcx")
        self.assertIsNone(check.accessCall("_ZN7isoline7runtime5Store6memoryEm", check.X86))
        # AArch64's outline atomics: a read-modify-write's address is x1, a compare-exchange's x2.
        # The guest's address (x28) from the frame, zero where the items left after it (x9) are negative, onto the
        # base (x3).
        outline = ("  c0:\tldr\tx28, [x1]\n  c4:\tsub\tx9, x4, x28\n  c8:\tcmp\tx9, #0\n"
                   "  cc:\tcsel\tx8, xzr, x28, mi\n  d0:\tadd\t{}, x3, x8\n  d4:\tbl\t0xd4 <x>\n"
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

    def test_a_callee_accesses_through_its_masked_arguments(self):
        # GCC 14 leaves storeLittleEndian() out of line: the masked address is its first argument.
        store = (".text._ZN7isoline11interpreter17storeLittleEndianIjEEvPSt4bytej")
        caller = ("  08:\tmov    (%rsi),%r10\n  0a:\tmov    %r8,%rdi\n"
                  "  0c:\tsub    %r10,%rdi\n  10:\tsar    $0x3f,%rdi\n  14:\tnot    %rdi\n  17:\tand    %r10,%rdi\n  1a:\tadd    %rcx,%rdi\n"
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

    def test_a_callees_stack_arguments_are_its_callers_slots(self):
        # copySegment() takes its target span on the stack: the caller stores the masked address (rdi) to (%rsp) and
        # calls; past the return address and its own push, the callee finds it at 0x10(%rsp), or through a register
        # holding that stack address, and accesses through it.
        callee = ".text._ZN7isoline7runtime11copySegmentEv"
        caller = ("  08:\tmov    (%rsi),%r10\n  0a:\tmov    %r8,%rdi\n"
                  "  0c:\tsub    %r10,%rdi\n  10:\tsar    $0x3f,%rdi\n  14:\tnot    %rdi\n  17:\tand    %r10,%rdi\n"
                  "  1a:\tmov    %rdi,(%rsp)\n  1d:\tmov    $0x0,%edi\n"
                  "  1e:\tcall   22 <x>\n\t\t\t1f: R_X86_64_PLT32\t_ZN7isoline7runtime11copySegmentEv-0x4\n"
                  "  22:\tjmp    *%rax\n")
        def problems(body, call=caller):
            sections = {check.handlerSection(1): call, callee: "   0:\tpush   %rbx\n" + body + "  20:\tret\n"}
            return check.findings(lambda section: sections.get(section, ""), [(1, "I32Load", False)])
        self.assertEqual(problems("   1:\tmov    0x10(%rsp),%rax\n   6:\tmov    (%rcx,%rax,1),%eax\n"), [])
        self.assertEqual(problems("   1:\tlea    0x10(%rsp),%rdx\n   5:\tmov    (%rdx),%rax\n"
                                  "   8:\tmov    (%rcx,%rax,1),%eax\n"), [])
        # A tail call pushes no return address: the argument is one word nearer.
        self.assertEqual(problems("   1:\tmov    0x8(%rsp),%rax\n   6:\tmov    (%rcx,%rax,1),%eax\n",
                                  caller.replace("call   22 <x>", "jmp    22 <x>")), [])
        # The word below it, the return address, is no mask.
        self.assertIn("I32Load: an access through the memory's base no sign select masks, at 6: mov (%rcx,%rax,1), %eax",
                      problems("   1:\tmov    0x8(%rsp),%rax\n   6:\tmov    (%rcx,%rax,1),%eax\n"))

    def test_a_callee_keeps_what_counts_its_arguments_in_elements(self):
        # TableInit's copySegment() is handed the table's size in elements and masks the destination with it: the
        # pseudo-sites that say so ("scale", "in") and ORED survive the renaming of the guest's sites.
        site = (("handler", None), 0x10, "r9")
        other = (("handler", None), 0x14, "r8")
        # The guest's value at site is the first argument the callee names; other is no argument's and drops.
        arguments = check.calleeArguments({
            "rdx": ("guest", site),
            "rdi": ("masked", site, frozenset({site, ("in", 4, site), ("scale", 4), ("in", 4, other)})),
            "rsi": ("left", frozenset({("scale", 4), check.ORED}))})
        renamed = ("argument", 0)
        self.assertEqual(arguments["rdi"], ("masked", renamed, frozenset({renamed, ("in", 4, renamed), ("scale", 4)})))
        self.assertEqual(arguments["rsi"], ("left", frozenset({("scale", 4), check.ORED})))

    def test_a_callee_of_a_shared_row_is_traced_under_its_rule(self):
        # The shared row's handler masks its own access, then hands the loaded base (x9) and the guest's offset (x10) to
        # a helper: the helper's access, unmasked, is the row's, as it would be inline.
        helper = ".text._ZN7isoline6helperEv"
        handler = AARCH64_LOADED + ("  2c:\tmov\tx0, x9\n  30:\tmov\tx1, x10\n  34:\tbl\t0x34 <x>\n"
                                    "\t\t\t34: R_AARCH64_CALL26\t_ZN7isoline6helperEv\n  38:\tret\n")
        sections = {check.handlerSection(1): handler, helper: "   0:\tldr\tw0, [x0, x1]\n   4:\tret\n"}
        self.assertEqual(check.findings(lambda section: sections.get(section, ""), [(1, "SharedXchg32", True)],
                                        check.AArch64),
                         unmasked("0: ldr w0, [x0, x1]"))
        # A helper that accesses nothing proves nothing against the row.
        sections[helper] = "   0:\tret\n"
        self.assertEqual(check.findings(lambda section: sections.get(section, ""), [(1, "SharedXchg32", True)],
                                        check.AArch64), [])

    def test_an_aarch64_instruction_not_known_to_keep_the_flags_leaves_them_unknown(self):
        # The select's flags are set by the comparison of the bytes left (x12) and kept by the moves; an instruction
        # the check does not know may have set them from anything.
        sign = "  38:\tsub\tx12, x4, x9\n  3c:\tcmp\tx12, #0\n"
        access = "  44:\tcsel\tx10, x9, xzr, ge\n  48:\tldr\tw11, [x3, x10]\n  4c:\tbr\tx6\n"
        self.assertTrue(feeds(sign + "  40:\tmov\tx13, x5\n" + access, check.AArch64))
        self.assertFalse(feeds(sign + "  40:\tsomething\tx13, x5\n" + access, check.AArch64))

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
        # there back into .text. Both are followed with every register's value, and the unmasked access the handler
        # reaches only through the two of them is reported.
        handler = ("  40:\tcmp    %r8,%rdx\n  43:\tjb     49 <x>\n\t\t\t45: R_X86_64_PC32\t.text.unlikely+0x10\n"
                   + SELECTING)
        cold = "  14:\tjmp    19 <x.cold+0x5>\n\t\t\t15: R_X86_64_PC32\t.text+0x3b1d\n"
        hot = "3b21:\tmov    (%rcx,%rdx,1),%r11d\n3b25:\tjmp    *%rax\n"
        sections = {check.handlerSection(1): handler, ".text.unlikely": cold, ".text": hot}
        self.assertEqual(check.findings(lambda section: sections.get(section, ""), [(1, "I32Load", False)]),
                         ["I32Load: an access through the memory's base no sign select masks, at "
                          "3b21: mov (%rcx,%rdx,1), %r11d"])
        # The mask crosses the edges too: a select in the hot part masks the access in the cold one.
        sections[check.handlerSection(1)] = bounded(
            "  4e:\txor    %rdx,%rdx\n  4f:\ttest   %r12,%r12\n  50:\tcmovns %r10,%rdx\n  54:\tjmp    59 <x>\n"
            "\t\t\t55: R_X86_64_PC32\t.text.unlikely+0x10\n")
        self.assertEqual(check.findings(lambda section: sections.get(section, ""), [(1, "I32Load", False)]), [])
        # A conditional branch by relocation goes there and on to the next instruction: neither is skipped.
        sections[check.handlerSection(1)] = bounded(
            "  4e:\txor    %rdx,%rdx\n  4f:\ttest   %r12,%r12\n  50:\tcmovns %r10,%rdx\n  54:\tjb     59 <x>\n"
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
        handler = bounded("  4e:\txor    %rdx,%rdx\n  4f:\ttest   %r12,%r12\n  50:\tcmovns %r10,%rdx\n  54:\tjne    59 <x>\n"
                          "\t\t\t55: R_X86_64_PLT32\t_ZN7isoline11interpreter11callThroughEv-0x4\n"
                          "  59:\tmov    (%rcx,%rdx,1),%r11d\n  5d:\tret\n")
        sections = {check.handlerSection(1): handler, through: "   0:\tmov    (%rcx,%rdx,1),%r11d\n   4:\tret\n"}
        self.assertEqual(check.findings(lambda section: sections.get(section, ""), [(1, "I32Load", False)]), [])
        sections[through] = "   0:\tmov    (%rcx,%rsi,1),%r11d\n   4:\tret\n"
        self.assertEqual(check.findings(lambda section: sections.get(section, ""), [(1, "I32Load", False)]),
                         ["I32Load: an access through the memory's base no sign select masks, at "
                          "0: mov (%rcx,%rsi,1), %r11d"])

    def test_a_call_the_assembler_names_by_its_section_is_traced(self):
        # A call of a local isoline function (a .part clone) is relocated against its section: traced as a callee,
        # where the section's label names an isoline function; another's (the C++ library's) is not.
        # The base is kept past the call in a register it saves (r13).
        caller = bounded("  4f:\tmov    %rcx,%r13\n  50:\tmov    %rcx,%rdi\n  53:\tcall   58 <x>\n\t\t\t54: R_X86_64_PLT32\t.text+0x1c\n"
                  "  56:\txor    %rdx,%rdx\n  57:\ttest   %r12,%r12\n  58:\tcmovns %rbx,%rdx\n  5c:\tmov    (%r13,%rdx,1),%r11d\n  60:\tret\n", "%rbx")
        local = ("0000000000000020 <_ZN7isoline7runtime5Store6memoryEj.part.0>:\n"
                 "  20:\tadd    $0x10,%rdi\n  21:\tmov    (%rdi),%eax\n  22:\tret\n")
        sections = {check.handlerSection(1): caller, ".text": local}
        self.assertEqual(check.findings(lambda section: sections.get(section, ""), [(1, "I32Load", False)]),
                         ["I32Load: an access through the memory's base no sign select masks, at 21: mov (%rdi), %eax"])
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
                "  10:\tmov    (%rsi),%r10\n  11:\tmov    %r8,%r12\n  12:\tsub    %r10,%r12\n"
                "  13:\txor    %rdx,%rdx\n  14:\ttest   %r12,%r12\n  15:\tcmovns %r10,%rdx\n  16:\tjmp    1b <f+0xb>\n"
                "\t\t\t17: R_X86_64_PC32\t.text.unlikely\n"),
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
        verdict = check.placeVerdict(code, place, entry=check.handlerEntry(check.X86))
        self.assertTrue(verdict.proves())

    def test_a_callee_clobbers_what_its_own_code_names_and_everything_it_cannot_see(self):
        # -fipa-ra: GCC keeps a caller's value in a register its callee is seen not to write. The lint reads that from
        # the callee's code in the same object; whatever it cannot see whole clobbers every caller-saved register.
        def disassembly(body):
            return f"\nobject:     file format elf64-x86-64\n\nDisassembly of section x:\n\n0000000000000000 <f>:\n{body}"
        def clobbers(body, symbolTable=None):
            outputs = {
                ("-h", "a.o"): "  0 .text  1\n",
                ("-t", "a.o"): symbolTable or "0000000000000010 g     F .text\t0000000000000010 _ZN7isoline1gEv\n",
                ("-dr", "--no-show-raw-insn", "-j", ".text", "a.o"): disassembly(body),
            }
            code = check.ObjectCode(lambda *command: outputs.get(command, ""), ["a.o"], "a.o")
            return code.clobbers(("a.o", ".text"), "_ZN7isoline1gEv")
        everything = frozenset(check.X86.CLOBBERED)
        # Its own writes, by any name of the register (eax is rax), and its address registers: nothing else.
        self.assertEqual(clobbers("  10:\tmov    $0x1,%eax\n  14:\tmov    (%rdi),%rcx\n  18:\tret\n"),
                         {"rax", "rcx", "rdi"} & everything)
        # What it writes without naming (IMPLICIT_WRITES), as rep movsb writes rcx, rsi and rdi.
        self.assertTrue({"rcx", "rsi", "rdi"} <= clobbers("  10:\trep movsb (%rsi),(%rdi)\n  12:\tret\n"))
        # A call to a function of another object, an indirect call or jump, a jump past its own range, a symbol
        # no object defines: every register.
        self.assertEqual(clobbers("  10:\tcall   15 <f+0x5>\n\t\t\t11: R_X86_64_PLT32\tmemset-0x4\n"
                                  "  15:\tret\n"), everything)
        self.assertEqual(clobbers("  10:\tcall   *%rax\n  12:\tret\n"), everything)
        self.assertEqual(clobbers("  10:\tjmp    *%rax\n"), everything)
        self.assertEqual(clobbers("  10:\tjmp    40 <f+0x30>\n"), everything)
        self.assertEqual(clobbers("  10:\tret\n", symbolTable="\n"), everything)

    def test_a_layout_probe_that_loads_elsewhere_is_a_finding(self):
        # The probes pin the tables' offsets on each target: one that loads where its table says passes, one that
        # loads elsewhere, or a probe that is missing, is a finding.
        def findings(isa, bodies):
            class Code:
                def function(self, name):
                    body = bodies.get(name[len(".text."):])
                    if body is None:
                        return None
                    instructions = check.parseInstructions(body, isa)
                    return check.Place((None, name), instructions, min(instructions), name)
            return check.layoutFindings(Code(), isa)
        x86 = {"isolineSpectreProbeSharedBase": "  0:\tmov    0x60(%rdi),%rax\n  4:\tret\n",
               "isolineSpectreProbeSharedLength": "  0:\tmov    0x90(%rdi),%rax\n  7:\tret\n",
               "isolineSpectreProbeMemoryShared": "  0:\tmov    0x40(%rdi),%rax\n  4:\tret\n",
               "isolineSpectreProbeUnsharedBytes": ("  0:\tmov    0x28(%rdi),%rdi\n  4:\tmov    (%rdi),%rax\n"
                                                    "  7:\tjmp    *0x10(%rax)\n"),
               "isolineSpectreProbeTableBegin": "  0:\tmov    0x30(%rdi),%rax\n  4:\tret\n",
               "isolineSpectreProbeTableEnd": "  0:\tmov    0x38(%rdi),%rax\n  4:\tret\n"}
        self.assertEqual(findings(check.X86, x86), [])
        moved = dict(x86, isolineSpectreProbeSharedLength="  0:\tmov    0x98(%rdi),%rax\n  7:\tret\n")
        self.assertEqual(findings(check.X86, moved), [
            "isolineSpectreProbeSharedLength: loads at ['0x98'], where the tables name ['0x90'] on x86-64: the layout "
            "moved"])
        slot = dict(x86, isolineSpectreProbeUnsharedBytes=x86["isolineSpectreProbeUnsharedBytes"].replace("0x10(", "0x18("))
        self.assertEqual(len(findings(check.X86, slot)), 1)
        missing = {name: body for name, body in x86.items() if name != "isolineSpectreProbeTableEnd"}
        self.assertEqual(findings(check.X86, missing),
                         ["isolineSpectreProbeTableEnd: no layout probe among the objects (SpectreLayoutProbes.cpp)"])
        # AArch64's length is past a 48-byte mutex: x86-64's offset there is the finding.
        arm = {"isolineSpectreProbeSharedBase": "  0:\tldr\tx0, [x0, #0x60]\n  4:\tret\n",
               "isolineSpectreProbeSharedLength": "  0:\tldr\tx0, [x0, #0x98]\n  4:\tret\n",
               "isolineSpectreProbeMemoryShared": "  0:\tldr\tx0, [x0, #0x40]\n  4:\tret\n",
               "isolineSpectreProbeUnsharedBytes": ("  0:\tldr\tx0, [x0, #0x28]\n  4:\tldr\tx8, [x0]\n"
                                                    "  8:\tldr\tx1, [x8, #0x10]\n  c:\tbr\tx1\n"),
               "isolineSpectreProbeTableBegin": "  0:\tldr\tx0, [x0, #0x30]\n  4:\tret\n",
               "isolineSpectreProbeTableEnd": "  0:\tldr\tx0, [x0, #0x38]\n  4:\tret\n"}
        self.assertEqual(findings(check.AArch64, arm), [])
        self.assertEqual(len(findings(check.AArch64, dict(
            arm, isolineSpectreProbeSharedLength="  0:\tldr\tx0, [x0, #0x90]\n  4:\tret\n"))), 1)

    def test_a_function_whose_address_the_trace_takes_counts(self):
        # GCC's switch hands runOutOfLine<Id>() to the runStep() it jumps to.
        code = ("  10:\tmov    $0x0,%esi\n\t\t\t11: R_X86_64_32\t_ZN7isoline11interpreter12runOutOfLineIEEv\n"
                "  15:\tjmp    *%rax\n")
        self.assertTrue(feeds(code, callee=proving("_ZN7isoline11interpreter12runOutOfLineIEEv")))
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
        self.assertTrue(feeds("  7c:\tsub\tx10, x4, x9\n  80:\tbic\tx2, x9, x10, asr #63\n  84:\tadd\tx0, x3, x2\n"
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
            "      10:      \tmovq\t(%rsi), %r10\n      13:      \tmovq\t%r8, %r12\n      16:      \tsubq\t%r10, %r12\n"
            "      19:      \tjs\t0x2e <x+0x2e>\n      1b:      \tjmp\t*%rax\n"
            "      2e:      \txorq\t%rbx, %rbx\n      2f:      \ttestq\t%r12, %r12\n      30:      \tcmovsq\t%rbx, %r10\n      34:      \tmovl\t(%rcx,%r10), %eax\n"
            "      37:      \tcallq\t0x3c <x>\n\t\t0000000000000038:  R_X86_64_PLT32\tmemset-0x4\n")
        self.assertEqual(code[0x37].relocations, ["memset-0x4"])
        self.assertTrue(proves(code, 0x10))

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
            "  8:\tmov    (%rsi),%r10\n  9:\tmov    %r8,%r12\n  a:\tsub    %r10,%r12\n"
            "  10:\tcmp    %r8,%rbx\n  13:\tja     2e <x+0x2e>\n  15:\tjmp    *%rax\n"
            "  2e:\txor    %r14,%r14\n  2f:\ttest   %r12,%r12\n  30:\tcmovns %r10,%r14\n  34:\tmov    (%rcx,%r14,1),%eax\n  38:\tjmp    *%rcx\n"
            "  40:\tmov    (%rcx,%r14,1),%eax\n  44:\tjmp    *%rax\n")
        self.assertTrue(proves(code, 0x8))
        # The code past an indirect jump is the next operation's: a trace stops there.
        self.assertFalse(proves(code, 0x40))
        self.assertFalse(proves(code, 0x15))

    def test_a_loop_trace_counts_a_callees_proof(self):
        code = check.parseInstructions(
            "  10:\tcall   15 <x>\n\t\t\t11: R_X86_64_PLT32\t_ZN7isoline11interpreter3fooEv-0x4\n"
            "  15:\tjmp    *%rax\n")
        self.assertTrue(proves(code, 0x10, proving("_ZN7isoline11interpreter3fooEv")))
        self.assertFalse(proves(code, 0x10))

    def test_a_loop_row_without_a_select_is_refused(self):
        # The loop's prologue reads its State (rdi): the base, the size and the frame; then it dispatches.
        table = "".join(f"{offset * 8:016x} R_X86_64_64       .text+0x{entry:x}\n" for offset, entry in enumerate((0x40, 0x8, 0x40)))
        text = ("  0:\tmov    0x18(%rdi),%rcx\n  4:\tmov    0x20(%rdi),%r8\n  5:\tmov    0x8(%rdi),%rsi\n  6:\tjmp    *%rdx\n"
                "  8:\tmov    (%rsi),%r10\n  9:\tmov    %r8,%r12\n  a:\tsub    %r10,%r12\n"
                "  e:\txor    %r14,%r14\n  f:\ttest   %r12,%r12\n  10:\tcmovns %r10,%r14\n  14:\tmov    (%rcx,%r14,1),%eax\n  18:\tjmp    *%rcx\n"
                "  40:\tadd    $0x4,%rcx\n  41:\tmov    (%rcx),%eax\n  44:\tjmp    *%rax\n")
        problems = check.loopFindings("switch", lambda section: text if section == ".text" else "", lambda: [table],
                                      [(1, "I32Load", False), (2, "I32Store", False)], 3)
        self.assertEqual(problems,
                         ["switch I32Store: no sign select feeds an access: the Spectre mask was folded or lost",
                          "switch I32Store: an access through the memory's base no sign select masks, at "
                          "41: mov (%rcx), %eax"])
        self.assertEqual(check.loopFindings("switch", lambda section: "", lambda: [""], [(1, "I32Load", False)], 3),
                         ["switch: no table of 3 operation entries in the object"])

    def test_a_callee_writes_only_what_it_is_known_to_of_the_callers_stack(self):
        # A mask spilled to a slot, reloaded past a call that is handed stack addresses, and the access through it:
        # the spill survives the call only where nothing the callee may write reaches its bytes.
        def proven(slot, setup, callee):
            text = bounded("  5:\tmov    %rcx,%rbx\n  e:\txor    %r11,%r11\n  f:\ttest   %r12,%r12\n"
                           f"  10:\tcmovns %r10,%r11\n  14:\tmov    %r11,{slot}(%rsp)\n" + setup
                           + f"  30:\tcall   35 <x>\n\t\t\t31: R_X86_64_PLT32\t{callee}-0x4\n"
                           f"  35:\tmov    {slot}(%rsp),%rax\n  3a:\tmov    (%rbx,%rax,1),%eax\n  3d:\tret\n")
            code = check.parseInstructions(text)
            return check.traceAccesses(code, min(code), proving(), check.X86, check.handlerEntry(check.X86)).proves()
        # PollGate::pollApart(PollSite, uint64_t&): its result (0x20 bytes, rdi) and the countdown (8 bytes, rcx).
        poll = "_ZN7isoline7runtime8PollGate9pollApartENS0_8PollSiteERm"
        handed = "  20:\tlea    0x60(%rsp),%rdi\n  25:\tlea    {}(%rsp),%rcx\n"
        self.assertTrue(proven("0x40", handed.format("0x38"), poll))
        self.assertFalse(proven("0x40", handed.format("0x3c"), poll))
        self.assertFalse(proven("0x60", handed.format("0x38"), poll))
        # A callee no row names may write everything past what it is handed.
        self.assertFalse(proven("0x40", handed.format("0x38"), "_ZN7isoline7runtime5otherEv"))
        self.assertTrue(proven("0x10", handed.format("0x38"), "_ZN7isoline7runtime5otherEv"))
        # So it may past a stack address it reaches in a slot it may write, or one stored where no slot is.
        held = "  18:\tlea    0x8(%rsp),%rax\n  1c:\tmov    %rax,0x48(%rsp)\n"
        self.assertFalse(proven("0x10", held + handed.format("0x38"), "_ZN7isoline7runtime5otherEv"))
        self.assertTrue(proven("0x10", held + handed.format("0x38"), poll))
        escaped = "  18:\tlea    0x8(%rsp),%rax\n  1c:\tmov    %rax,(%r14)\n"
        self.assertFalse(proven("0x10", escaped + handed.format("0x38"), poll))
        # bulkOperation()'s poll writes the countdown its closure's second capture names (0x28: 0x40), no more.
        lambda_ = ("_ZZN7isoline11interpreter13bulkOperationILNS0_11OperationIdE212EEENS0_4FlowERNS0_5StateEE"
                   "NKUlvE_clEv")
        closure = ("  18:\tlea    0x40(%rsp),%rax\n  1c:\tmov    %rax,0x28(%rsp)\n  20:\tlea    0x60(%rsp),%rdi\n"
                   "  25:\tlea    0x20(%rsp),%rsi\n")
        self.assertTrue(proven("0x50", closure, lambda_))
        self.assertFalse(proven("0x40", closure, lambda_))
        self.assertFalse(proven("0x60", closure, lambda_))

    def test_a_store_into_the_stack_writes_over_the_slots_it_overlaps(self):
        def proven(store):
            text = bounded("  5:\tmov    %rcx,%rbx\n  e:\txor    %r11,%r11\n  f:\ttest   %r12,%r12\n"
                           "  10:\tcmovns %r10,%r11\n  14:\tmov    %r11,0x40(%rsp)\n" + store
                           + "  35:\tmov    0x40(%rsp),%rax\n  3a:\tmov    (%rbx,%rax,1),%eax\n  3d:\tret\n")
            code = check.parseInstructions(text)
            return check.traceAccesses(code, min(code), proving(), check.X86, check.handlerEntry(check.X86)).proves()
        self.assertFalse(proven("  20:\tmovl   $0x5,0x44(%rsp)\n"))
        self.assertFalse(proven("  20:\tmov    %r9,0x3c(%rsp)\n"))
        self.assertFalse(proven("  20:\tmovaps %xmm0,0x38(%rsp)\n"))
        self.assertTrue(proven("  20:\tmov    %r9,0x38(%rsp)\n"))
        self.assertTrue(proven("  20:\tmov    %r9d,0x48(%rsp)\n"))
        self.assertTrue(proven("  20:\tmovaps %xmm0,0x30(%rsp)\n"))

    def test_an_aarch64_spill_is_kept_by_its_offset_and_lost_to_what_overlaps_it(self):
        isa = check.AArch64
        # The mask (x2) spilled to [sp, #64], reloaded into x11 after @p between, and accessed through the base (x3).
        def proven(between, spill="  78:\tstr\tx2, [sp, #64]\n", reload="  90:\tldr\tx11, [sp, #64]\n"):
            text = ("  68:\tsub\tx10, x4, x9\n  6c:\tasr\tx10, x10, #63\n  70:\tmvn\tx10, x10\n"
                    "  74:\tand\tx2, x10, x9\n" + spill + between + reload + "  94:\tldr\tw8, [x3, x11]\n"
                    "  98:\tret\n")
            return feeds(text, isa)
        self.assertTrue(proven(""))
        self.assertTrue(proven("", reload="  90:\tldur\tx11, [sp, #64]\n"))
        # A pair's store keeps each register in its own slot, and a pair's load reads each from its own.
        self.assertTrue(proven("", spill="  78:\tstp\tx9, x2, [sp, #56]\n"))
        self.assertFalse(proven("", spill="  78:\tstp\tx2, x9, [sp, #56]\n"))
        self.assertTrue(proven("", reload="  90:\tldp\tx12, x11, [sp, #56]\n"))
        self.assertFalse(proven("", reload="  90:\tldp\tx11, x12, [sp, #56]\n"))
        # A store that overlaps the slot's bytes writes over it, by its width; one past them does not.
        self.assertFalse(proven("  80:\tstr\tw9, [sp, #68]\n"))
        self.assertFalse(proven("  80:\tstp\tx9, x9, [sp, #56]\n"))
        self.assertFalse(proven("  80:\tstr\tq0, [sp, #56]\n"))
        self.assertFalse(proven("  80:\tstrb\tw9, [sp, #71]\n"))
        self.assertTrue(proven("  80:\tstr\tx9, [sp, #72]\n"))
        self.assertTrue(proven("  80:\tstr\tw9, [sp, #60]\n"))
        # Through a register that holds a stack address, a store is to the slot it names.
        self.assertFalse(proven("  7c:\tadd\tx5, sp, #32\n  80:\tstr\tx9, [x5, #32]\n"))
        self.assertTrue(proven("  7c:\tadd\tx5, sp, #32\n  80:\tstr\tx9, [x5, #40]\n"))
        # Through the frame pointer, which holds the stack pointer plus 16, the same slot.
        self.assertTrue(proven("", spill="  78:\tadd\tx29, sp, #16\n  7a:\tstur\tx2, [x29, #48]\n"))
        self.assertFalse(proven("", spill="  78:\tadd\tx29, sp, #16\n  7a:\tstur\tx2, [x29, #40]\n"))
        # Once the stack pointer moves by a constant, each slot is named by its offset from where it points now; by
        # what is not known, none is.
        self.assertTrue(proven("  80:\tsub\tsp, sp, #16\n  84:\tadd\tsp, sp, #16\n"))
        self.assertTrue(proven("  80:\tstp\tx29, x30, [sp, #-16]!\n  84:\tldp\tx29, x30, [sp], #16\n"))
        self.assertTrue(proven("  80:\tsub\tsp, sp, #16\n", reload="  90:\tldr\tx11, [sp, #80]\n"))
        self.assertFalse(proven("  80:\tsub\tsp, sp, #16\n"))
        self.assertFalse(proven("  80:\tmov\tsp, x9\n", reload="  90:\tldr\tx11, [sp, #64]\n"))
        # A pre-indexed store into the slot the move allocates writes over what the spill left there.
        self.assertFalse(proven("  80:\tstp\tx9, x9, [sp, #-16]!\n", reload="  90:\tldr\tx11, [sp, #72]\n"))

    def test_a_move_of_the_stack_pointer_moves_the_slots(self):
        # The mask (r14) spilled to (%rsp), reloaded into r9 after @p between from @p reload, and accessed with it.
        def proven(between, reload="(%rsp)"):
            text = (SELECTING.replace("  5a:\tmov    (%rcx,%r14,1),%r10d\n  5e:\tjmp    *%rax\n", "")
                    + "  60:\tmov    %r14,(%rsp)\n" + between + f"  65:\tmov    {reload},%r9\n"
                    "  69:\tmov    (%rcx,%r9,1),%eax\n  6d:\tjmp    *%rax\n")
            return feeds(text)
        self.assertTrue(proven(""))
        # A push stores below the spill and moves it one word up: what it stores is no mask. A pop moves it back.
        self.assertFalse(proven("  64:\tpush   %rbx\n"))
        self.assertTrue(proven("  64:\tpush   %rbx\n", "0x8(%rsp)"))
        self.assertTrue(proven("  63:\tpush   %rbx\n  64:\tpop    %rbx\n"))
        # Pushed past STACK_SPAN, a slot is none.
        last = check.slotKey(check.STACK_SPAN - 8)
        self.assertEqual(check.movedStack({last: check.POINTER, "rax": ("frameAt", 0)}, -8, {}),
                         {"rax": ("frameAt", 8)})
        self.assertEqual(check.movedStack({last: check.POINTER}, 8, {}), {check.slotKey(check.STACK_SPAN - 16): check.POINTER})
        # sub, add and lea of the stack pointer move each slot by their constant.
        self.assertTrue(proven("  63:\tsub    $0x18,%rsp\n  64:\tlea    0x18(%rsp),%rsp\n"))
        self.assertTrue(proven("  64:\tsub    $0x18,%rsp\n", "0x18(%rsp)"))
        self.assertFalse(proven("  64:\tsub    $0x18,%rsp\n"))
        # An add leaves the spill below the stack pointer, where nothing names it.
        self.assertFalse(proven("  63:\tadd    $0x8,%rsp\n  64:\tsub    $0x8,%rsp\n"))
        # leave moves it by what is not known.
        self.assertFalse(proven("  64:\tleave\n", "-0x8(%rsp)"))

    def test_a_vector_copy_of_two_slots_carries_each_word(self):
        # GCC copies a spilled mask (0x40(%rsp)) and its neighbour two words at a time through xmm0: the copy's first
        # word is the mask's, its second is not, and a store over either half of the copy loses that half.
        def proven(copy, reload="  35:\tmov    0x60(%rsp),%rax\n", between=""):
            text = bounded("  5:\tmov    %rcx,%rbx\n  e:\txor    %r11,%r11\n  f:\ttest   %r12,%r12\n"
                           "  10:\tcmovns %r10,%r11\n  14:\tmov    %r11,0x40(%rsp)\n  18:\tmov    %r9,0x48(%rsp)\n"
                           + copy + between + reload + "  3a:\tmov    (%rbx,%rax,1),%eax\n  3d:\tret\n")
            code = check.parseInstructions(text)
            return check.traceAccesses(code, min(code), proving(), check.X86, check.handlerEntry(check.X86)).proves()
        copy = "  20:\tmovdqa 0x40(%rsp),%xmm0\n  26:\tmovaps %xmm0,0x60(%rsp)\n"
        self.assertTrue(proven(copy))
        self.assertTrue(proven(copy.replace("movdqa", "movdqu").replace("movaps", "movups")))
        self.assertFalse(proven(copy, reload="  35:\tmov    0x68(%rsp),%rax\n"))
        # Through a register that holds a stack address, the same slots.
        self.assertTrue(proven("  1c:\tlea    0x40(%rsp),%rdx\n  20:\tmovdqa (%rdx),%xmm0\n"
                               "  26:\tmovaps %xmm0,0x60(%rsp)\n"))
        self.assertFalse(proven(copy, between="  2e:\tmovl   $0x0,0x64(%rsp)\n"))
        self.assertTrue(proven(copy, between="  2e:\tmovl   $0x0,0x68(%rsp)\n"))
        # The register written in between is no longer the copy.
        self.assertFalse(proven("  20:\tmovdqa 0x40(%rsp),%xmm0\n  24:\tpxor   %xmm0,%xmm0\n"
                                "  26:\tmovaps %xmm0,0x60(%rsp)\n"))

    def test_a_calls_result_in_memory_is_known_by_its_row(self):
        # runtime::atomicMemoryOf() returns the memory's base and size in memory (rdi): the access through that base,
        # masked by that size, proves the row; the guest's own offset does not.
        def verdict(callee, access=""):
            text = ("  1:\tmov    %rsi,%rbp\n  2:\tlea    0x10(%rsp),%rdi\n"
                    f"  3:\tcall   8 <x>\n\t\t\t4: R_X86_64_PLT32\t{callee}-0x4\n"
                    "  7:\tmov    (%rbp),%r10\n  8:\tmov    0x10(%rsp),%rbx\n  9:\tmov    0x18(%rsp),%r12\n"
                    "  a:\tsub    %r10,%r12\n  b:\txor    %r11,%r11\n  c:\ttest   %r12,%r12\n  d:\tcmovns %r10,%r11\n"
                    "  e:\tmov    (%rbx,%r11,1),%eax\n" + access + "  10:\tret\n")
            entry = {register: value for register, value in check.handlerEntry(check.X86).items()
                     if value not in (check.BASE, check.SIZE)}
            code = check.parseInstructions(text)
            return check.traceAccesses(code, min(code), proving(), check.X86, entry, loadsBase=check.IDENTIFIED)
        atomicMemoryOf = "_ZN7isoline7runtime14atomicMemoryOfERNS0_5StoreEj"
        self.assertTrue(verdict(atomicMemoryOf).proves())
        self.assertEqual(verdict(atomicMemoryOf, "  f:\tmov    (%rbx,%r10,1),%eax\n").unmasked,
                         ["f: mov (%rbx,%r10,1), %eax"])
        # Another call's result is nothing known: no size to mask by.
        self.assertFalse(verdict("_ZN7isoline7runtime5otherEv").fed)

    def test_an_aarch64_calls_result_in_memory_is_known_through_the_frame_pointer(self):
        # The AArch64 twin: the result's address (x8) is the frame pointer (x29, sp + 0x40) less 0x18, and its
        # fields are reloaded through x29 and through sp, which name the same slots.
        isa = check.AArch64
        def verdict(callee, base="  8:\tldur\tx9, [x29, #-0x18]\n", size="  9:\tldr\tx12, [sp, #0x30]\n",
                    between=""):
            text = ("  0:\tadd\tx29, sp, #0x40\n  1:\tmov\tx19, x1\n  2:\tsub\tx8, x29, #0x18\n"
                    f"  3:\tbl\t0x3 <x>\n\t\t0000000000000003:  R_AARCH64_CALL26\t{callee}\n" + between
                    + "  7:\tldr\tx10, [x19]\n" + base + size + "  a:\tsub\tx12, x12, x10\n"
                    "  b:\tbic\tx11, x10, x12, asr #63\n  e:\tldr\tw0, [x9, x11]\n  10:\tret\n")
            entry = {register: value for register, value in check.handlerEntry(isa).items()
                     if value not in (check.BASE, check.SIZE)}
            code = check.parseInstructions(text, isa)
            return check.traceAccesses(code, min(code), proving(), isa, entry, loadsBase=check.IDENTIFIED)
        atomicMemoryOf = "_ZN7isoline7runtime14atomicMemoryOfERNS0_5StoreEj"
        self.assertTrue(verdict(atomicMemoryOf).proves())
        self.assertTrue(verdict(atomicMemoryOf, base="  8:\tldp\tx9, x12, [sp, #0x28]\n", size="").proves())
        # The size's slot is the base's 8 bytes on: a load of the base's twice is no mask of it.
        self.assertFalse(verdict(atomicMemoryOf, size="  9:\tldr\tx12, [sp, #0x28]\n").proves())
        # Another call's result is nothing known, and a store over the field loses it.
        self.assertFalse(verdict("_ZN7isoline7runtime5otherEv").fed)
        self.assertFalse(verdict(atomicMemoryOf, between="  4:\tstr\tw19, [x29, #-0x14]\n").proves())
        self.assertTrue(verdict(atomicMemoryOf, between="  4:\tstr\tw19, [x29, #-0x8]\n").proves())

    def test_an_unshared_memorys_span_is_identified_through_its_storage(self):
        # MemoryInstance::_memory (0x28), its vtable, and ILinearMemory::bytes() through the vtable's third slot: the
        # span it returns is the base (rax) and the size (rdx), so a memset through that base, unmasked, is a
        # finding where the row identifies its base, and nothing known where it does not.
        text = ("  1:\tmov    (%rsi),%r10\n  2:\tmov    0x28(%rdx),%rdi\n  3:\tmov    (%rdi),%rax\n"
                "  4:\tcall   *0x10(%rax)\n  6:\tmov    %rax,%rdi\n  7:\tmov    %r10,%rdx\n"
                "  8:\tcall   d <x>\n\t\t\t9: R_X86_64_PLT32\tmemset-0x4\n  d:\tret\n")
        entry = {register: value for register, value in check.handlerEntry(check.X86).items()
                 if value not in (check.BASE, check.SIZE)}
        code = check.parseInstructions(text)
        identified = check.traceAccesses(code, min(code), proving(), check.X86, entry, loadsBase=check.IDENTIFIED)
        self.assertEqual(identified.unmasked, ["8: memset without every address and its count masked"])
        self.assertEqual(check.traceAccesses(code, min(code), proving(), check.X86, entry, loadsBase=False).unmasked,
                         [])
        # The second slot is no row's: its result is nothing known.
        code = check.parseInstructions(text.replace("*0x10(%rax)", "*0x18(%rax)"))
        self.assertEqual(check.traceAccesses(code, min(code), proving(), check.X86, entry,
                                             loadsBase=check.IDENTIFIED).unmasked, [])

    def test_a_granules_count_bounds_the_addresses_masked_with_it(self):
        # ("granule", M, X, s): zero unless X >= 0, and at most M - X + s, where M is the mask of the whole range.
        site = ("argument", 0)
        whole = ("masked", site, frozenset({site}))
        other = ("masked", ("argument", 1), frozenset({("argument", 1)}))
        self.assertTrue(check.granuleMasked([whole], ("granule", whole, "r12", 0)))
        self.assertFalse(check.granuleMasked([whole], ("granule", whole, "r12", 8)))
        self.assertFalse(check.granuleMasked([other], ("granule", whole, "r12", 0)))
        # An address offset by the counter itself (A + X + d) stays inside where d + s <= 0.
        self.assertTrue(check.granuleMasked([("maskedAt", whole, "r12", 0)], ("granule", whole, "r12", 0)))
        self.assertTrue(check.granuleMasked([("maskedAt", whole, "r12", 4)], ("granule", whole, "r12", -4)))
        self.assertFalse(check.granuleMasked([("maskedAt", whole, "r12", 4)], ("granule", whole, "r12", 0)))
        self.assertFalse(check.granuleMasked([("maskedAt", whole, "r13", 0)], ("granule", whole, "r12", 0)))
        # A count that is no granule's, or a whole range's mask no guest names, bounds nothing.
        self.assertFalse(check.granuleMasked([whole], whole))
        self.assertFalse(check.granuleMasked([whole], ("granule", ("masked", None, frozenset()), "r12", 0)))
        # A granule's address is the memory's: an access through it, or a bulk call whose count is no granule's, is
        # unmasked in any trace (TableInit's copy of a one-element granule, in an identified row).
        at = {"rdi": ("maskedAt", whole, "r12", 0), "rdx": whole}
        for loadsBase in (False, check.IDENTIFIED):
            code = check.parseInstructions("  0:\tmovups %xmm0,(%rdi)\n  3:\tret\n")
            self.assertEqual(check.traceAccesses(code, 0, proving(), check.X86, at, loadsBase=loadsBase).unmasked,
                             ["0: movups %xmm0, (%rdi)"])
            code = check.parseInstructions("  0:\tcall   5 <x>\n\t\t\t1: R_X86_64_PLT32\tmemset-0x4\n  5:\tret\n")
            self.assertEqual(check.traceAccesses(code, 0, proving(), check.X86, at, loadsBase=loadsBase).unmasked,
                             ["0: memset without every address and its count masked"])

    def test_a_tables_index_is_masked_in_elements_and_scaled_to_bytes_once(self):
        # TableGet's shape: Store::table() (rax), its elements' base (0x30) and end (0x38), their count (bytes >> 4),
        # the index (rdx) zero where (count - 1 - index) | index is negative, scaled to bytes and added to the base.
        def verdict(scale):
            text = ("  1:\tmov    %rsi,%r12\n  2:\tcall   7 <x>\n\t\t\t3: R_X86_64_PLT32\t"
                    "_ZN7isoline7runtime5Store5tableEj-0x4\n"
                    "  7:\tmov    (%r12),%rdx\n  8:\tmov    0x30(%rax),%rdi\n  9:\tmov    0x38(%rax),%rsi\n"
                    "  a:\tsub    %rdi,%rsi\n  b:\tsar    $0x4,%rsi\n  c:\tmov    %rdx,%rax\n  d:\tnot    %rax\n"
                    "  e:\tadd    %rsi,%rax\n  f:\tor     %rdx,%rax\n  10:\txor    %esi,%esi\n  11:\ttest   %rax,%rax\n"
                    "  12:\tcmovs  %rsi,%rdx\n" + scale + "  20:\tadd    %rdx,%rdi\n  21:\tmov    (%rdi),%rax\n  22:\tret\n")
            entry = {register: value for register, value in check.handlerEntry(check.X86).items()
                     if value not in (check.BASE, check.SIZE)}
            code = check.parseInstructions(text)
            return check.traceAccesses(code, min(code), proving(), check.X86, entry, loadsBase=check.IDENTIFIED)
        self.assertTrue(verdict("  13:\tshl    $0x4,%rdx\n").proves())
        # An index in elements used as bytes stays inside: there are more bytes than elements.
        self.assertTrue(verdict("").proves())
        # Scaled by more than an element's bytes, or twice, it reaches past the table.
        self.assertEqual(verdict("  13:\tshl    $0x5,%rdx\n").unmasked, ["21: mov (%rdi), %rax"])
        self.assertEqual(verdict("  13:\tshl    $0x4,%rdx\n  14:\tshl    $0x4,%rdx\n").unmasked,
                         ["21: mov (%rdi), %rax"])
        # A byte offset's mask is no element's: scaling it reaches past the memory.
        load = "  1:\tmov    (%rsi),%r10\n  2:\tmov    %r8,%r12\n  3:\tsub    %r10,%r12\n"
        code = check.parseInstructions(load + "  e:\txor    %r11,%r11\n  f:\ttest   %r12,%r12\n  10:\tcmovns %r10,%r11\n"
                                       "  14:\tshl    $0x4,%r11\n  18:\tmov    (%rcx,%r11,1),%eax\n  1c:\tret\n")
        self.assertFalse(proves(code, min(code)))


if __name__ == "__main__":
    sys.exit(unittest.main())
