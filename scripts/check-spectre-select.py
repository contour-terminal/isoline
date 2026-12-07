#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Checks that the interpreter's Spectre mask survives optimization and feeds the access it guards
(docs/interpreter.md, "Spectre").

Every memory-0 load and store masks its offset (maskedOffset(), accessMask()), and every bulk operation its
ranges (runtime::checkedRanges(), rangeMask()): the mask is the sign of the items left after the range, spread
over the word, derived from the bound rather than from the check's outcome. An optimizer may legally fold it
into the check's branch, which leaves the guest's offset to a speculative access, or keep it for a value the
access no longer reads. This script checks every row of CHECKED_ROWS of Operations.def under every dispatch the
objects hold:

- TailCall (an object of TailCallMemory.cpp): the row's handler, a function of its own.
- Threaded (ThreadedDispatch.cpp) and Switch (SwitchDispatch.cpp): one function holds every operation, so the
  row's code is found by the table that names each operation's entry by OperationId: the threaded dispatch's
  label table (labels[], absolute 8-byte entries) and the switch's jump table (absolute 8-byte entries, or
  relative 4-byte ones in position-independent code), each the one run of OperationCount relocations into
  the function.

From the code's entry, every path is followed, branch by branch, up to the next indirect jump or return, and the
abstract value each register and stack slot holds with it (traceAccesses()): a guest's value, named by the
instruction that defined it, the sign spread of a value computed from given ones or its complement, the mask's value,
a safe one, or unknown. Only a row of a transfer table (Isa.ROWS, TRANSFERS) makes the mask's value: a select on the
sign of what is computed from the guest's value that chooses it or zero, or that value with the sign spread of what
is computed from it cleared (rangeMask()'s arithmetic, as GCC keeps it: sar, not, and; or asr and bic); and an and or
a bic keeps it. Any instruction or form without a row writes a new guest value, or an unknown one. The row passes
where, on one of those paths, the mask's value forms the address of a memory access (a load's or a store's memory
operand, or the destination or source of a memset, memmove or memcpy call). A select on the trap's path, or one
whose value no access reads, proves nothing and is not counted.

A branch by relocation against a function symbol is a tail call; one against a section symbol or a *.cold part
(GCC's hot/cold split, between .text and .text.unlikely) stays in the function and is followed into that section of
the same object with every value (ObjectCode), as a direct branch past the disassembled function is; a branch or call
whose code is not found is a finding.

The atomic rows access the memory out of line, in runtime functions no trace enters (ACCESS_CALLS): a call to
one proves the row where the address it is given is the mask's, and is an unmasked access where it is not.

A shared row's handler loads its memory's base itself, so its trace is guarded (traceAccesses()): an access passes only
where every register of its address is the mask's or provably the interpreter's own (the code's, the frame's and the
context's pointers, what is loaded through or computed from them alone, the stack's), and the mask's value stays the
mask's only by a row of the table: offset by what is safe (add, lea), chosen by a select of nothing else, or anded with
anything or anything cleared from it by a bic (a subset of the mask's bits). Any other trace keeps the rule it had: what
is computed from the mask's value is the mask's. Whatever the trace does not understand is not known, and a store of
what is no pointer to memory the stack is not makes every later load of the path unknown. Its one assumption: memory
reachable from the context, which the handler did not write itself, holds no guest runtime value that an access uses as
its address. The functions it calls count as the handler: what they store does not poison the caller's path
(placeVerdict() carries no store back), so it is inside the assumption.

A bulk operation's call (BULK_CALLS) follows the access rule: where any of its addresses is the mask's or the
base's, every address and its count must be the mask's (bulkMasked()), or a granule's of it (granuleMasked()): the
runtime splits a long range into granules (forEachOfGranules()), and the trace keeps the relation of the items left
after a granule to the counter that walks them (relatedRow()). An unshared memory's bulk rows (IDENTIFIED_NAMES) do
not load their base by a field: their traces identify it, as the span ILinearMemory::bytes() returns
(CHAINED_FIELDS, VIRTUAL_RESULTS), and hold an access through it to the same rule.
The runtime's own bulk loops on a shared memory (UNPROVEN_BULK_CALLS) are not the C library and are never
trusted: a call of one is proven as memset's only where the lint proves its body stays within its arguments' range
(boundedBody(): each access an address argument plus an index from 0 that its count bounds, nothing loaded forming an
address, no call), and a call the mask or the base reaches is a finding otherwise.

The stack is followed through calls: a stack address handed to a callee ("frameAt") lets it read the caller's
slots as fields ("pointee": runStep()'s copy of the State), the caller's slots past its stack pointer are the
callee's stack arguments (STACK_ARGUMENTS: copySegment()'s target span), and what the callee may write of the
stack is known by its row (CALL_RESULTS, WRITTEN_PARAMETERS): its result's bytes, a reference parameter's, a
closure's captures. Any
other stack address it is given, reaches through a slot it may write, or that the path stored where no slot is
(ESCAPED), may be written past; every slot there is lost. A store into the stack loses every slot whose bytes it
overlaps (SLOT_BYTES, Isa.storeBytes()). Slots are named by their offset from the stack pointer on both ISAs, an
AArch64 frame pointer's by the stack address it holds (Isa.slotTransfers()), and once the stack pointer moves
none is known.

A handler or trace that calls the access out of line (the lane accesses, the switch's cold operations) proves it
in the callee: the isoline functions it calls directly, in any of the objects, are traced the same way, from
their own entries, to any depth. x86-64 and AArch64 objects are read (Isa); the loops' tables on x86-64 only.

Usage: check-spectre-select.py --dispatches NAME... --object OBJECT... [--objdump objdump]
                               [--operations Operations.def]
The dispatches are the build's (switch, threaded, tailcall: ISOLINE_INTERPRETER_DISPATCH_NAMES), each checked in
its object (DISPATCH_OBJECTS); the objects may be a library's whole list ($<TARGET_OBJECTS:...>).
"""

import argparse
import pathlib
import re
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
OPERATIONS = ROOT / "src" / "isoline" / "interpreter" / "Operations.def"
# The abstract value a register or a tracked stack slot holds on a path (traceAccesses()), exactly one each:
# - ("guest", site): a runtime value of the guest's, or computed from one, named by the site of its definition (an
#   instruction and the register it wrote): a copy keeps the name, a redefinition gives a new one.
# - BASE: the guest memory's base itself: a handler's memory-0 argument, accessMemory()'s, or what a shared row loads
#   from a field of LOADED_FIELDS. OFFSET_BASE: it offset by a constant other than 0, or by one not known.
# - BASED: what is computed from the base otherwise, an address in or past the memory that no mask bounds.
# - ("left", sites): the items left in the memory after the guest's values defined at sites, its size less each of
#   them and a constant: nonnegative only where each of them fits (rangeMask()). SIZE, the memory's size, is the
#   one of no sites, from the same places as BASE.
# - ("complement", site): the complement of the guest's value defined at site, -1 less it: what GCC and Clang
#   subtract a guest value as for a 1-byte access (size - 1 - effective is size + ~effective).
# - ("spread", sites) and ("notspread", sites): the sign spread (all ones or all zeros) of such items left, and its
#   complement, all ones only where each of sites fits.
# - ("masked", site, sites): the guest's value defined at site bounded by a mask computed from items left after sites,
#   site among them (and, or a select on their sign), or the base plus it: an address the mask forced into the memory,
#   with every other value of sites fitting past it where the mask kept it, and zero where it did not. A bulk call's
#   address is bounded by its count only where its sites name the count (bulkMasked()). site is None, and sites
#   fewer, where a site was defined again since (scrubbed()): still masked, linked to nothing.
# - POINTER and FRAME, the safe ones (pointerWrites()): the interpreter's own pointer or a constant, and an address
#   of the frame or the stack, through which what is loaded is the guest's.
# - ("constant", n): an immediate operand, n where it is read, and what a register holds that an immediate was moved
#   to, or that was zeroed: safe as POINTER is (isSafe()), and joined with another into POINTER. What is computed
#   from it is POINTER again, so a loop's counter takes no new value per iteration.
# - ("sum", sites): the sum of the guest's values defined at sites (lea (a,b), add a, b): size less it is the items
#   left after each of them (checkedRanges()' size - offset - count).
# - ("compared", a, b): the flags only, of a comparison of the mask's value, or of a granule's items left, with a
#   constant (maskOfSelect()).
# - ("counter", n): a register a constant was moved to, offset by constants since: n while it is known, None once a
#   join loses it (a granule loop's offset, knownOf()). Safe as a constant is.
# - ("rest", masked, pairs) and ("atMost", masked, pairs): a granule loop's items left, M - X + s for each (X, s) of
#   pairs, M the mask's count masked and X the register or slot that walks the granules; and what a select bounds by
#   them (relatedRow()). The granule kinds (GRANULE_KINDS) are the steps from them to a granule's count ("granule")
#   and an address offset by the walker ("maskedAt"); each names its walker and is lost where that is written.
# - ("frameAt", k): the stack pointer plus k, while the stack pointer stays; ("pointee", fields): what a callee
#   handed it sees there, the caller's slots as fields (pointeeOf()). Both are the frame's (isFrame()).
# - ("pointer", tag): the interpreter's own pointer known by what it points to: STORAGE, an unshared memory's
#   storage, and VTABLE, its vtable (CHAINED_FIELDS).
# - UNKNOWN: anything else, and what an instruction or form the transfer table has no row for leaves.
# Only a row of TRANSFERS makes BASE, a left, a spread or MASKED of what the trace holds; nothing is any of them
# because of what its value happens to be.
UNKNOWN = ("unknown",)
POINTER = ("pointer",)
FRAME = ("frame",)
BASE = ("base",)
OFFSET_BASE = ("base", "offset")
# A loop dispatch's State (src/isoline/interpreter/Context.hpp), whose fields STATE_FIELDS names.
STATE = ("state",)
BASED = ("based",)
SIZE = ("left", frozenset())
# The (form, family) of the rows whose handlers mask a memory or table access: memory 0's loads and stores, the
# bulk operations (the memory-0 twins behind runtime::checkedRanges()'s barrier among them), and the atomic
# accesses run inline (InlineAtomicTable), each a read or read-modify-write at the masked address: an unshared
# memory 0's through the handler's base argument, a shared memory's through the base the handler loads
# (LOADED_BASE_SHARINGS): every access through either must be masked, not one alone.
CHECKED_ROWS = {("Load", "Memory"), ("Store", "Memory"), ("LoadAdded", "Memory"), ("Bulk", "Variable"),
                ("Special", "InlineAtomics")}
# The rows checked by name: the table element accesses (elementChecked()), the indirect calls, whose callee
# resolution reads the table element at the masked index, and the atomic rows, whose address reaches an access
# function of ACCESS_CALLS.
CHECKED_NAMES = {"TableGet", "TableSet", "CallIndirect", "ReturnCallIndirect", "AtomicAccess", "AtomicWait",
                 "AtomicNotify"}
# The functions checked by their symbols, every instantiation in the objects, what their first arguments hold (the
# state's pointer, the guest memory's base and its size), and the kinds of instantiation each must have, by the mangled fragment of the template
# argument that tells them apart: accessMemory<Id, Bytes>(state, base, size, offset, lane), the access of a
# memory other than memory 0, which its rows reach through a table of function pointers no trace follows, so
# that each table's instantiations are the trace's roots: PlainBytes, an unshared memory's (load.indexed and
# store.indexed, detail::IndexedAccessFunctions), and SharedBytes, a shared memory's relaxed accesses
# (load.shared and store.shared, detail::SharedAccessFunctions). A kind with no instantiation, and an
# instantiation of no kind listed here, are findings: neither table's accesses go unchecked unseen.
CHECKED_FUNCTIONS = (("accessMemory", (POINTER, BASE, SIZE),
                      (("PlainBytes", "10PlainBytesE"), ("SharedBytes", "11SharedBytesE"))),)
# The sharings of the InlineAtomics.def rows whose memory's base the handler loads itself, from the store through its
# context: the shared.* rows, a shared memory's (SharedLinearMemory's base). Its base is in no argument and no
# trace can tell it from the pointers loaded beside it, so a guarded trace holds every access to the mask that it
# cannot prove the interpreter's own (traceAccesses()). operationRows() tags each row with its sharing, so no name
# is parsed.
LOADED_BASE_SHARINGS = frozenset({"Shared"})
# A trace that loads its memory's base itself but is not guarded (checkedOperations()): LOADED_FIELDS and
# VIRTUAL_RESULTS name its base and size, and every other access keeps the handed base's rule (traceAccesses()).
IDENTIFIED = "identified"
# The rows of any memory, which load its base and size from the store: a shared memory's SharedLinearMemory
# fields (LOADED_FIELDS), an unshared one's span from its storage (VIRTUAL_RESULTS). Their traces run through the
# store's polls, so the guarded rule would hold every pointer of them to a proof no trace gives: they identify the
# base, they are not guarded.
IDENTIFIED_NAMES = frozenset({"MemoryFill", "MemoryCopy", "MemoryInit", "TableGet", "TableSet", "TableFill",
                              "TableCopy", "TableInit", "CallIndirect", "ReturnCallIndirect"})
# The handler arguments that hold memory 0's base and its size (Handler: pc, fp, context, memory0, memory0Size,
# stepsLeft): the only base and size a handler is handed (handlerEntry()).
HANDLER_BASE_ARGUMENT = 3
HANDLER_SIZE_ARGUMENT = 4
# The handler arguments a shared row's access may be formed from (traceAccesses(), guarded): the code it runs and
# the context, whose structures hold what the interpreter put there (a pointer, or an index the validator bounded),
# and the frame, whose slots hold the guest's values: an address in it is the interpreter's, what it holds is not.
HANDLER_POINTER_ARGUMENTS = (0, 1, 2)
HANDLER_FRAME_ARGUMENT = 1
ROW = re.compile(r'ISOLINE_INTERPRETER_OPERATION\((\w+), "([^"]*)", (\w+), \d+, \d+, (\w+)')
# The rows Operations.def generates from InlineAtomics.def (operationRows()): the file, its rows (operation, stem),
# the sharings each row is generated on, in order, and each width's operation, form and family.
INLINE_ATOMICS = OPERATIONS.with_name("InlineAtomics.def")
INLINE_ATOMICS_INCLUDE = "isoline/interpreter/InlineAtomics.def"
INLINE_ATOMIC = re.compile(r"^ISOLINE_INTERPRETER_INLINE_ATOMIC\((\w+), (\w+),", re.MULTILINE)
INLINE_ATOMIC_SHARING = re.compile(r"ISOLINE_INTERPRETER_INLINE_ATOMIC_WIDTHS\((\w+),")
INLINE_ATOMIC_WIDTH = re.compile(r"Sharing##Stem##(\d+), [^,]*, (\w+), \d+, Immediates, (\w+),")
# The C library's bulk functions, the arguments that are addresses (memset's destination, memmove's and memcpy's
# destination and source) and the count, by argument position: a call proves its mask only where every one of them
# is the mask's, the count too, which bounds how far past the masked address it writes or reads.
BULK_CALLS = {"memset": ((0,), 2), "memmove": ((0, 1), 2), "memcpy": ((0, 1), 2)}
# The runtime's own bulk loops on a shared memory (src/isoline/runtime/SharedBulk.hpp), by the same argument
# positions (sharedWrite()'s span is its data and size). They are not the C library: their bodies are ours, and
# nothing bounds the loops in them but the branch on their count, which the mask's rule does not count as a bound
# (the granule loop of the same code once held a real unmasked access). None is trusted: a call is proven as
# BULK_CALLS' are where boundedBody() proves its body on the target, and a call the mask's value or the base
# reaches, or any of a guarded trace, is a finding otherwise.
UNPROVEN_BULK_CALLS = {"_ZN7isoline7runtime10sharedFillEPSt4bytehm": ((0,), 2),
                       "_ZN7isoline7runtime10sharedCopyEPSt4bytePKS1_m": ((0, 1), 2),
                       "_ZN7isoline7runtime11sharedWriteEPSt4byteSt4spanIKS1_Lm18446744073709551615EE": ((0, 1), 2)}
# The runtime functions that access a guest memory at an effective address their caller checked, by a fragment of
# their mangled name, and that address's argument position: the atomic rows run their access out of line,
# runtime::executeAtomicAccess() through a table of kernels no trace follows, Store::atomicWait() reading the value
# it expects, WaiterTable::notify() finding the queue by the address. A call proves its row's mask where that
# argument is the mask's, and is an unmasked access where it is not. The position counts from the first argument
# register, past a pointer to a result returned in memory where the ISA passes it there (Isa.RESULT_POINTER), as
# the std::expected Store::atomicWait() returns is (the third field). On AArch64 an inline atomic row's
# read-modify-write is a call too: Clang's and GCC's outline atomics (-moutline-atomics, their default on Linux)
# run it in the compiler runtime's __aarch64_<operation><size>_<order>(), which picks LSE or an exclusive pair at
# run time; its address is the second argument (x1), past the operand, and a compare-exchange's the third (x2),
# past the expected and the replacement value, or for a 16-byte one the fifth (x4), past both as register pairs.
# The first row whose fragment the symbol holds answers, so cas16 comes before cas.
ACCESS_CALLS = (("7runtime19executeAtomicAccessE", 2, False), ("5Store10atomicWaitE", 2, True),
                ("11WaiterTable6notifyE", 1, False), ("__aarch64_ldadd", 1, False), ("__aarch64_ldclr", 1, False),
                ("__aarch64_ldset", 1, False), ("__aarch64_ldeor", 1, False), ("__aarch64_swp", 1, False),
                ("__aarch64_cas16", 4, False), ("__aarch64_cas", 2, False))
# The paths a trace follows from one entry, at most: (instruction, values) states visited. GCC's indirect calls
# need about 4 times the 6000 it was once, their path through Invocation::call() longer since the entry is
# inlined.
TRACE_BUDGET = 24000
# The paths a trace follows to one instruction before it joins every further one into one state (meetStates()):
# each register a branch writes doubles the paths past it, as each holds a value of its own.
JOINED_STATES = 8
# An instruction or a relocation line, as GNU objdump ("  3e:\tmov ...") and llvm-objdump ("  3e:   \tmov ...")
# print them.
INSTRUCTION = re.compile(r"^\s*([0-9a-f]+):[ \t]+(\S+)[ \t]*(.*)$")
TRACE_RELOCATION = re.compile(r"^\s*[0-9a-f]+:\s+(R_\w+)\s+(\S+)$")
TABLE_RELOCATION = re.compile(r"^([0-9a-f]+)\s+(R_X86_64_64|R_X86_64_PC32)\s+(\S+?)(?:\+0x([0-9a-f]+))?$")


def operationRows(operationsText, inlineAtomicsText=""):
    """[(name, form, family, sharing)] of every row of Operations.def, in OperationId order: its own rows (sharing
    None), and those it generates from InlineAtomics.def (@p inlineAtomicsText) where it includes it, by the macros
    it defines before: ISOLINE_INTERPRETER_INLINE_ATOMIC names the sharings of each row, in order,
    ISOLINE_INTERPRETER_INLINE_ATOMIC_WIDTHS the widths of each."""
    inlineAtomics = INLINE_ATOMIC.findall(inlineAtomicsText)
    rows = []
    widths = []
    sharings = []
    lines = iter(operationsText.splitlines())
    for line in lines:
        if line.startswith("ISOLINE_INTERPRETER_OPERATION("):
            match = ROW.match(line)
            if match:
                rows.append((match.group(1), match.group(3), match.group(4), None))
        elif line.startswith("#define ISOLINE_INTERPRETER_INLINE_ATOMIC_WIDTHS("):
            body = line
            while body.endswith("\\"):
                body += next(lines)
            widths = INLINE_ATOMIC_WIDTH.findall(body)
        elif line.startswith("#define ISOLINE_INTERPRETER_INLINE_ATOMIC("):
            body = line
            while body.endswith("\\"):
                body += next(lines)
            sharings = INLINE_ATOMIC_SHARING.findall(body)
        elif line == f"#include <{INLINE_ATOMICS_INCLUDE}>":
            rows += [(f"{sharing}{stem}{width}", form, family, sharing) for _, stem in inlineAtomics
                     for sharing in sharings
                     for width, form, family in widths]
    return rows


def checkedOperations(operationsText, inlineAtomicsText=""):
    """[(OperationId value, name, loadsBase)] of the rows whose handler masks an access (CHECKED_ROWS), by row order:
    loadsBase where the handler loads its memory's base itself (LOADED_BASE_SHARINGS)."""
    rows = operationRows(operationsText, inlineAtomicsText)
    return [(index, name, True if sharing in LOADED_BASE_SHARINGS else IDENTIFIED if name in IDENTIFIED_NAMES else False)
            for index, (name, form, family, sharing) in enumerate(rows)
            if (form, family) in CHECKED_ROWS or name in CHECKED_NAMES]


def handlerSection(operation):
    """The section a handler<OperationId(operation)> template instance is emitted into (-ffunction-sections
    or COMDAT): its mangled name after .text."""
    return (f".text._ZN7isoline11interpreter7handlerILNS0_11OperationIdE{operation}EEENS0_4ExitEPKmPmPNS0_7"
            "ContextEPSt4bytemm")


def splitOperands(text, nesting="(["):
    """The operands of an instruction, split at the commas outside parentheses or brackets."""
    closing = {"(": ")", "[": "]", "{": "}"}
    operands = []
    depth = 0
    current = ""
    for character in text:
        if character in nesting or character == "{":
            depth += 1
        elif character in closing.values():
            depth -= 1
        if character == "," and depth == 0:
            operands.append(current.strip())
            current = ""
            continue
        current += character
    if current.strip():
        operands.append(current.strip())
    return operands


class Instruction:
    """One decoded instruction: what it reads, writes and addresses, in an Isa's terms."""

    def __init__(self, mnemonic, operands, relocations):
        self.mnemonic = mnemonic
        self.operands = operands
        self.relocations = relocations
        self.facts = None

    def factsOf(self, isa):
        """What a trace reads of the instruction under @p isa, decoded once however many paths visit it: its
        accesses, how it leaves, its destinations, its sources, its row of the transfer table, whether it zeroes,
        how it leaves the flags and what they then hold, and the base its addressing writes back."""
        if self.facts is None:
            self.facts = (isa.accesses(self), isa.control(self), isa.isCall(self), isa.destinations(self),
                          isa.sources(self), isa.operation(self), isa.zeroes(self), isa.flagsEffect(self),
                          isa.flagTerms(self), isa.writeback(self))
        return self.facts


def signedOf(text):
    """The number @p text spells (0x2a, -0x8, 42, #-8), as a 64-bit two's complement one: None where it is none."""
    try:
        number = int(text.lstrip("#"), 0)
    except ValueError:
        return None
    return number - (1 << 64) if number >= 1 << 63 else number


def x86Aliases():
    """{alias: 64-bit name} of x86-64's general registers, the 64-bit names included."""
    aliases = {}
    legacy = {"rax": "eax ax al ah", "rbx": "ebx bx bl bh", "rcx": "ecx cx cl ch", "rdx": "edx dx dl dh",
              "rsi": "esi si sil", "rdi": "edi di dil", "rbp": "ebp bp bpl", "rsp": "esp sp spl"}
    for full, names in legacy.items():
        aliases.update({name: full for name in [full, *names.split()]})
    for number in range(8, 16):
        aliases.update({f"r{number}{suffix}": f"r{number}" for suffix in ("", "d", "w", "b")})
    return aliases


class X86:
    """x86-64 in AT&T syntax (objdump's default): the destination is the last operand."""

    name = "x86-64"
    # Registers by their 64-bit name: each alias of rax..r15.
    ALIASES = x86Aliases()
    ARGUMENTS = ("rdi", "rsi", "rdx", "rcx", "r8", "r9")
    # The registers a call returns its results in (a two-word struct's, std::span's, in both), and the one that holds
    # where a larger result is returned in memory.
    RESULTS = ("rax", "rdx")
    RESULT_ADDRESS = "rdi"
    # Arguments a result returned in memory takes before the first: its pointer is the first argument (rdi).
    RESULT_POINTER = 1
    # The bytes a call pushes below its callee's stack arguments: the return address.
    RETURN_ADDRESS_BYTES = 8
    # Where a branch's PC-relative relocation goes, from its addend: the rel32 field is the instruction's last 4
    # bytes, and the processor adds it to the next instruction's address (S + A - P + 4).
    BRANCH_ADDEND = 4
    CLOBBERED = {"rax", "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11"}
    STACK = ("rsp", "rbp")
    PREFIXES = {"rep", "repz", "repe", "repnz", "repne", "lock", "cs", "ds", "es", "fs", "gs", "ss", "notrack",
                "bnd", "data16"}
    # The transfer table (TRANSFERS): each row's mnemonics and the operation they are, of 64-bit registers only
    # (operation()). sar spreads a sign only by 63: a 32-bit one's count is masked to 31.
    ROWS = ((r"^movq?$", "copy"), (r"^sarq?$", "spread"), (r"^notq?$", "not"), (r"^andq?$", "and"), (r"^orq?$", "or"),
            (r"^(addq?|leaq?)$", "combine"), (r"^subq?$", "subtract"), (r"^cmov[a-z]+$", "select"),
            (r"^(shl|sal)q?$", "widen"))
    # A memory operand: displacement, base, index and scale.
    ADDRESS = re.compile(r"^(-?(?:0x)?[0-9a-f]*)\((%[a-z0-9]+)?(?:,(%[a-z0-9]+)(?:,(\d+))?)?\)$")
    # The conditions a select is understood on, by their names: the sign (what the mask's select is conditioned on,
    # the sign of the items left), and the unsigned order of a comparison (std::min() of the mask's value and a
    # constant, maskOfSelect()). A select on equality is no mask.
    CONDITIONS = {"s": "negative", "l": "negative", "nge": "negative", "ns": "nonnegative", "ge": "nonnegative",
                  "nl": "nonnegative", "b": "below", "c": "below", "nae": "below", "ae": "notbelow",
                  "nb": "notbelow", "nc": "notbelow", "a": "above", "nbe": "above", "be": "notabove",
                  "na": "notabove"}
    ALL_CONDITIONS = frozenset("o no b c nae ae nb nc e z ne nz be na a nbe s ns p pe np po l nge ge nl le ng g "
                               "nle".split())
    # What sets the flags from its operands, and what leaves them; anything else leaves them unknown.
    SETS_FLAGS = re.compile(r"^(add|sub|and|or|xor|cmp|test|neg|inc|dec|adc|sbb|imul)[bwlq]?$")
    KEEPS_FLAGS = re.compile(r"^(mov[a-z]*|lea[qlw]?|cmov[a-z]+|set[a-z]+|not[bwlq]?|nop[a-z]*|push[qw]?|pop[qw]?|"
                             r"j[a-z]+|endbr64|bswap[lq]?|prefetch[a-z0-9]*)$")
    # Moves and loads that overwrite their destination from their sources alone.
    OVERWRITES = re.compile(r"^(mov[a-z]*|lea[qlw]?|set[a-z]+|pop[qw]?|cvt[a-z0-9]*|vmov[a-z]*|vcvt[a-z0-9]*|"
                            r"pmovzx[a-z]*|pmovsx[a-z]*|vpbroadcast[a-z]*|bsf|bsr|tzcnt|lzcnt|popcnt)$")
    # Instructions that write no register operand.
    NO_DESTINATION = re.compile(r"^(cmp[a-z]*|test[a-z]*|push[qw]?|bt[a-z]*|nop[a-z]*|ud2|endbr64|int3|hlt|"
                                r"pause|prefetch[a-z0-9]*|leave[q]?|ucomis[sd]|comis[sd]|vucomis[sd]|vcomis[sd])$")
    ZEROING = re.compile(r"^(xor[a-z]*|sub[a-z]*|pxor|vpxor|xorp[sd]|vxorp[sd])$")
    MEMORY = re.compile(r"\(([^)]*)\)")
    REGISTER = re.compile(r"%([a-z0-9]+)")
    TARGET = re.compile(r"^(?:0x)?([0-9a-f]+)(?: <|$)")
    # What pointerFlow() reads: the loads of a register from memory, the instructions that write every register
    # they name (an exchange's source too, a pop's from the stack), and the registers an instruction writes without
    # naming them, by its mnemonic.
    LOADS = re.compile(r"^(mov[bwlq]?|movabsq?|movz[bw][wlq]?|movs[bwl][wlq])$")
    SWAPS = re.compile(r"^(xchg|xadd|cmpxchg|pop)")
    IMPLICIT_WRITES = ((r"^cmpxchg(8b|16b)?$", ("rax",)), (r"^cmpxchg(8b|16b)$", ("rdx",)),
                       (r"^((i?mul|i?div)[bwlq]?|cltq|cwtl|cbtw|cdqe)$", ("rax", "rdx")),
                       (r"^(cqto|cltd|cwtd|cqo|cdq)$", ("rdx",)),
                       (r"^(rdtscp?|cpuid|syscall)$", ("rax", "rbx", "rcx", "rdx", "r11")),
                       (r"^(movs|stos|lods|scas|cmps)[bwlq]?$", ("rax", "rcx", "rsi", "rdi")))
    # The registers that hold the stack's address, and the binary's own (the instruction pointer, whose relative
    # operands name its data): what pointerWrites() takes them for.
    STACK_POINTER = "rsp"
    STATIC_POINTER = "rip"
    # The registers an instruction stores without naming them: cmpxchg8b's and cmpxchg16b's new value.
    IMPLICIT_STORES = ((r"^cmpxchg(8b|16b)$", ("rbx", "rcx")),)

    @classmethod
    def register(cls, operand):
        """The 64-bit name of the register @p operand is, or None (a memory operand, an immediate)."""
        if operand.startswith("%") and ":" not in operand and "(" not in operand:
            name = operand[1:]
            return cls.ALIASES.get(name, name)
        return None

    @classmethod
    def addressRegisters(cls, operand):
        """The registers that form @p operand's address, where it is a memory operand; None otherwise."""
        match = cls.MEMORY.search(operand)
        if not match or operand.startswith("$"):
            return None
        return [cls.ALIASES.get(name, name) for name in cls.REGISTER.findall(match.group(1))]

    @classmethod
    def pointerFlow(cls, instruction):
        """How @p instruction forms the registers it writes (pointerWrites()): ("none",) where it writes none,
        ("load", address registers) where it loads one from memory, ("unknown",) where what it writes is not
        understood, every register it names then, or ("derived", memory operands' address registers) where it
        computes its destinations from its sources, and from those memory operands' values."""
        mnemonic = instruction.mnemonic
        operands = instruction.operands
        if cls.NO_DESTINATION.match(mnemonic) or cls.isCall(instruction) or cls.control(instruction) != ("next",):
            return ("none",)
        if cls.SWAPS.match(mnemonic):
            return ("unknown",)
        if cls.zeroes(instruction):
            return ("constant",)
        memory = [registers for operand in operands if (registers := cls.addressRegisters(operand)) is not None]
        if not operands or cls.register(operands[-1]) is None:
            return ("none",)
        if cls.LOADS.match(mnemonic) and len(operands) == 2 and memory:
            return ("load", memory[0])
        return ("derived", [] if mnemonic.startswith("lea") else memory)

    @classmethod
    def stored(cls, instruction):
        """What @p instruction stores to memory, as (the registers stored, the address's registers), or None."""
        operands = instruction.operands
        if (not operands or cls.NO_DESTINATION.match(instruction.mnemonic) or cls.isCall(instruction)
                or (address := cls.addressRegisters(operands[-1])) is None):
            return None
        return [*cls.named(*operands[:-1]), *cls.implicitStores(instruction)], address

    @classmethod
    def named(cls, *operands):
        """The registers @p operands name."""
        return [register for operand in operands if (register := cls.register(operand)) is not None]

    @classmethod
    def stackSlot(cls, operand):
        """The stack slot @p operand names (an offset from rsp or rbp, no index), or None."""
        registers = cls.addressRegisters(operand)
        if registers and len(registers) == 1 and registers[0] in cls.STACK:
            return f"slot:{operand}"
        return None

    @classmethod
    def decode(cls, mnemonic, operandText, relocations):
        while mnemonic in cls.PREFIXES and operandText:
            parts = operandText.split(None, 1)
            mnemonic, operandText = parts[0], (parts[1] if len(parts) > 1 else "")
        operandText = operandText.split("#")[0].strip()
        return Instruction(mnemonic, splitOperands(operandText, "("), relocations)

    @classmethod
    def control(cls, instruction):
        """How @p instruction leaves: ("next",), ("stop",), ("jump", target) or ("branch", target)."""
        mnemonic = instruction.mnemonic
        if mnemonic.startswith("ret") or mnemonic in ("ud2", "hlt"):
            return ("stop",)
        target = cls.TARGET.match(instruction.operands[0]) if instruction.operands else None
        if mnemonic.startswith("jmp"):
            return ("jump", int(target.group(1), 16)) if target else ("stop",)
        if mnemonic.startswith("j"):
            return ("branch", int(target.group(1), 16)) if target else ("next",)
        return ("next",)

    @classmethod
    def isCall(cls, instruction):
        return instruction.mnemonic.startswith("call")

    @classmethod
    def callTarget(cls, instruction):
        """The address a direct call without a relocation goes to, in its own section; None otherwise."""
        if instruction.relocations or not instruction.operands or instruction.operands[0].startswith("*"):
            return None
        return int(target.group(1), 16) if (target := cls.TARGET.match(instruction.operands[0])) else None

    @classmethod
    def isIndirectJump(cls, instruction):
        return instruction.mnemonic.startswith("jmp") and cls.control(instruction) == ("stop",)

    @classmethod
    def destinations(cls, instruction):
        """The registers or stack slots @p instruction writes, and whether it overwrites them (from its sources
        alone) rather than reading them too."""
        operands = instruction.operands
        mnemonic = instruction.mnemonic
        if not operands or cls.NO_DESTINATION.match(mnemonic) or cls.isCall(instruction):
            return [], True
        last = operands[-1]
        destination = cls.register(last) or cls.stackSlot(last)
        if destination is None:
            return [], True
        overwrites = bool(cls.OVERWRITES.match(mnemonic)) and not mnemonic.startswith("movk")
        if len(operands) == 1 and not mnemonic.startswith(("pop", "set")):
            overwrites = False
        return [destination], overwrites

    @classmethod
    def sources(cls, instruction):
        """The registers and stack slots whose values @p instruction computes its destination from: every operand
        but the destination's; a memory operand is read through its slot where it is one, and lea reads the
        registers of its address."""
        operands = instruction.operands[:-1] if len(instruction.operands) > 1 else []
        values = []
        for operand in operands:
            if instruction.mnemonic.startswith("lea"):
                values += cls.addressRegisters(operand) or []
                continue
            register = cls.register(operand)
            if register:
                values.append(register)
            elif cls.stackSlot(operand):
                values.append(cls.stackSlot(operand))
        return values

    @classmethod
    def zeroes(cls, instruction):
        """Whether @p instruction zeroes its destination whatever it held (xor of a register with itself)."""
        operands = instruction.operands
        return (bool(cls.ZEROING.match(instruction.mnemonic)) and len(operands) == 2
                and cls.register(operands[0]) is not None and cls.register(operands[0]) == cls.register(operands[1]))

    @classmethod
    def term(cls, operand):
        """What @p operand gives an operation (TRANSFERS): ("register", name), ("slot", slot), ("constant", n) for an
        immediate (n as a 64-bit two's complement number, None where it is a symbol's), ("field", register,
        displacement) for what is loaded through a register alone, or ("memory",) for what is loaded otherwise."""
        if operand.startswith("$"):
            return ("constant", signedOf(operand[1:]))
        if (register := cls.register(operand)) is not None:
            return ("register", register)
        if (slot := cls.stackSlot(operand)) is not None:
            return ("slot", slot)
        if (address := cls.ADDRESS.match(operand)) is not None and address.group(2) and not address.group(3):
            # A field: what is loaded through a register at a displacement (CHAINED_FIELDS).
            return ("field", cls.register(address.group(2)), signedOf(address.group(1) or "0"))
        return ("memory",)

    @classmethod
    def operation(cls, instruction):
        """The row of the transfer table @p instruction is (TRANSFERS): (operation, destination, whether every
        register it names is a 64-bit one, its sources' terms, a select's sign condition), or None. AT&T's
        destination is the last operand, and a two-operand one reads it too: `and %a, %b` is b & a, and
        `cmovCC %a, %b` chooses a where the condition holds, b where it does not."""
        mnemonic = instruction.mnemonic
        operands = instruction.operands
        if mnemonic in ("cqto", "cqo"):
            # rdx = the sign of rax spread over it: GCC's sar $63 of the items left, into rdx.
            return "spread", "rdx", True, [("register", "rax")], None
        kind = next((kind for pattern, kind in cls.ROWS if re.match(pattern, mnemonic)), None)
        if kind is None or not operands or (destination := cls.term(operands[-1]))[0] not in ("register", "slot"):
            return None
        wide = all(cls.ALIASES.get(operand[1:]) == operand[1:] for operand in operands if cls.register(operand))
        condition = None
        if kind == "spread" and operands[0] != "$0x3f":
            # Any other shift right of 64 bits: a count of elements (ELEMENT_COUNTS).
            kind = "narrow"
        if kind == "spread":
            sources = [destination]
        elif kind in ("copy", "not"):
            sources = [cls.term(operands[0])]
            if kind == "copy" and sources[0][0] == "constant" and sources[0][1] is not None and len(operands) == 2 and (
                    cls.register(operands[1]) and re.match(r"^%(e[a-z]{2}|r\d+d)$", operands[1])):
                # A 32-bit move zero-extends: the register holds the immediate's low 32 bits.
                return kind, destination[1], True, [("constant", sources[0][1] & 0xFFFFFFFF)], None
        elif kind == "combine" and mnemonic.startswith("lea"):
            if (address := cls.ADDRESS.match(operands[0])) is None:
                return None
            displacement, base, index, scale = address.groups()
            sources = [("constant", signedOf(displacement or "0"))]
            sources += [("register", cls.register(base))] if base else []
            sources += [("register" if scale in (None, "1") else "scaled", cls.register(index))] if index else []
        elif kind == "select":
            name = mnemonic[len("cmov"):]
            name = name if name in cls.ALL_CONDITIONS else name[:-1]
            condition = cls.CONDITIONS.get(name)
            sources = [cls.term(operands[0]), destination]
        else:
            sources = [destination, cls.term(operands[0])]
        if len(operands) != (1 if kind == "not" else 2):
            return None
        return kind, destination[1], wide, sources, condition

    @classmethod
    def flagsEffect(cls, instruction):
        """How @p instruction leaves the flags: "set" from the registers it names, "keep", or None (unknown)."""
        if cls.isCall(instruction):
            return None
        if cls.SETS_FLAGS.match(instruction.mnemonic):
            return "set"
        return "keep" if cls.KEEPS_FLAGS.match(instruction.mnemonic) else None

    @classmethod
    def flagTerms(cls, instruction):
        """What the flags hold the sign of once @p instruction sets them: ("result",), its destination's new value (an
        operation of the transfer table); ("value", term), test of a register with itself; ("difference", a, b), a
        comparison of a - b; or None, anything else."""
        operands = instruction.operands
        mnemonic = instruction.mnemonic
        if len(operands) != 2:
            return None
        if re.match(r"^testq?$", mnemonic) and operands[0] == operands[1] and cls.register(operands[0]):
            return ("value", cls.term(operands[0]))
        if re.match(r"^cmpq?$", mnemonic):
            return ("difference", cls.term(operands[1]), cls.term(operands[0]))
        return ("result",) if re.match(r"^(add|sub|and|or)q?$", mnemonic) else None

    @classmethod
    def fieldLoads(cls, instruction):
        """{destination: (displacement, address register)} of the 64-bit registers @p instruction loads from one
        register's address and a displacement (LOADED_FIELDS, STATE_FIELDS, CHAINED_FIELDS); empty otherwise."""
        operands = instruction.operands
        if not re.match(r"^movq?$", instruction.mnemonic) or len(operands) != 2:
            return {}
        address = cls.ADDRESS.match(operands[0])
        destination = cls.register(operands[1])
        if address is None or address.group(3) or not address.group(2) or destination != operands[1][1:]:
            return {}
        return {destination: (signedOf(address.group(1) or "0"), cls.register(address.group(2)))}

    # The bytes a store of a register writes, by its name; a vector register's at its width.
    STORE_BYTES = ((re.compile(r"^%(r[a-ds]x|r[sd]i|r[sb]p|r\d+)$"), 8), (re.compile(r"^%(e[a-ds]x|e[sd]i|e[sb]p|r\d+d)$"), 4),
                   (re.compile(r"^%([a-ds]x|[sd]i|[sb]p|r\d+w)$"), 2), (re.compile(r"^%([a-d][lh]|[sd]il|[sb]pl|r\d+b)$"), 1),
                   (re.compile(r"^%xmm\d+$"), 16), (re.compile(r"^%ymm\d+$"), 32), (re.compile(r"^%zmm\d+$"), 64))
    # An immediate's store by its mnemonic's suffix.
    SUFFIX_BYTES = {"q": 8, "l": 4, "w": 2, "b": 1}

    @classmethod
    def storeBytes(cls, instruction):
        """How many bytes @p instruction stores at its address: by the register it stores, or an immediate's by the
        mnemonic's suffix; None where neither tells (an implicit store), which is to be taken as any number."""
        operands = instruction.operands
        if len(operands) == 2 and operands[0].startswith("$"):
            return cls.SUFFIX_BYTES.get(instruction.mnemonic[-1]) if instruction.mnemonic.startswith("mov") else None
        if len(operands) == 2 and instruction.mnemonic.startswith("mov") and not cls.implicitStores(instruction):
            return next((size for pattern, size in cls.STORE_BYTES if pattern.match(operands[0])), None)
        return None

    @classmethod
    def implicitStores(cls, instruction):
        """The registers @p instruction stores without naming them (IMPLICIT_STORES)."""
        return [register for pattern, registers in cls.IMPLICIT_STORES if re.match(pattern, instruction.mnemonic)
                for register in registers]

    @classmethod
    def storedSlot(cls, instruction, valueOf):
        """The stack pointer's offset @p instruction stores to, directly (k(%rsp)) or through a register holding a
        stack address (frameStore()), else None."""
        if (offset := cls.frameStore(instruction, valueOf)) is not None:
            return offset
        return slotOffsetOf(slot) if instruction.operands and (slot := cls.stackSlot(instruction.operands[-1])) else None

    @classmethod
    def parameterRegisters(cls, parameters, inMemory):
        """The registers of the C++ parameters at @p parameters, past the result's address where it is returned
        @p inMemory (RESULT_POINTER)."""
        shift = cls.RESULT_POINTER if inMemory else 0
        return tuple(cls.ARGUMENTS[parameter + shift] for parameter in parameters)

    @classmethod
    def frameStore(cls, instruction, valueOf):
        """The stack pointer's offset @p instruction stores to through a register holding ("frameAt", k) (@p valueOf),
        else None."""
        if not instruction.operands or (address := cls.ADDRESS.match(instruction.operands[-1])) is None or (
                address.group(3) or not address.group(2)) or (
                value := valueOf(cls.register(address.group(2))))[0] != "frameAt":
            return None
        return value[1] + signedOf(address.group(1) or "0")

    @classmethod
    def virtualSlot(cls, instruction):
        """(vtable register, slot offset) of a call through a vtable's slot (call *0x10(%rax)), else None."""
        operands = instruction.operands
        if len(operands) != 1 or not operands[0].startswith("*") or (
                address := cls.ADDRESS.match(operands[0][1:])) is None or address.group(3) or not address.group(2):
            return None
        return cls.register(address.group(2)), signedOf(address.group(1) or "0")

    @classmethod
    def stackDelta(cls, instruction):
        """How far @p instruction moves the stack pointer: 0 where it leaves it, the constant it adds (push and pop by
        a word, add, sub and lea of an immediate), or None where it moves it by what is not known (leave, a move)."""
        mnemonic = instruction.mnemonic
        operands = instruction.operands
        if re.match(r"^push(f)?q?$", mnemonic):
            return -8
        if re.match(r"^pop(f)?q?$", mnemonic):
            return None if operands and cls.register(operands[0]) == cls.STACK_POINTER else 8
        if mnemonic.startswith(("push", "pop", "leave", "enter")):
            return None
        destinations, _ = cls.destinations(instruction)
        if cls.STACK_POINTER not in destinations:
            return 0
        if re.match(r"^(add|sub)q?$", mnemonic) and operands[0].startswith("$") and (
                immediate := signedOf(operands[0][1:])) is not None:
            return immediate if mnemonic.startswith("add") else -immediate
        if re.match(r"^leaq?$", mnemonic) and (address := cls.ADDRESS.match(operands[0])) is not None and (
                cls.register(address.group(2) or "") == cls.STACK_POINTER and not address.group(3)):
            return signedOf(address.group(1) or "0")
        return None

    @classmethod
    def writeback(cls, instruction):
        """The base register @p instruction's addressing writes back: none on x86-64 (push and pop write the stack
        pointer, which is the stack's whatever it holds)."""
        return None

    # The 16-byte moves of a vector register: GCC copies two spilled words at once through one (movdqa 0xa0(%rsp),
    # %xmm0; movaps %xmm0,0x50(%rsp)).
    VECTOR_MOVES = re.compile(r"^v?mov(dq[au]|[au]ps|[au]pd)$")

    @classmethod
    def slotTransfers(cls, instruction, valueOf):
        """{destination: source} of what @p instruction moves between registers and the stack pointer's slots
        (slotKey()) that its row of the transfer table does not (Isa.operation()), by what the registers hold
        (@p valueOf). A source is a key, ("pair", slot, slot) for the two words a vector register is loaded with, or
        ("half", register, n) for the nth of a vector register's two words (("slots", first, second)). On x86-64,
        whose spills and reloads of one word are copies of k(%rsp), only the 16-byte vector moves, from or to
        k(%rsp) or a register holding a stack address, and a word's move through such a register (a callee's load
        of its stack argument through lea 0x50(%rsp))."""
        operands = instruction.operands
        if not (cls.VECTOR_MOVES.match(instruction.mnemonic) or re.match(r"^movq?$", instruction.mnemonic)) or (
                len(operands) != 2):
            return {}
        def offsetOf(operand):
            if (address := cls.ADDRESS.match(operand)) is None or address.group(3) or not address.group(2):
                return None
            base = cls.register(address.group(2))
            holder = ("frameAt", 0) if base == cls.STACK_POINTER else valueOf(base)
            return holder[1] + signedOf(address.group(1) or "0") if holder[0] == "frameAt" else None
        source, destination = operands
        if re.match(r"^movq?$", instruction.mnemonic):
            # A word moved through a register holding a stack address (k(%rsp) itself is the row's copy).
            def through(operand):
                address = cls.ADDRESS.match(operand)
                return None if address is None or cls.register(address.group(2) or "") in (
                    None, cls.STACK_POINTER) else offsetOf(operand)
            wide = {operand[1:] for operand in operands if cls.ALIASES.get(operand[1:]) == operand[1:]}
            if destination[1:] in wide and (offset := through(source)) is not None:
                return {destination[1:]: slotKey(offset)}
            if source[1:] in wide and (offset := through(destination)) is not None:
                return {slotKey(offset): source[1:]}
            return {}
        if re.match(r"^%xmm\d+$", destination) and (offset := offsetOf(source)) is not None:
            return {destination[1:]: ("pair", slotKey(offset), slotKey(offset + 8))}
        if re.match(r"^%xmm\d+$", source) and (offset := offsetOf(destination)) is not None:
            return {slotKey(offset): ("half", source[1:], 0), slotKey(offset + 8): ("half", source[1:], 1)}
        return {}

    @classmethod
    def frameOffset(cls, instruction):
        """(destination, k, register) where @p instruction computes a register plus k (lea k(%reg), %dst; mov %rsp,
        %dst for 0), which is a stack address where that register holds one, else None."""
        operands = instruction.operands
        if re.match(r"^movq?$", instruction.mnemonic) and len(operands) == 2 and operands[0] == "%rsp" and (
                destination := cls.register(operands[1])) == operands[1][1:]:
            return destination, 0, "rsp"
        if not re.match(r"^leaq?$", instruction.mnemonic) or len(operands) != 2 or (
                address := cls.ADDRESS.match(operands[0])) is None or address.group(3) or not address.group(2):
            return None
        destination = cls.register(operands[1])
        return (destination, signedOf(address.group(1) or "0"), cls.register(address.group(2))) if (
            destination == operands[1][1:]) else None

    @classmethod
    def accesses(cls, instruction):
        """The address registers of every memory operand @p instruction accesses (lea and nop access none), each with
        the set of those that are an index scaled past 1."""
        if instruction.mnemonic.startswith(("lea", "nop", "prefetch")) or cls.isCall(instruction):
            return []
        return [(registers, cls.scaledIndex(operand)) for operand in instruction.operands
                if (registers := cls.addressRegisters(operand)) is not None]

    @classmethod
    def scaledIndex(cls, operand):
        """{the index register} of the memory operand @p operand where its scale is past 1, an empty set otherwise."""
        parts = cls.MEMORY.search(operand).group(1).split(",")
        return {cls.register(parts[1])} if len(parts) == 3 and parts[2] not in ("", "1") else set()


class AArch64:
    """AArch64 as objdump prints it: the destination is the first operand."""

    name = "aarch64"
    ARGUMENTS = tuple(f"x{number}" for number in range(8))
    RESULTS = ("x0", "x1")
    RESULT_ADDRESS = "x8"
    # Arguments a result returned in memory takes before the first: none, its pointer is x8.
    RESULT_POINTER = 0
    # bl leaves the return address in x30: the callee's stack arguments are where the caller's stack pointer is.
    RETURN_ADDRESS_BYTES = 0
    # A branch's relocation (JUMP26, CONDBR19, CALL26) is relative to the branch itself: its addend is the target.
    BRANCH_ADDEND = 0
    CLOBBERED = {f"x{number}" for number in range(19)}
    STACK = ("sp", "x29")
    # The transfer table's rows (X86.ROWS): a register's copy, its sign spread (asr by 63), its complement, and,
    # bic (a & ~b), an offset added, a select and csetm (all ones where the condition holds).
    ROWS = ((r"^mov$", "copy"), (r"^asr$", "spread"), (r"^mvn$", "not"), (r"^ands?$", "and"), (r"^bics?$", "bic"),
            (r"^orr$", "or"), (r"^adds?$", "combine"), (r"^subs?$", "subtract"), (r"^cs(el|inv|neg|inc)$", "select"),
            (r"^csetm$", "condition"))
    CONDITIONS = {"mi": "negative", "lt": "negative", "pl": "nonnegative", "ge": "nonnegative", "lo": "below",
                  "cc": "below", "hs": "notbelow", "cs": "notbelow", "hi": "above", "ls": "notabove"}
    SETS_FLAGS = re.compile(r"^(cmp|cmn|tst|adds|subs|ands|bics|negs|adcs|sbcs|ngcs)$")
    # What leaves the flags as they were (X86.KEEPS_FLAGS): the data processing, moves, loads, stores, selects,
    # branches and barriers without an S suffix. Anything else leaves them unknown: ccmp, fcmp and msr nzcv among it.
    KEEPS_FLAGS = re.compile(r"^(mov[nkz]?|mvn|movi|fmov|ldu?r[bh]?|ldurs?[bhw]?|ldrs[bhw]|ld[ap]?[xr][rbhp]?|"
                             r"ldn?p|ldar[bh]?|ldapu?r[bh]?|ld[1-4]r?|st[lu]?r[bh]?|stl?xr[bh]?|stl?xp|stn?p|st[1-4]|"
                             r"add|sub|and|orr|orn|eor|eon|bic|neg|ngc|adc|sbc|asrv?|lsrv?|lslv?|rorv?|[su]bfx|[su]bfiz|"
                             r"bfi|bfxil|bfm|[su]bfm|extr|mul|madd|msub|mneg|[su]mull|[su]maddl|[su]msubl|[su]mulh|"
                             r"[su]div|cs(el|inc|inv|neg)|cset|csetm|cinc|cinv|cneg|adrp?|[su]xt[bhw]|rev(16|32)?|"
                             r"clz|cls|rbit|nop|b|bl|blr|br|ret|cbn?z|tbn?z|prfu?m|hint|bti|pac[a-z0-9]*|aut[a-z0-9]*|"
                             r"xpaclri|dmb|dsb|isb|mrs|dup|ins|umov|smov|movi|f(add|sub|mul|div|abs|neg|sqrt|max|min|"
                             r"maxnm|minnm|cvt[a-z]*|madd|msub|nmadd|nmsub|rint[a-z]*|csel)|[su]cvtf|"
                             r"swpa?l?[bh]?|casa?l?[bh]?|ld(add|clr|eor|set|smax|smin|umax|umin)a?l?[bh]?)$")
    CLOBBERS_FLAGS = re.compile(r"^(ccmp|ccmn|fcmpe?|fccmpe?|msr|setf8|setf16|rmif|cfinv|axflag|xaflag)$")
    STORES = re.compile(r"^(st[a-z0-9]*)$")
    LOADS = re.compile(r"^(ld[a-z0-9]*)$")
    NO_DESTINATION = re.compile(r"^(cmp|cmn|tst|ccmp|ccmn|fcmp[e]?|nop|prfm|prfum|hint|bti|brk|dmb|dsb|isb)$")
    READS_DESTINATION = re.compile(r"^(movk|bfi|bfxil|bfm|ins|mov\.)$")
    MEMORY = re.compile(r"\[([^\]]*)\]")
    REGISTER = re.compile(r"^([xwvqdshb])(\d+)$")
    # A load of one register (X86.LOADS); the pair, exclusive, acquiring and atomic loads are not understood.
    SINGLE_LOADS = re.compile(r"^(ldu?r(b|h|sb|sh|sw)?|ldapu?r|ldar)$")
    # The stores that write a register too: the exclusive ones' status.
    STATUS_STORES = re.compile(r"^stl?x")
    STACK_POINTER = "sp"
    STATIC_POINTER = None
    IMPLICIT_WRITES = ()
    # The atomic accesses, which store a register as well as load one.
    ATOMICS = re.compile(r"^(swp|cas|ld(add|clr|eor|set|smax|smin|umax|umin))")

    @classmethod
    def register(cls, operand):
        """The canonical name (xN, vN, sp) of the register @p operand is, or None; the zero register is none."""
        name = operand.split()[0].rstrip(",") if operand else ""
        name = name.split(".")[0]
        if name in ("sp", "wsp"):
            return "sp"
        match = cls.REGISTER.match(name)
        if not match:
            return None
        return f"x{match.group(2)}" if match.group(1) in "xw" else f"v{match.group(2)}"

    @classmethod
    def addressRegisters(cls, operand):
        match = cls.MEMORY.search(operand)
        if not match:
            return None
        return [register for part in splitOperands(match.group(1), "[")
                if (register := cls.register(part)) is not None]

    @classmethod
    def pointerFlow(cls, instruction):
        """X86.pointerFlow(). A load's writeback ([x0, #16]! and [x0], #16) adds a constant to its base register,
        which keeps what it is; a pair's load (ldp) is a single load's twice; any other instruction with a memory
        operand, an atomic one among them, is not understood."""
        mnemonic = instruction.mnemonic
        operands = instruction.operands
        if cls.STORES.match(mnemonic):
            return ("unknown",) if cls.STATUS_STORES.match(mnemonic) else ("none",)
        if (cls.NO_DESTINATION.match(mnemonic) or cls.isCall(instruction) or cls.control(instruction) != ("next",)
                or not operands):
            return ("none",)
        memory = cls.memoryIndex(instruction)
        if memory is None:
            return ("constant",) if cls.zeroes(instruction) else ("derived", [])
        if cls.SINGLE_LOADS.match(mnemonic) and memory == 1:
            return ("load", cls.addressRegisters(operands[1]))
        if mnemonic in ("ldp", "ldnp") and memory == 2:
            # A pair's load: both registers are what is loaded through its address, as a single load's is.
            return ("load", cls.addressRegisters(operands[2]))
        return ("unknown",)

    @classmethod
    def stored(cls, instruction):
        """X86.stored(): a store's, an exclusive one's status register among them, and an atomic access's."""
        memory = cls.memoryIndex(instruction)
        if memory is None or not (cls.STORES.match(instruction.mnemonic) or cls.ATOMICS.match(instruction.mnemonic)):
            return None
        return cls.named(*instruction.operands[:memory]), cls.addressRegisters(instruction.operands[memory])

    @classmethod
    def named(cls, *operands):
        """X86.named(), a register list's ({v0.d, v1.d}[0]) every register among them."""
        return [register for operand in operands
                for part in (operand.strip("{}").split("}")[0].replace("-", ",").split(",") if operand.startswith("{")
                             else [operand])
                if (register := cls.register(part.strip())) is not None]

    # A stack pointer's slot: [sp] or [sp, #k], not written back.
    SP_SLOT = re.compile(r"^\[sp(?:, #(-?(?:0x)?[0-9a-f]+))?\]$")

    @classmethod
    def stackSlot(cls, operand):
        """X86.stackSlot(): a slot off the stack pointer ([sp, #24]) by its offset (slotKey()), so that stores that
        overlap it are seen; none where the address is written back ([sp, #-16]!), as the stack pointer moves. One
        off the frame pointer or any other stack address is its offset from the stack pointer, by what the register
        holds (slotTransfers())."""
        if (match := cls.SP_SLOT.match(operand)) is not None:
            return slotKey(signedOf(match.group(1) or "0"))
        return None

    # The bytes a register of each prefix holds, as a store writes it.
    REGISTER_BYTES = {"x": 8, "d": 8, "w": 4, "s": 4, "h": 2, "b": 1, "q": 16}

    # The loads and stores of whole x registers slotTransfers() follows: one register, or a pair 8 bytes apart.
    SLOT_MOVES = {"ldr": False, "ldur": False, "ldp": False, "str": True, "stur": True, "stp": True}

    @classmethod
    def slotTransfers(cls, instruction, valueOf):
        """X86.slotTransfers(): an x register, or a pair of them, stored to or loaded from a stack address ([sp, #16],
        or [x29, #-24] where x29 holds ("frameAt", j)), each register to or from its own slot, 8 bytes apart. The
        zero register's store is none: what it writes no register holds (Isa.storedSlot() loses the slots)."""
        operands = instruction.operands
        storing = cls.SLOT_MOVES.get(instruction.mnemonic)
        count = 2 if instruction.mnemonic.endswith("p") else 1
        if storing is None or len(operands) != count + 1 or not all(
                operand.startswith("x") for operand in operands[:count]) or (
                address := cls.REGISTER_ADDRESS.match(operands[-1].replace("[sp", "[x31"))) is None:
            return {}
        base = address.group(1)
        holder = ("frameAt", 0) if base == "x31" else valueOf(base)
        registers = [cls.register(operand) for operand in operands[:count]]
        if holder[0] != "frameAt" or None in registers:
            return {}
        offset = holder[1] + signedOf(address.group(2) or "0")
        pairs = [(register, slotKey(offset + 8 * index)) for index, register in enumerate(registers)]
        return {slot: register for register, slot in pairs} if storing else dict(pairs)

    @classmethod
    def decode(cls, mnemonic, operandText, relocations):
        operandText = operandText.split("//")[0].split("<")[0].strip()
        return Instruction(mnemonic, splitOperands(operandText, "["), relocations)

    @classmethod
    def control(cls, instruction):
        mnemonic = instruction.mnemonic
        if mnemonic in ("ret", "br", "braa", "brab", "eret", "brk", "udf"):
            return ("stop",)
        target = None
        if instruction.operands:
            found = re.match(r"^(?:0x)?([0-9a-f]+)$", instruction.operands[-1])
            target = int(found.group(1), 16) if found else None
        if mnemonic == "b":
            return ("jump", target) if target is not None else ("stop",)
        if mnemonic.startswith("b.") or mnemonic in ("cbz", "cbnz", "tbz", "tbnz"):
            return ("branch", target) if target is not None else ("next",)
        return ("next",)

    @classmethod
    def isCall(cls, instruction):
        return instruction.mnemonic in ("bl", "blr", "blraa", "blrab")

    @classmethod
    def callTarget(cls, instruction):
        """X86.callTarget(): a bl without a relocation, to an address of its own section."""
        if instruction.relocations or instruction.mnemonic != "bl" or not instruction.operands:
            return None
        found = re.match(r"^(?:0x)?([0-9a-f]+)(?: <|$)", instruction.operands[0])
        return int(found.group(1), 16) if found else None

    @classmethod
    def isIndirectJump(cls, instruction):
        return instruction.mnemonic in ("br", "braa", "brab")

    @classmethod
    def memoryIndex(cls, instruction):
        return next((index for index, operand in enumerate(instruction.operands) if operand.startswith("[")), None)

    @classmethod
    def destinations(cls, instruction):
        mnemonic = instruction.mnemonic
        operands = instruction.operands
        if (not operands or cls.NO_DESTINATION.match(mnemonic) or cls.STORES.match(mnemonic) or cls.isCall(instruction)
                or cls.control(instruction) != ("next",)):
            if cls.STORES.match(mnemonic):
                memory = cls.memoryIndex(instruction)
                slot = cls.stackSlot(operands[memory]) if memory is not None else None
                return ([slot], True) if slot else ([], True)
            return [], True
        if cls.LOADS.match(mnemonic):
            memory = cls.memoryIndex(instruction)
            return [register for operand in operands[:memory] if (register := cls.register(operand))], True
        destination = cls.register(operands[0])
        if destination is None:
            return [], True
        return [destination], not cls.READS_DESTINATION.match(mnemonic)

    @classmethod
    def sources(cls, instruction):
        mnemonic = instruction.mnemonic
        operands = instruction.operands
        if cls.STORES.match(mnemonic):
            memory = cls.memoryIndex(instruction)
            return [register for operand in operands[:memory] if (register := cls.register(operand))]
        if cls.LOADS.match(mnemonic):
            memory = cls.memoryIndex(instruction)
            slot = cls.stackSlot(operands[memory]) if memory is not None else None
            return [slot] if slot else []
        return [register for operand in operands[1:] if (register := cls.register(operand))]

    @classmethod
    def zeroes(cls, instruction):
        operands = instruction.operands
        return (instruction.mnemonic in ("eor", "sub") and len(operands) == 3
                and cls.register(operands[1]) is not None and cls.register(operands[1]) == cls.register(operands[2]))

    @classmethod
    def term(cls, operand, shift=None):
        """X86.term(), the zero register a constant, and a register shifted by @p shift: ("spread", name) where the
        shift spreads its sign (asr #63, folded into its use: bic x2, x9, x10, asr #63), ("scaled", name) where it
        shifts left, ("shifted", name) for any other."""
        if operand in ("xzr", "wzr"):
            return ("constant", 0)
        if operand.startswith("#"):
            return ("constant", signedOf(operand) if shift is None else None)
        if (register := cls.register(operand)) is None:
            return ("memory",)
        if shift is None:
            return ("register", register)
        if shift == "asr #63" and operand.startswith("x"):
            return ("spread", register)
        return ("scaled" if shift.startswith("lsl #") else "shifted", register)

    @classmethod
    def operation(cls, instruction):
        """X86.operation(): the destination is the first operand, a select's condition its last, and the csinv,
        csneg and csinc selects choose their second source transformed."""
        mnemonic = instruction.mnemonic
        operands = instruction.operands
        kind = next((kind for pattern, kind in cls.ROWS if re.match(pattern, mnemonic)), None)
        if kind is None or not operands or (destination := cls.register(operands[0])) is None:
            return None
        wide = operands[0].startswith("x") and all(operand.startswith(("x", "sp")) for operand in operands
                                                   if cls.register(operand))
        shapes = {"copy": (2,), "spread": (3,), "not": (2,), "and": (3, 4), "bic": (3, 4), "or": (3, 4),
                  "combine": (3, 4), "subtract": (3, 4), "select": (4,), "condition": (2,)}
        if len(operands) not in shapes[kind] or (kind == "spread" and operands[2] != "#63"):
            return None
        condition = cls.CONDITIONS.get(operands[-1]) if kind in ("select", "condition") else None
        if kind == "condition":
            return kind, destination, wide, [], condition
        if kind == "select":
            chosen = cls.term(operands[2])
            return kind, destination, wide, [cls.term(operands[1]),
                                             chosen if mnemonic == "csel" else ("transformed", chosen)], condition
        sources = [cls.term(operands[1])]
        if kind == "copy" and operands[0].startswith("w") and sources[0][0] == "constant" and sources[0][1] is not None:
            # A move to a w register zero-extends: the x register holds the immediate's low 32 bits.
            return kind, destination, True, [("constant", sources[0][1] & 0xFFFFFFFF)], condition
        if len(operands) > 2:
            sources.append(cls.term(operands[2], operands[3] if len(operands) == 4 else None))
        return kind, destination, wide, sources, condition

    @classmethod
    def flagsEffect(cls, instruction):
        """X86.flagsEffect(): only the S-suffixed operations and the comparisons set them, and an instruction known
        to keep them (KEEPS_FLAGS) keeps them; any other leaves them unknown."""
        mnemonic = instruction.mnemonic.split(".")[0] if not instruction.mnemonic.startswith("b.") else "b"
        if cls.isCall(instruction) or cls.CLOBBERS_FLAGS.match(mnemonic):
            return None
        if cls.SETS_FLAGS.match(mnemonic):
            return "set"
        return "keep" if cls.KEEPS_FLAGS.match(mnemonic) else None

    @classmethod
    def flagTerms(cls, instruction):
        """X86.flagTerms(): cmp a, b is a - b, tst of a register with itself its value, and adds, subs and ands their
        result."""
        operands = instruction.operands
        mnemonic = instruction.mnemonic
        if mnemonic == "cmp" and len(operands) == 2:
            return ("difference", cls.term(operands[0]), cls.term(operands[1]))
        if mnemonic == "tst" and len(operands) == 2 and operands[0] == operands[1]:
            return ("value", cls.term(operands[0]))
        return ("result",) if mnemonic in ("adds", "subs", "ands") else None

    @classmethod
    def fieldLoads(cls, instruction):
        """X86.fieldLoads(): ldr of an x register, or ldp of two (the second 8 bytes past the first), from [xN] or
        [xN, #offset], neither indexed nor written back."""
        operands = instruction.operands
        count = {"ldr": 1, "ldur": 1, "ldar": 1, "ldapr": 1, "ldp": 2}.get(instruction.mnemonic)
        if count is None or len(operands) != count + 1 or not all(operand.startswith("x")
                                                                    for operand in operands[:count]):
            return {}
        parts = splitOperands(operands[-1].strip("[]"), "[")
        if operands[-1].endswith("!") or not operands[-1].endswith("]") or len(parts) > 2 or (
                len(parts) == 2 and not parts[1].startswith("#")):
            return {}
        offset = signedOf(parts[1]) if len(parts) == 2 else 0
        return {cls.register(operand): (offset + 8 * index, cls.register(parts[0]))
                for index, operand in enumerate(operands[:count])}

    @classmethod
    def frameOffset(cls, instruction):
        """X86.frameOffset(): mov x0, sp (0), add x0, x29, #k (k) and sub x0, sp, #k (-k)."""
        operands = instruction.operands
        if not operands or not operands[0].startswith("x") or (destination := cls.register(operands[0])) is None:
            return None
        if instruction.mnemonic == "mov" and len(operands) == 2 and operands[1] == "sp":
            return destination, 0, "sp"
        if instruction.mnemonic in ("add", "sub") and len(operands) == 3 and operands[1].startswith(("x", "sp")) and (
                operands[2].startswith("#")) and (offset := signedOf(operands[2])) is not None:
            return destination, offset if instruction.mnemonic == "add" else -offset, cls.register(operands[1])
        return None

    @classmethod
    def virtualSlot(cls, instruction):
        """X86.virtualSlot(): not read on AArch64 (ldr and blr), which VIRTUAL_RESULTS has no row of."""
        return None

    # A register's address, [x0] or [x0, #k], not written back.
    REGISTER_ADDRESS = re.compile(r"^\[(x\d+)(?:, #(-?(?:0x)?[0-9a-f]+))?\]$")

    @classmethod
    def frameStore(cls, instruction, valueOf):
        """X86.frameStore(): a store through [xN] or [xN, #k] where xN holds ("frameAt", j): j + k."""
        memory = cls.memoryIndex(instruction)
        if memory is None or memory != len(instruction.operands) - 1 or not (
                cls.STORES.match(instruction.mnemonic) or cls.ATOMICS.match(instruction.mnemonic)) or (
                address := cls.REGISTER_ADDRESS.match(instruction.operands[memory])) is None or (
                value := valueOf(address.group(1)))[0] != "frameAt":
            return None
        return value[1] + signedOf(address.group(2) or "0")

    @classmethod
    def storeBytes(cls, instruction):
        """X86.storeBytes(): by the width of the registers stored (strb and strh by the mnemonic), a pair's both;
        None for an exclusive store, whose first register is its status, and any other that names none."""
        mnemonic = instruction.mnemonic
        memory = cls.memoryIndex(instruction)
        if memory is None or not cls.STORES.match(mnemonic) or cls.STATUS_STORES.match(mnemonic) or memory == 0:
            return None
        if mnemonic.endswith("b") or mnemonic.endswith("h"):
            return {"b": 1, "h": 2}[mnemonic[-1]] if mnemonic in ("strb", "strh", "sturb", "sturh", "stlrb",
                                                                  "stlrh") else None
        sizes = [cls.REGISTER_BYTES.get(operand[:1]) for operand in instruction.operands[:memory]]
        return None if None in sizes or mnemonic not in ("str", "stur", "stp", "stnp", "stlr") else sum(sizes)

    @classmethod
    def storedSlot(cls, instruction, valueOf):
        """X86.storedSlot(): the stack pointer's offset a store's [sp, #k] names, or through a register holding a
        stack address (frameStore())."""
        if (offset := cls.frameStore(instruction, valueOf)) is not None:
            return offset
        memory = cls.memoryIndex(instruction)
        if memory is None or not cls.STORES.match(instruction.mnemonic):
            return None
        return slotOffsetOf(slot) if (slot := cls.stackSlot(instruction.operands[memory])) else None

    @classmethod
    def parameterRegisters(cls, parameters, inMemory):
        """X86.parameterRegisters(): a result in memory takes x8, no argument register."""
        return tuple(cls.ARGUMENTS[parameter] for parameter in parameters)

    @classmethod
    def stackDelta(cls, instruction):
        """X86.stackDelta(): add and sub of sp and an immediate, and an address written back to sp ([sp, #-16]! and
        [sp], #16), by their constant."""
        mnemonic = instruction.mnemonic
        operands = instruction.operands
        if cls.writeback(instruction) == cls.STACK_POINTER:
            memory = cls.memoryIndex(instruction)
            if memory < len(operands) - 1:
                return signedOf(operands[-1].lstrip("#")) if operands[-1].startswith("#") else None
            found = re.match(r"^\[sp, #(-?(?:0x)?[0-9a-f]+)\]!$", operands[memory])
            return signedOf(found.group(1)) if found else None
        destinations, _ = cls.destinations(instruction)
        if cls.STACK_POINTER not in destinations:
            return 0
        if mnemonic in ("add", "sub") and len(operands) == 3 and cls.register(operands[1]) == cls.STACK_POINTER and (
                operands[2].startswith("#")) and (immediate := signedOf(operands[2][1:])) is not None:
            return immediate if mnemonic == "add" else -immediate
        return None

    @classmethod
    def writeback(cls, instruction):
        """The base register @p instruction's addressing writes back ([x0, #16]! and [x0], #16), or None."""
        memory = cls.memoryIndex(instruction)
        if memory is None:
            return None
        operands = instruction.operands
        registers = cls.addressRegisters(operands[memory])
        if registers and (operands[memory].endswith("!") or memory < len(operands) - 1):
            return registers[0]
        return None

    @classmethod
    def accesses(cls, instruction):
        if cls.isCall(instruction) or instruction.mnemonic.startswith("prf"):
            return []
        return [(registers, cls.scaledIndex(operand)) for operand in instruction.operands
                if (registers := cls.addressRegisters(operand)) is not None]

    @classmethod
    def scaledIndex(cls, operand):
        """X86.scaledIndex(): [x9, x13, lsl #3] and [x9, w13, sxtw #2] scale x13 past 1."""
        parts = splitOperands(cls.MEMORY.search(operand).group(1), "[")
        return {cls.register(parts[1])} if len(parts) == 3 and re.search(r"#[1-9]", parts[2]) else set()


ISAS = {"x86-64": X86, "aarch64": AArch64}


def parseInstructions(text, isa=X86):
    """{address: Instruction} of a section's disassembly with relocations."""
    instructions = {}
    last = None
    for line in text.splitlines():
        relocation = TRACE_RELOCATION.match(line)
        if relocation and last is not None:
            instructions[last].relocations.append(relocation.group(2))
            continue
        match = INSTRUCTION.match(line)
        if match:
            last = int(match.group(1), 16)
            instructions[last] = isa.decode(match.group(2), match.group(3), [])
    return instructions


def calledSymbol(instruction):
    """The function @p instruction calls by relocation, without its addend; None for an indirect call."""
    for symbol in instruction.relocations:
        return re.split(r"[-+@]", symbol)[0]
    return None


def relocationTarget(relocation):
    """(symbol, addend) of a relocation's symbol text, as objdump prints it: `.text.unlikely+0x394`, `memset-0x4`."""
    match = re.match(r"^(.*?)(?:@\w+)?([+-]0x[0-9a-f]+)?$", relocation)
    return match.group(1), int(match.group(2) or "0", 16)


def isEdgeSymbol(symbol):
    """Whether a branch by relocation against @p symbol stays in its function: a section symbol (the assembler names
    a local target by its section and offset, as GCC's hot/cold split leaves its jumps between .text and
    .text.unlikely) or a function's cold part (*.cold). A branch against any other symbol leaves for that function,
    a tail call."""
    return symbol.startswith(".text") or re.search(r"\.cold(?:\.\d+)?$", symbol) is not None


def calleeOf(instruction):
    """The isoline function @p instruction calls, jumps to or takes the address of, by its relocation; None for
    none. An address taken is a call too: GCC's switch hands runOutOfLine<Id>() to the runStep() it jumps to."""
    symbol = calledSymbol(instruction)
    return symbol if symbol and symbol.startswith("_ZN7isoline") else None


def accessCall(symbol, isa):
    """The argument register of the effective address a call to @p symbol accesses the guest memory at, where
    @p symbol is a function of ACCESS_CALLS; None otherwise."""
    for fragment, position, resultInMemory in ACCESS_CALLS:
        if symbol and fragment in symbol:
            return isa.ARGUMENTS[position + (isa.RESULT_POINTER if resultInMemory else 0)]
    return None


def isIsolineFunction(name):
    """Whether @p name is a function of isoline's own (its clones .part.N, .isra.N and .cold among them)."""
    return name is not None and name.startswith("_ZN7isoline")


class Place:
    """Where a trace is: the code it walks (@p origin names it: an object and a section), its instructions
    ({address: Instruction}), the instruction's address, and the function whose code that is, where known."""

    def __init__(self, origin, instructions, address, function=None):
        self.origin = origin
        self.instructions = instructions
        self.address = address
        self.function = function

    def key(self):
        return (self.origin, self.address)


LABEL = re.compile(r"^([0-9a-f]+) <(\S+)>:$", re.MULTILINE)


class SectionCode:
    """The code a trace walks, from a function that disassembles a section by name (with its relocations): one
    object's sections, as the fixtures give them. A place is found in a section the disassembly names; a symbol of
    no section of its own (a *.cold part) is not found."""

    def __init__(self, disassembleSection, isa=X86):
        self.disassembleSection = disassembleSection
        self.isa = isa
        self.cache = {}
        # bulkProof()'s answers, by symbol.
        self.bulkProofs = {}
        # placeVerdict()'s verdicts of the traces that no recursion cut.
        self.verdicts = {}
        # A loop dispatch's operation entries, by the origin of its function (loopFindings()): entries isEntry() knows
        # as a function's, so that no path falls through from one operation into the next.
        self.operationEntries = {}

    def section(self, name):
        """({address: Instruction}, {address: function}) of the section @p name, both empty where there is none."""
        if name not in self.cache:
            text = self.disassembleSection(name)
            self.cache[name] = (parseInstructions(text, self.isa),
                                {int(address, 16): label for address, label in LABEL.findall(text)})
        return self.cache[name]

    def function(self, name):
        """The Place of the entry of the function in section @p name (.text.<symbol>); None where there is none."""
        instructions, _ = self.section(name)
        if not instructions:
            return None
        symbol = name[len(".text."):] if name.startswith(".text.") else None
        return Place((None, name), instructions, min(instructions), symbol)

    def entryOf(self, origin, address):
        """The Place of the entry of the function of @p origin's section whose code @p address is in, by its label;
        None where no label precedes it."""
        instructions, labels = self.section(origin[1])
        start = max((label for label in labels if label <= address), default=None)
        return None if start is None else Place(origin, instructions, start, labels[start])

    def isEntry(self, origin, address):
        """Whether a function's label of the section of @p origin, or an operation's entry, is at @p address."""
        return address in self.section(origin[1])[1] or address in self.operationEntries.get(origin, ())

    def locate(self, origin, symbol, offset):
        """The Place @p offset into @p symbol (None: the section of @p origin), as a branch or call by relocation or
        a branch past the instructions disassembled names it; None where it is nowhere in the code."""
        if symbol is None:
            name = origin[1]
        elif symbol.startswith("."):
            name = symbol
        else:
            return None
        instructions, labels = self.section(name)
        if offset not in instructions:
            return None
        function = max((address for address in labels if address <= offset), default=None)
        return Place((origin[0], name), instructions, offset, labels.get(function))

    def bulkProof(self, symbol):
        """Why the body of the bulk function @p symbol (UNPROVEN_BULK_CALLS) is not proven bounded by its count
        (boundedBody()), or None where it is."""
        return bulkProofOf(self, symbol)


def bulkProofOf(code, symbol):
    """SectionCode.bulkProof() and ObjectCode.bulkProof(): boundedBody() of the function @p symbol in @p code, by its
    row of UNPROVEN_BULK_CALLS, once per code."""
    if symbol not in code.bulkProofs:
        positions, count = UNPROVEN_BULK_CALLS[symbol]
        place = code.function(f".text.{symbol}")
        code.bulkProofs[symbol] = ("no code found" if place is None else
                                   boundedBody(place, code.isa, positions, count, code.isEntry))
    return code.bulkProofs[symbol]


def codeOf(code, isa=X86):
    """@p code as the code a trace walks: a SectionCode of a function that disassembles a section, or itself."""
    return code if hasattr(code, "locate") else SectionCode(code, isa)


class Verdict:
    """What a trace found: whether a sign select's value forms the address of an access (fed), the accesses through
    the guest memory's base that no select's value forms (unmasked, as messages), whether every path was followed
    within the budget (complete), and the branches and calls whose code was not found (unfollowed, as messages)."""

    def __init__(self, fed=False, unmasked=(), complete=True, unfollowed=()):
        self.fed = fed
        self.unmasked = list(unmasked)
        self.complete = complete
        self.unfollowed = list(unfollowed)

    def merge(self, other):
        self.fed = self.fed or other.fed
        self.unmasked += other.unmasked
        self.complete = self.complete and other.complete
        self.unfollowed += other.unfollowed

    def proves(self):
        """Whether the trace proves the mask: a select feeds an access, no access through the base escapes it, and
        every branch and call was followed."""
        return self.fed and not self.unmasked and self.complete and not self.unfollowed


# The fields a shared row's handler loads its memory's base and size from (traceAccesses(), loadsBase), one row
# per field and ISA: (ISA, offset, value). A load of exactly that offset from what is the interpreter's own pointer,
# through it alone, holds that value. There is no debug information in a release object to read the type from, so
# the offset is the whole identification: a pointer of another type loaded from there would be taken for the base
# or the size, the one assumption these rows make.
LOADED_FIELDS = (
    # SharedLinearMemory::_base (src/isoline/runtime/SharedLinearMemory.hpp), after _type, _strategy, _options,
    # _effectiveMaximumPages, _clamp and _reservation: measured in the clang-release and gcc-release objects of
    # TailCallAtomics.cpp (mov 0x60(%r11),%r10). base() is that plain load.
    ("x86-64", 0x60, BASE),
    # SharedLinearMemory::_length, past _base (8 bytes) and _growth (std::mutex: glibc's pthread_mutex_t, 40 bytes
    # on x86-64): 0x60 + 0x8 + 0x28, measured alike (mov 0x90(%r11),%r14).
    ("x86-64", 0x90, SIZE),
    # _base on AArch64: every field before it has x86-64's size and alignment under LP64. No arm64 build runs this
    # check, so its objects were not read: measured by offsetof() in a TU cross-compiled with clang
    # --target=aarch64-linux-gnu against a Debian trixie sysroot (glibc, libstdc++ 14), which gave x86-64's 0x60 and
    # 0x90 on the host's target alike.
    ("aarch64", 0x60, BASE),
    # _length on AArch64: glibc's pthread_mutex_t is 48 bytes there, so 0x60 + 0x8 + 0x30, measured alike.
    ("aarch64", 0x98, SIZE),
)

# Pointers a trace that loads its memory's base identifies on the way to an unshared memory's bytes: safe as POINTER
# is, and known by what is loaded through them (CHAINED_FIELDS, VIRTUAL_RESULTS).
STORAGE = ("pointer", "storage")
VTABLE = ("pointer", "vtable")
# A shared memory (MemoryInstance::_shared, a SharedLinearMemory*): its fields are LOADED_FIELDS'.
SHARED = ("pointer", "shared")
# A table (runtime::TableInstance, Store::table()'s result, REGISTER_RESULTS), the end of its elements, and their
# size in bytes, the end less the base (DIFFERENCES): the interpreter's own, safe as POINTER is.
TABLE = ("pointer", "table")
TABLE_END = ("pointer", "tableEnd")
TABLE_BYTES = ("pointer", "tableBytes")
CHAINED_FIELDS = (
    # MemoryInstance::_memory (src/isoline/runtime/Store.hpp), the std::unique_ptr<ILinearMemory> after type: 0x28
    # on x86-64 and AArch64 alike, measured by offsetof() as LOADED_FIELDS' AArch64 rows were (its _shared is 0x40,
    # the pointer LOADED_FIELDS' rows load through). Loaded through any pointer: what makes it the storage is that
    # the trace then loads its vtable and calls bytes() through it.
    ("x86-64", POINTER, 0x28, STORAGE),
    ("aarch64", POINTER, 0x28, STORAGE),
    # Its vtable pointer, the storage's first word (Itanium C++ ABI).
    ("x86-64", STORAGE, 0x0, VTABLE),
    ("aarch64", STORAGE, 0x0, VTABLE),
    # MemoryInstance::_shared (0x40, measured alike), and through it the shared memory's base and size: what a trace
    # that identifies its base finds of a shared memory, where a shared row's loads them by LOADED_FIELDS alone.
    ("x86-64", POINTER, 0x40, SHARED),
    ("aarch64", POINTER, 0x40, SHARED),
    *((name, SHARED, offset, value) for name, offset, value in LOADED_FIELDS),
    # TableInstance::_elements, a std::vector<Ref> (libstdc++: begin, end, capacity) after type: 0x30 on x86-64 and
    # AArch64 alike, measured by offsetof(). Its elements are the table's base; their end less it, their bytes.
    ("x86-64", TABLE, 0x30, BASE),
    ("aarch64", TABLE, 0x30, BASE),
    ("x86-64", TABLE, 0x38, TABLE_END),
    ("aarch64", TABLE, 0x38, TABLE_END),
)
# The calls whose result in registers (Isa.RESULTS) a trace that loads its base knows, by a fragment of their symbol.
REGISTER_RESULTS = (
    # Store::table(TableAddr): the TableInstance&.
    ("7runtime5Store5tableEj", (TABLE,)),
)
# What a difference of two of the interpreter's pointers is (subtracted()): {(minuend, subtrahend): difference}.
DIFFERENCES = {(TABLE_END, BASE): TABLE_BYTES}
# The element counts a shift right of bytes makes (TRANSFERS' "narrow"): {(bytes, k): items left counted in elements
# of 2^k bytes}. A table's elements are runtime::Ref, 16 bytes on both ISAs (sizeof(), measured with the offsets
# above). The count is the size, items left after nothing, that names its scale (("scale", k)): what is masked by
# items left after a guest value counted so is that value in elements (("in", k, site), elementSites()), and only it
# may be scaled to bytes by the same k ("widen"), once.
ELEMENT_COUNTS = {(TABLE_BYTES, 4): ("left", frozenset({("scale", 4)}))}
# The virtual calls whose results the trace knows (Isa.virtualSlot()): ILinearMemory::bytes()
# (src/isoline/runtime/LinearMemory.hpp), the vtable's third slot after the two destructors, returns the storage's
# std::span<std::byte>, its data in the first result register and its size in the second (MemoryInstance::
# unsharedBytes()).
VIRTUAL_RESULTS = (
    ("x86-64", VTABLE, 0x10, (BASE, SIZE)),
)

# The calls whose result, returned in memory through Isa.RESULT_ADDRESS to the stack, the trace knows the size and
# fields of, by a fragment of their symbol; sizes measured by sizeof() on x86-64 and AArch64 alike (LP64).
CALL_RESULTS = (
    # runtime::atomicMemoryOf() returns an AtomicMemory (src/isoline/runtime/AtomicExecution.hpp): base at 0,
    # length at 8, sharing at 16.
    ("7runtime14atomicMemoryOfE", 0x18, {0x0: BASE, 0x8: SIZE}),
    # runtime::checkAtomicAddress() returns a std::expected<uint64_t, Trap>: the guest's address, nothing known.
    ("7runtime18checkAtomicAddressE", 0x20, {}),
    # runtime::PollGate::pollApart() and bulkOperation()'s poll return a std::expected<void, Trap>.
    ("7runtime8PollGate9pollApartE", 0x20, {}),
    ("13bulkOperationI", 0x20, {}),
)

# What calls write through their reference parameters, by a fragment of their symbol: whether their result is
# returned in memory (Isa.parameterRegisters()), how many parameters they take (a member function's this is the
# first), {parameter index: bytes written} (0 for a reference to const), and {(parameter index, field): bytes written}
# through a pointer the object a parameter points to holds at that field (a lambda's capture by reference). What the
# caller hands them of its stack past those bytes stays known (traceAccesses()); an argument register past their
# parameters is none. A stack address held anywhere else on the stack they reach, or stored past it, is written wholly.
WRITTEN_PARAMETERS = (
    # runtime::checkAtomicAddress(AtomicAddressUse, AtomicMemory const&, uint64_t, uint64_t, uint32_t).
    ("7runtime18checkAtomicAddressE", True, 5, {1: 0}, {}),
    # runtime::PollGate::pollApart(PollSite, uint64_t& stepsLeft): the countdown.
    ("7runtime8PollGate9pollApartE", True, 3, {2: 8}, {}),
    # bulkOperation()'s poll, [&context, &stepsLeft]() const: it writes the countdown its second capture names.
    ("13bulkOperationI", True, 1, {0: 0}, {(0, 8): 8}),
)

# The fields of interpreter::State (src/isoline/interpreter/Context.hpp) a loop dispatch loads from the State its
# entry is given (loopEntry()), by offset: pc, fp, context, memory0, memory0Size, every one 8 bytes on LP64. They are
# the loop's counterpart of a handler's arguments (handlerEntry()).
STATE_FIELDS = {0x0: POINTER, 0x8: FRAME, 0x10: POINTER, 0x18: BASE, 0x20: SIZE}


def isBase(value):
    """Whether @p value is the base, itself or offset by a constant (BASE, OFFSET_BASE)."""
    return value in (BASE, OFFSET_BASE)


def reachesBase(value):
    """Whether @p value is an address of the memory no mask bounds by itself: the base, offset or computed from
    (BASED), or a granule's address (("maskedAt", ...)), which only granuleMasked() proves, for a bulk call."""
    return isBase(value) or value == BASED or (value is not None and value[0] == "maskedAt")


def isSafe(value):
    """Whether @p value is the interpreter's own (POINTER, FRAME, STATE, a constant a register was moved, a counter)."""
    return value in (POINTER, STATE) or isFrame(value) or constantOf(value) is not None or (
        value is not None and value[0] in ("counter", "pointer", "fieldAt"))


def isFrame(value):
    """Whether @p value is an address of the frame or the stack: FRAME, ("frameAt", k), the stack pointer's plus k, or
    ("pointee", fields), a callee's view of its caller's stack at such an address (calleeArguments())."""
    return value is not None and value[0] in ("frame", "frameAt", "pointee")


SLOT_OFFSET = re.compile(r"^slot:(-?(?:0x)?[0-9a-f]*)\(%rsp\)$")


# The key of the lowest stack address a path stored past its slots (traceAccesses()): ("frameAt", k), or after a join
# anything else, which is every address.
ESCAPED = "escaped"


# The bytes a stack slot traceAccesses() keeps a value of holds: a general-purpose register's spill.
SLOT_BYTES = 8


def slotOffsetOf(key):
    """The stack pointer's offset of the stack slot @p key names, or None (a slot off the frame pointer, a register)."""
    return signedOf(match.group(1) or "0") if (match := SLOT_OFFSET.match(key)) else None


def slotKey(offset):
    """The key of the stack slot at the stack pointer plus @p offset, as Isa.stackSlot() names it."""
    return f"slot:{'-' if offset < 0 else ''}{hex(abs(offset)) if offset else ''}(%rsp)"


def movedStack(values, delta, written):
    """@p values once the stack pointer moved by @p delta: each slot is named by its offset from the new stack
    pointer, delta less, and each stack address held is delta less past it. A slot the move leaves below the stack
    pointer (popped) is none, as is one it allocates (pushed) that @p written, the instruction's own stores, does not
    name: its old value is not what the push stored."""
    moved = {}
    for key, value in values.items():
        if value is not None and value[0] == "frameAt":
            value = ("frameAt", value[1] - delta)
        if (offset := slotOffsetOf(key)) is None:
            moved[key] = value
        elif 0 <= offset - delta < STACK_SPAN and (offset >= 0 or key in written):
            moved[slotKey(offset - delta)] = value
    return moved


# How far past the stack pointer a slot is followed once it moves (movedStack()): past it, none is. A frame is far
# smaller; the bound is for the paths a trace follows that the code cannot take, round a loop that pushes more than
# it pops (the stack's depth is fixed at each instruction), which would name ever more slots.
STACK_SPAN = 0x400


def pointeeOf(offset, values):
    """What a callee given the caller's stack pointer plus @p offset sees there: ("pointee", {(field, value)}) of the
    caller's stack slots at and past it (@p values, {key: value}), whose fields it loads (traceAccesses())."""
    fields = set()
    for key, value in values.items():
        if (slotOffset := slotOffsetOf(key)) is not None and value != UNKNOWN and 0 <= slotOffset - offset < POINTEE_SPAN:
            fields.add((slotOffset - offset, value))
    return ("pointee", frozenset(fields))


# How far past the stack pointer a caller's slots are its callee's stack arguments (traceAccesses()): a span the
# rows' callees pass in memory (copySegment()'s target span, trap code and poll) fit in.
STACK_ARGUMENTS = 0x40
# How far past a stack address handed to a callee its caller's slots are the callee's fields: a State's span.
POINTEE_SPAN = 0x40


def isGuest(value):
    return value is not None and value[0] == "guest"


def isMasked(value):
    """Whether @p value is a mask's (("masked", site, sites))."""
    return value is not None and value[0] == "masked"


def masking(sites, value):
    """The mask's value of the guest's @p value, made by a mask of the items left after @p sites (which name it)."""
    return ("masked", value[1], sites)


def sitesOf(value):
    """The sites @p value is bounded by: a left's, or its sign spread's; or those a sum adds."""
    return value[1] if value is not None and value[0] in ("left", "spread", "notspread", "sum") else None


def isGuestOf(value, sites):
    """Whether @p value is a guest value defined at one of @p sites: one that their items left bound."""
    return isGuest(value) and value[1] in sites


def maskOfAnd(values, safes, flags, condition):
    """a & b: a subset of the bits of either, so the mask's value where either is; and the guest's value with the
    complement of the sign spread of its own items left (rangeMask()'s arithmetic as GCC keeps it: sar, not, and)."""
    for value in values:
        if isMasked(value):
            return value
    first, second = values
    for value, other in ((first, second), (second, first)):
        if other is not None and other[0] == "notspread" and isGuestOf(value, other[1]):
            return masking(other[1], value)
    return None


def maskOfBic(values, safes, flags, condition):
    """a & ~b: a subset of a's bits, so the mask's value where a is; and the guest's value with the sign spread of its
    own items left cleared (asr and bic, or bic with the spread folded into its shifted operand)."""
    value, cleared = values
    if isMasked(value):
        return value
    return masking(cleared[1], value) if cleared is not None and cleared[0] == "spread" and isGuestOf(
        value, cleared[1]) else None


def maskOfSelect(values, safes, flags, condition):
    """A select on the sign of the items left after a guest's values (the flags'), choosing a safe value or the mask's
    where they are negative and one of those guest values where they are not, is the mask (cmovns, csel ..., mi).
    A select on a comparison's unsigned order (the flags' ("compared", a, b), cmov[b|ae|a|be], csel ..., lo|hs|hi|ls)
    is the mask's where each value it may choose is, or is a constant the order proves no greater than the mask's
    value it was compared with: std::min() of a masked count and a granule's. A constant is the interpreter's (safe
    as an address), so all it adds is that a count stays within the masked one.
    Any other is the mask's only where every source is, and none of TRANSFERS otherwise."""
    if condition in SIGN_CONDITIONS and (sites := sitesOf(flags)) is not None and flags[0] == "left":
        chosen = 0 if condition == "negative" else 1
        kept = values[1 - chosen]
        if (safes[chosen] or isMasked(values[chosen])) and (isGuestOf(kept, sites) or (
                kept is not None and kept[0] == "sum" and kept[1] <= sites and ORED not in sites)):
            # A sum's items left are its size less every term (subtracted()): where they are not negative, the sum
            # fits too. Its mask is named by its terms.
            # Where it may choose another mask's value, it is bounded only by what both masks bound, linked to neither.
            return masking(sites, values[1 - chosen]) if safes[chosen] else (
                "masked", None, sites & values[chosen][2])
    if condition in ORDERS and flags is not None and flags[0] == "compared":
        _, first, second = flags
        bound = next((value for value in (first, second) if isMasked(value) or isRest(value)), None)
        def bounded(value, relation):
            # On a path where first >= second, second is no greater than first, and the other way round: the bound
            # itself, or a constant on the path where it is the lower.
            low, high = (second, first) if relation == "greater" else (first, second)
            return value == bound or value == low and constantOf(low) is not None and high == bound
        if bound is not None and all(bounded(value, relation) for value, relation in zip(values, ORDERS[condition])):
            return bound if isMasked(bound) else ("atMost", bound[1], bound[2])
    return values[0] if isMasked(values[0]) and all(value == values[0] for value in values) else None


# The sign conditions (Isa.CONDITIONS), and the unsigned orders with how the first compared value relates to the
# second where each holds and where it does not ("greater": no less; "less": no greater).
SIGN_CONDITIONS = ("negative", "nonnegative")
ORDERS = {"below": ("less", "greater"), "notbelow": ("greater", "less"), "above": ("greater", "less"),
          "notabove": ("less", "greater")}


def constantOf(value):
    """The number of a constant term, or None."""
    return value[1] if value is not None and value[0] == "constant" else None


def combined(values, safes, flags, condition):
    """An offset added (add, lea): to the mask's value, the base, a safe value or the mask's keeps it the mask's, as the
    masked address is formed from the base; the base offset by a constant stays the base; and items left less a
    constant (add $-W, lea -W(room)) are items left of the same values, the fewer."""
    maskeds = [value for value in values if isMasked(value)]
    if len(maskeds) == 1 and all(isMasked(value) or isBase(value) or constantOf(value) == 0 for value in values):
        return maskeds[0]
    if (left := addedComplement(values)) is not None:
        return left
    offsets = [constantOf(value) for value in values]
    others = [value for value, offset in zip(values, offsets) if offset is None]
    if len(others) > 1 and all(isGuest(value) or value is not None and value[0] == "sum" for value in others):
        return ("sum", frozenset().union(*({value[1]} if isGuest(value) else value[1] for value in others)))
    if len(others) != 1 or len(offsets) - offsets.count(None) != len(values) - 1:
        return None
    if isBase(others[0]):
        # The base itself where every offset is 0 (the one None is the base's own): what the mask's own zero
        # addresses. Any other offset is the base's no longer.
        return BASE if others[0] == BASE and all(offset in (None, 0) for offset in offsets) else OFFSET_BASE
    if (offset := sum(filter(None, offsets))) and others[0] is not None and (
            others[0][0] == "pointer" or others[0] == STATE):
        # The interpreter's pointer plus a constant: a field's address, what a load through it reads (fieldLoads()).
        return ("fieldAt", others[0], offset)
    left = others[0]
    return left if left is not None and left[0] == "left" and sum(filter(None, offsets)) <= 0 else None


def addedComplement(values):
    """Items left plus a guest value's complement (size + ~effective, size - 1 - effective): the items left after it."""
    if len(values) == 2:
        for left, complement in (values, values[::-1]):
            if left is not None and left[0] == "left" and complement is not None and complement[0] == "complement":
                return ("left", elementSites(left[1], {complement[1]}))
    return None


def elementSites(sites, taken):
    """The sites of items left after @p sites less the guest values at @p taken: both, and where the items are counted
    in elements of 2^k bytes (("scale", k) among @p sites, ELEMENT_COUNTS), each value of @p taken counted so,
    ("in", k, site)."""
    return sites | taken | {("in", site[1], value) for site in sites if site[0] == "scale" for value in taken}


def subtracted(values, safes, flags, condition):
    """a - b: items left less a guest value are the items left after it too (size - effective, size - offset - count:
    rangeMask()'s and checkedRanges()' left); less a constant, the fewer. The guest's values are taken for what fits
    in 63 bits: an i32 address zero-extended, or a wide one whose sign the mask's or takes in (rangeMask())."""
    left, taken = values
    if (left, taken) in DIFFERENCES:
        return DIFFERENCES[(left, taken)]
    if left is None or left[0] != "left":
        return None
    if isGuest(taken):
        return ("left", elementSites(left[1], {taken[1]}))
    if taken is not None and taken[0] == "sum":
        return ("left", elementSites(left[1], taken[1]))
    constant = constantOf(taken)
    return left if constant is not None and constant >= 0 else None


def widened(values, safes, flags, condition):
    """a << k: the mask's value of a guest value counted in elements of 2^k bytes (("in", k, site), elementSites())
    scaled to bytes, which the mask kept inside as it kept the elements; any other is no longer the mask's, as it
    reaches 2^k times as far."""
    masked, shift = values
    if constantOf(masked) == 0:
        # 0 << k is 0.
        return ("constant", 0)
    if not isMasked(masked) or masked[1] is None or (inside := ("in", constantOf(shift), masked[1])) not in masked[2]:
        return None
    return ("masked", masked[1], masked[2] - {inside})


# The pseudo-site of items left or'ed from others of other values (ored()): they bound no sum of them.
ORED = ("ored",)


def ored(values, safes, flags, condition):
    """a | b: negative where either is, so items left or'ed with anything are nonnegative only where they are
    (rangeMask()'s signs), two of them only where both are; and two sign spreads, all ones where either is."""
    first, second = values
    if first is not None and second is not None and first[0] == second[0] and first[0] in ("left", "spread"):
        # Items left after more values, size - a - b, are no greater than after fewer of them: or'ed, the more.
        # Items left after other values are each not negative where the or is not, which bounds every value with
        # those it was subtracted with, never their sum (ORED, maskOfSelect()).
        if first[1] <= second[1] or second[1] <= first[1]:
            return first if second[1] <= first[1] else second
        return (first[0], first[1] | second[1] | {ORED})
    for value in values:
        if value is not None and value[0] == "left":
            return value
    return None


# A granule's sign (relatedRow()) spread, and complemented: the inside mask is the spread of its complement.
GRANULE_SPREADS = {"granuleSign": "granuleSpread", "granuleNotSign": "granuleInside"}
GRANULE_NOTS = {"granuleSign": "granuleNotSign", "granuleSpread": "granuleInside"}


# The transfer table: what each operation of an Isa's ROWS makes of its sources' values (@p values, None for
# what no row knows, and whether each is safe, @p safes), the flags' value (the value whose sign they hold) and a
# select's sign condition. A row answers None where it makes nothing of them: the instruction is then what any other
# is (traceAccesses()).
TRANSFERS = {
    # A copy is the value it copies: a copy of the guest's value made after its items left still matches them.
    "copy": lambda values, safes, flags, condition: None if values[0] == ("constant", None) else values[0],
    # sar $63 / asr #63 of a 64-bit register: the sign spread of items left, all ones or all zeros.
    "spread": lambda values, safes, flags, condition: (
        ("spread", values[0][1]) if values[0] is not None and values[0][0] == "left" else
        (GRANULE_SPREADS[values[0][0]], *values[0][1:]) if values[0] is not None and values[0][0] in GRANULE_SPREADS
        else None),
    "not": lambda values, safes, flags, condition: (
        ("notspread", values[0][1]) if values[0] is not None and values[0][0] == "spread" else
        ("spread", values[0][1]) if values[0] is not None and values[0][0] == "notspread" else
        (GRANULE_NOTS[values[0][0]], *values[0][1:]) if values[0] is not None and values[0][0] in GRANULE_NOTS else
        ("complement", values[0][1]) if isGuest(values[0]) else None),
    "and": maskOfAnd,
    "bic": maskOfBic,
    "or": ored,
    "combine": combined,
    "subtract": subtracted,
    "select": maskOfSelect,
    # A shift right by k of bytes the trace knows is their count in elements of 2^k bytes (ELEMENT_COUNTS).
    "narrow": lambda values, safes, flags, condition: ELEMENT_COUNTS.get((values[0], constantOf(values[1]))),
    # A shift left by k of the mask's value counted in elements of 2^k bytes is the bytes they span: the mask's still.
    "widen": widened,
    # csetm: all ones where the condition holds: the sign spread of the items left the flags hold, or its complement.
    "condition": lambda values, safes, flags, condition: (
        None if condition not in SIGN_CONDITIONS or flags is None or flags[0] != "left" else
        ("spread" if condition == "negative" else "notspread", flags[1])),
}


def bulkMasked(addresses, count):
    """Whether a bulk call's @p addresses and @p count stay in the memory: each address is the mask's of items left
    after its value and the count's alike, and the count is the mask's, which bounds it where the address's mask
    zeroed the address (checkedRanges()' size - offset - count)."""
    return isMasked(count) and count[1] is not None and all(
        isMasked(address) and count[1] in address[2] for address in addresses)


def isRest(value):
    """Whether @p value is a granule loop's items left (("rest", masked, pairs)) or bounded by them ("atMost")."""
    return value is not None and value[0] in ("rest", "atMost")


def knownOf(value):
    """The number a register is known to hold: a constant's, or a counter's while it is known; None otherwise."""
    return value[1] if value is not None and value[0] in ("constant", "counter") else None


# The granule kinds (granuleSize()): each names the counter register it is relative to, at index 2.
GRANULE_KINDS = ("granuleSign", "granuleSpread", "granuleNotSign", "granuleInside", "granule", "maskedAt")


def relatedRow(kind, terms, termValues, known):
    """The granule loop's row of an instruction the transfer table makes nothing of (TRANSFERS), or None: what keeps
    the relation of the items left after a granule's offset to the counter register that holds it (granuleSize(),
    forEachOfGranules()). @p terms are the operation's source terms, @p termValues their values, and @p known the
    registers a number is known to be in ({register: n}, knownOf()).

    - The mask's count M offset by a constant c is M - X + (n + c) for every register X known to hold n, and M less a
      register X is M - X: ("rest", M, {(X, s)}), items left after the granule at X. Offset by a constant again, each
      s is; offsetting X itself does too (related()).
    - Items left after X or'ed with X ("granuleSign", M, X, s) is nonnegative only where 0 <= X <= M + s; its sign's
      complement spread ("granuleInside") is all ones only there, and zero elsewhere (not and sar, in either order).
    - What a min() of the items left and a constant chooses is at most them ("atMost", maskOfSelect()); anded with
      the inside mask of the same M and X, ("granule", M, X, s), it is zero unless 0 <= X <= M + s', and at most
      M - X + s otherwise (s' <= s): a granule's size, in a 32-bit and too (it only drops high bits).
    - The mask's address A plus X and a constant d is ("maskedAt", A, X, d): the granule's address."""
    values = list(termValues)
    registers = [term[1] if term[0] == "register" else None for term in terms]
    constants = [constantOf(value) if term[0] == "constant" else None for term, value in zip(terms, values)]
    if kind in ("combine", "subtract"):
        others = [index for index, constant in enumerate(constants) if constant is None]
        sign = -1 if kind == "subtract" else 1
        offset = sum(constant for constant in constants if constant is not None)
        if kind == "subtract":
            offset = -offset if others == [0] else None
        if len(others) == 1 and offset is not None:
            value = values[others[0]]
            if isMasked(value):
                pairs = frozenset((register, number + offset) for register, number in known.items())
                return ("rest", value, pairs) if pairs else None
            if value is not None and value[0] == "rest":
                return ("rest", value[1], frozenset((register, s + offset) for register, s in value[2]))
            return None
        if kind == "subtract" and len(others) == 2 and isMasked(values[0]) and registers[1] is not None:
            return ("rest", values[0], frozenset({(registers[1], 0)}))
        if kind == "combine" and sign == 1 and len(others) == 2:
            maskeds = [index for index in others if isMasked(values[index])]
            if len(maskeds) == 1 and (counter := registers[others[1 - others.index(maskeds[0])]]) is not None and (
                    values[others[1 - others.index(maskeds[0])]] not in (BASE, OFFSET_BASE, BASED)):
                return ("maskedAt", values[maskeds[0]], counter, offset)
        return None
    if kind == "or" and len(values) == 2:
        for index in (0, 1):
            rest, register = values[index], registers[1 - index]
            if rest is not None and rest[0] == "rest" and register is not None:
                shifts = [s for name, s in rest[2] if name == register]
                if shifts:
                    return ("granuleSign", rest[1], register, shifts[0])
        return None
    if kind == "and" and len(values) == 2:
        for inside, bound in (values, values[::-1]):
            if inside is None or inside[0] != "granuleInside":
                continue
            _, masked, register, low = inside
            if isRest(bound) and bound[1] == masked:
                shifts = [s for name, s in bound[2] if name == register]
            elif bound == masked and register in known:
                shifts = [known[register]]
            else:
                continue
            if shifts and low <= shifts[0]:
                return ("granule", masked, register, shifts[0])
        return None
    return None


def related(value, changed, shift):
    """@p value once the registers @p changed are written: items left after a granule at one of them shift with it
    where @p shift ((register, c)) adds c to it, and drop it otherwise; any other granule value of one is unknown."""
    if value is None or not changed:
        return value
    if value[0] == "slots":
        return ("slots", *(related(word, changed, shift) for word in value[1:]))
    if isRest(value):
        pairs = frozenset((register, s + shift[1]) if shift is not None and register == shift[0] else (register, s)
                          for register, s in value[2]
                          if register not in changed or shift is not None and register == shift[0])
        return (value[0], value[1], pairs) if pairs else UNKNOWN
    if value[0] in GRANULE_KINDS and value[2] in changed:
        return UNKNOWN
    return value


def copiedRelation(value, source, destination):
    """@p value once @p destination is a copy of @p source: items left after a granule at the one are after it at
    the other too."""
    if isRest(value) and (shifts := [s for register, s in value[2] if register == source]):
        return (value[0], value[1], value[2] | {(destination, shifts[0])})
    return value


def granuleMasked(addresses, count):
    """Whether a bulk call's @p addresses and @p count stay in the memory where the count is a granule's
    (("granule", M, X, s), relatedRow()): it is zero unless X >= 0, and at most M - X + s, so an address that is the
    mask's A (A + X + d, ("maskedAt"), with the same X, d >= 0 and d + s <= 0; A alone where s <= 0) and is bounded
    with M by one items left (bulkMasked()) stays within A + M."""
    if count is None or count[0] != "granule" or count[1][1] is None:
        return False
    _, masked, register, shift = count
    def fits(address):
        if isMasked(address):
            return shift <= 0 and masked[1] in address[2]
        return (address is not None and address[0] == "maskedAt" and address[2] == register and address[3] >= 0
                and address[3] + shift <= 0 and masked[1] in address[1][2])
    return all(fits(address) for address in addresses)


# The branch conditions a bounded body's proof reads (boundedBody()), by their names on either ISA: how the first
# compared value relates to the second where the branch is taken, unsigned.
BRANCH_RELATIONS = {"e": "eq", "z": "eq", "eq": "eq", "ne": "ne", "nz": "ne", "b": "lt", "c": "lt", "nae": "lt",
                    "lo": "lt", "cc": "lt", "ae": "ge", "nb": "ge", "nc": "ge", "hs": "ge", "cs": "ge", "a": "gt",
                    "nbe": "gt", "hi": "gt", "be": "le", "na": "le", "ls": "le"}
# A relation where the branch is not taken, and with its two values exchanged.
NEGATED = {"eq": "ne", "ne": "eq", "lt": "ge", "ge": "lt", "gt": "le", "le": "gt"}
EXCHANGED = {"eq": "eq", "ne": "ne", "lt": "gt", "gt": "lt", "le": "ge", "ge": "le"}
# The joins of one instruction a bounded body's proof takes before it forgets what bounds an index there.
BODY_WIDENING = 8


def branchRelation(instruction, isa):
    """What @p instruction branches on (boundedBody()): ("flags", relation where taken), ("zero", register,
    relation of it to 0 where taken) for AArch64's cbz and cbnz, or None (anything else, or no branch)."""
    mnemonic = instruction.mnemonic
    if isa is AArch64 and mnemonic in ("cbz", "cbnz") and instruction.operands[0].startswith("x"):
        return ("zero", isa.register(instruction.operands[0]), "eq" if mnemonic == "cbz" else "ne")
    name = mnemonic[2:] if isa is AArch64 and mnemonic.startswith("b.") else (
        mnemonic[1:] if isa is X86 and mnemonic.startswith("j") and not mnemonic.startswith("jmp") else None)
    return ("flags", BRANCH_RELATIONS[name]) if name in BRANCH_RELATIONS else None


def isWideOperands(instruction, isa):
    """Whether every register @p instruction names is a 64-bit one: an index's step or comparison of fewer bits wraps
    or compares where the 64-bit value does not."""
    if isa is X86:
        return all(isa.ALIASES.get(operand[1:]) == operand[1:] for operand in instruction.operands
                   if isa.register(operand))
    return all(operand.startswith(("x", "#", "sp")) for operand in instruction.operands if "[" not in operand)


def writtenRegisters(instruction, isa):
    """Every register @p instruction may write: its destinations, a pair's both, a writeback's base, an exclusive
    store's status and what it writes without naming it; every register it names where it exchanges them."""
    destinations, _ = isa.destinations(instruction)
    written = {register for register in destinations if not register.startswith("slot")}
    if isa is X86:
        if isa.SWAPS.match(instruction.mnemonic):
            written |= set(isa.named(*instruction.operands))
        written |= {register for pattern, registers in isa.IMPLICIT_WRITES if re.match(pattern, instruction.mnemonic)
                    for register in registers}
    elif isa.STATUS_STORES.match(instruction.mnemonic) or isa.ATOMICS.match(instruction.mnemonic):
        written |= set(isa.named(*instruction.operands))
    if (base := isa.writeback(instruction)) is not None:
        written.add(base)
    return written


def accessShapes(instruction, isa):
    """[(base, index, displacement, bytes)] of each memory operand @p instruction accesses, the index unscaled; None
    where one is not of that shape or its width is not known (a scaled index, a writeback, an extended register)."""
    shapes = []
    for operand in (instruction.operands if isa.accesses(instruction) else ()):
        if isa is X86:
            if isa.addressRegisters(operand) is None:
                continue
            address = isa.ADDRESS.match(operand)
            if address is None or address.group(4) not in (None, "1") or isa.writeback(instruction):
                return None
            displacement, base, index, _ = address.groups()
            registers = [register for operand in instruction.operands if (register := isa.register(operand))]
            sizes = {size for register in instruction.operands for pattern, size in isa.STORE_BYTES
                     if pattern.match(register)}
            if not sizes and len(instruction.operands) == 2 and instruction.operands[0].startswith("$"):
                sizes = {isa.SUFFIX_BYTES.get(instruction.mnemonic[-1])}
            elif extending := re.match(r"^mov[zs]([bwl])[wlq]$", instruction.mnemonic):
                # A zero or sign extending load reads its source's width, not its destination's.
                sizes = {isa.SUFFIX_BYTES[extending.group(1)]}
            if len(sizes) != 1 or None in sizes or len(registers) > 1:
                return None
            shapes.append((isa.register(base) if base else None, isa.register(index) if index else None,
                           signedOf(displacement or "0"), sizes.pop()))
        else:
            match = isa.MEMORY.search(operand)
            if match is None:
                continue
            parts = splitOperands(match.group(1), "[")
            if isa.writeback(instruction) is not None or len(parts) > 2 or (
                    len(parts) == 2 and not parts[1].startswith(("x", "#"))):
                return None
            memory = isa.memoryIndex(instruction)
            mnemonic = instruction.mnemonic
            if mnemonic in ("ldrb", "strb", "ldurb", "sturb", "ldrh", "strh", "ldurh", "sturh"):
                size = {"b": 1, "h": 2}[mnemonic[-1]]
            elif mnemonic in ("ldr", "str", "ldur", "stur", "ldp", "stp"):
                sizes = [isa.REGISTER_BYTES.get(operand[:1]) for operand in instruction.operands[:memory]]
                size = None if None in sizes else sum(sizes)
            else:
                size = None
            if size is None:
                return None
            index = parts[1] if len(parts) == 2 and parts[1].startswith("x") else None
            displacement = signedOf(parts[1][1:]) if len(parts) == 2 and parts[1].startswith("#") else 0
            shapes.append((isa.register(parts[0]), isa.register(index) if index else None, displacement, size))
    return shapes


def boundedBody(place, isa, positions, count, boundary=None):
    """Why the function at @p place does not stay within its arguments' range, or None where it is proven to: every
    access it makes is an address argument (@p positions) plus at most an index and a constant, and every index
    starts at 0, steps up by constants and is bounded by the count argument (@p count, in bytes) by a comparison the
    path branched on, so that each access lies in [address, address + count). Nothing it loads, and no register
    other than those arguments and indices, forms an address; it calls nothing, and leaves only by a return. That is
    what memset() is trusted with: a bulk call of it is proven as the C library's (BULK_CALLS) are.

    An index's value is known as its bound below the count, k in index <= count - k: 0 where it is set to 0, k + 1
    where a comparison of it below the count, or unequal to it while k >= 0, branched, and k - c past a step of c. An
    access at index + d of b bytes needs d >= 0 and d + b <= k. An index set to 0 once the count is known not to be 0
    has k = 1. The argument registers stay theirs only while nothing writes them, and each instruction's state is the
    join of its paths' (the lesser k), which forgets k past BODY_WIDENING joins that still lowered it."""
    instructions = place.instructions
    pointers = {isa.ARGUMENTS[position]: ("pointer", position) for position in positions}
    entry = {**pointers, isa.ARGUMENTS[count]: ("count",)}
    def join(first, second):
        values = {}
        for register in first.keys() & second.keys():
            a, b = first[register], second[register]
            if a == b:
                values[register] = a
            elif a[0] == b[0] == "index":
                values[register] = ("index", None if a[1] is None or b[1] is None else min(a[1], b[1]), a[2] and b[2])
        return values
    def withNonzero(values):
        return {register: ("index", 1 if value[1] is None else max(value[1], 1), True)
                if value[0] == "index" and value[2] else value for register, value in values.items()}
    def refined(state, relation, first, second):
        """@p state where the value @p first is in @p relation to @p second (terms)."""
        values, nonzero, flags = state
        values = dict(values)
        kinds = [values.get(term[1]) if term[0] == "register" else ("zero",) if term == ("constant", 0) else None
                 for term in (first, second)]
        if kinds[0] in (("count",), ("zero",)) and kinds[1] in (("count",), ("zero",)) and kinds[0] != kinds[1]:
            if kinds[0] == ("zero",):
                relation = EXCHANGED[relation]
            if relation in ("ne", "gt"):
                return withNonzero(values), True, flags
        elif kinds[1] is not None and kinds[1][0] == "index" and kinds[0] == ("count",):
            return refined(state, EXCHANGED[relation], second, first)
        elif kinds[0] is not None and kinds[0][0] == "index" and kinds[1] == ("count",):
            _, k, zero = kinds[0]
            if relation == "lt" or (relation == "ne" and k is not None and k >= 0):
                k = 1 if k is None else max(k, 1)
            elif relation == "le":
                k = 0 if k is None else max(k, 0)
            values[first[1]] = ("index", k, zero)
        return values, nonzero, flags
    def transfer(instruction, state):
        values, nonzero, flags = state
        values = dict(values)
        written = writtenRegisters(instruction, isa)
        operation = isa.operation(instruction)
        made = None
        if isa.zeroes(instruction) or (operation is not None and operation[0] == "copy"
                                       and operation[3] == [("constant", 0)]):
            made = ("index", 1 if nonzero else 0, True)
        elif operation is not None and operation[2] and operation[0] == "copy" and operation[3][0][0] == "register":
            made = values.get(operation[3][0][1])
        elif operation is not None and operation[2] and operation[0] == "combine" and len(operation[3]) == 2:
            terms = sorted(operation[3], key=lambda term: term[0] != "register")
            source = values.get(terms[0][1]) if terms[0][0] == "register" else None
            step = terms[1][1] if terms[1][0] == "constant" else None
            if source is not None and source[0] == "index" and step is not None and step > 0:
                made = ("index", None if source[1] is None else source[1] - step, False)
        elif isa is X86 and re.match(r"^incq?$", instruction.mnemonic) and isWideOperands(instruction, isa):
            source = values.get(isa.register(instruction.operands[0]))
            if source is not None and source[0] == "index":
                made = ("index", None if source[1] is None else source[1] - 1, False)
        for register in written:
            values.pop(register, None)
        if made is not None and len(written) == 1:
            values[next(iter(written))] = made
        effect = isa.flagsEffect(instruction)
        if effect == "set":
            terms = isa.flagTerms(instruction)
            if terms is not None and terms[0] == "value":
                terms = ("difference", terms[1], ("constant", 0))
            flags = terms if terms is not None and terms[0] == "difference" and isWideOperands(instruction, isa) else None
        elif effect != "keep" or (flags is not None and any(term[0] == "register" and term[1] in written
                                                            for term in flags[1:])):
            flags = None
        return values, nonzero, flags
    def freeze(state):
        values, nonzero, flags = state
        return frozenset(values.items()), nonzero, flags
    states = {}
    joins = {}
    pending = [(place.address, (entry, False, None))]
    while pending:
        address, state = pending.pop()
        if address not in instructions:
            return f"{address:x}: a branch out of its code"
        if address in states:
            old = states[address]
            values = join(old[0], state[0])
            joins[address] = joins.get(address, 0) + 1
            if joins[address] > BODY_WIDENING:
                values = {register: ("index", None, value[2]) if value[0] == "index" and value != old[0].get(register)
                          else value for register, value in values.items()}
            state = (values, old[1] and state[1], old[2] if old[2] == state[2] else None)
            if freeze(state) == freeze(old):
                continue
        states[address] = state
        instruction = instructions[address]
        flow = isa.control(instruction)
        if isa.isCall(instruction) or instruction.relocations and flow[0] in ("jump", "branch"):
            return f"{address:x}: {instruction.mnemonic} {', '.join(instruction.operands)}: a call"
        if flow == ("stop",):
            if not instruction.mnemonic.startswith("ret"):
                return f"{address:x}: {instruction.mnemonic}: no return"
            continue
        after = transfer(instruction, state)
        successors = []
        if flow[0] in ("jump", "branch"):
            successors.append((flow[1], after, "taken"))
        if flow[0] != "jump":
            ordered = sorted(instructions)
            index = ordered.index(address)
            following = ordered[index + 1] if index + 1 < len(ordered) else None
            if following is None or (boundary is not None and boundary(place.origin, following)):
                return f"{address:x}: falls through out of its code"
            successors.append((following, after, "fallthrough"))
        branch = branchRelation(instruction, isa) if flow[0] == "branch" else None
        for target, successor, edge in successors:
            if branch is not None:
                relation = branch[-1] if edge == "taken" else NEGATED[branch[-1]]
                if branch[0] == "zero":
                    successor = refined(successor, relation, ("register", branch[1]), ("constant", 0))
                elif successor[2] is not None:
                    successor = refined(successor, relation, successor[2][1], successor[2][2])
            pending.append((target, successor))
    for address, (values, _, _) in sorted(states.items()):
        instruction = instructions[address]
        shapes = accessShapes(instruction, isa)
        if shapes is None:
            return f"{address:x}: {instruction.mnemonic} {', '.join(instruction.operands)}: an access not understood"
        for base, index, displacement, size in shapes:
            if base == isa.STACK_POINTER and index is None:
                continue
            pointer = values.get(base)
            bound = values.get(index) if index is not None else None
            if pointer is None or pointer[0] != "pointer" or bound is None or bound[0] != "index" or bound[1] is None \
                    or displacement < 0 or displacement + size > bound[1]:
                return (f"{address:x}: {instruction.mnemonic} {', '.join(instruction.operands)}: not an address "
                        "argument and an index its count bounds")
    return None


def scrubbed(value, sites):
    """@p value once @p sites are defined again: a guest value of one of them is no longer the one they hold now, and
    items left after them no longer bound what they hold: they still bound the others."""
    if value is not None and value[0] == "slots":
        return ("slots", *(scrubbed(word, sites) for word in value[1:]))
    if isGuest(value) or value is not None and value[0] == "complement":
        return UNKNOWN if value[1] in sites else value
    if isMasked(value):
        # Still the mask's: what it bounded was proven; it no longer names the values defined again.
        return ("masked", None if value[1] in sites else value[1], value[2] - sites)
    if isRest(value) or value is not None and value[0] in GRANULE_KINDS:
        return (value[0], scrubbed(value[1], sites), *value[2:])
    if (bounded := sitesOf(value)) is not None and bounded & sites:
        # A sum is of every one of its values, and no longer known without one; a bound still bounds the others.
        return UNKNOWN if value[0] == "sum" else (value[0], bounded - sites)
    return value


def entryValue(key):
    """What @p key holds where no instruction of the path wrote it: a register, what it held at the trace's entry, a
    guest value of its own; a stack slot, nothing known."""
    return UNKNOWN if key.startswith("slot:") else ("guest", ("entry", key))


def handlerEntry(isa):
    """What a handler's arguments hold at its entry (Handler: pc, fp, context, memory0, memory0Size, stepsLeft): the
    code's and the context's pointers, the frame's, memory 0's base and its size."""
    entry = {isa.ARGUMENTS[index]: POINTER for index in HANDLER_POINTER_ARGUMENTS}
    entry[isa.ARGUMENTS[HANDLER_FRAME_ARGUMENT]] = FRAME
    entry[isa.ARGUMENTS[HANDLER_BASE_ARGUMENT]] = BASE
    entry[isa.ARGUMENTS[HANDLER_SIZE_ARGUMENT]] = SIZE
    return entry


def calleeArguments(values):
    """What a callee's entry holds of its caller's argument registers (@p values): each value as the caller holds it,
    its sites renamed to the callee's own (("argument", n), in the order they first appear), so that the callee's trace
    is the same from every caller that hands it the same shapes; a site no argument holds a guest value of is dropped,
    which bounds less."""
    names = {}
    for value in values.values():
        if isGuest(value):
            names.setdefault(value[1], ("argument", len(names)))
    def renamed(sites):
        # A pseudo-site is no guest value's: items counted in elements (("scale", k)) and or'ed ones (ORED) stay so,
        # and a value counted in elements (("in", k, site)) is its renamed site's.
        kept = set()
        for site in sites:
            if site in names:
                kept.add(names[site])
            elif site == ORED or site[0] == "scale":
                kept.add(site)
            elif site[0] == "in" and site[2] in names:
                kept.add(("in", site[1], names[site[2]]))
        return frozenset(kept)
    def rename(value):
        if isGuest(value) or value[0] == "complement":
            return (value[0], names[value[1]]) if value[1] in names else UNKNOWN
        if isMasked(value):
            return ("masked", names.get(value[1]), renamed(value[2]))
        if isRest(value) or value[0] in GRANULE_KINDS:
            # Relative to the caller's registers and sites: nothing the callee's own are.
            return UNKNOWN
        if (sites := sitesOf(value)) is not None:
            if value[0] == "sum" and not sites <= names.keys():
                return UNKNOWN
            return (value[0], renamed(sites))
        return value
    return {register: rename(value) for register, value in values.items()}


def meetValues(first, second, phi):
    """What a register holds where paths that hold @p first and @p second join: what both hold, or less. Two guest
    values are a new one, @p phi, the join's; two items left, or two spreads of them, bound what both bound; two
    pointers, constants among them, a pointer."""
    if first == second:
        return first
    if isBase(first) and isBase(second):
        return OFFSET_BASE
    if isFrame(first) and isFrame(second):
        return FRAME
    if not isFrame(first) and not isFrame(second) and isSafe(first) and isSafe(second):
        return POINTER
    if isGuest(first) and isGuest(second):
        return ("guest", phi)
    if isMasked(first) and isMasked(second):
        return ("masked", first[1] if first[1] == second[1] else None, first[2] & second[2])
    if isRest(first) and isRest(second) and first[1] == second[1] and (pairs := first[2] & second[2]):
        # Items left after a granule both bound alike: at most them where either is.
        return ("atMost" if "atMost" in (first[0], second[0]) else "rest", first[1], pairs)
    if first is not None and second is not None and first[0] == second[0] and first[0] != "sum" and (
            sitesOf(first) is not None):
        return (first[0], first[1] & second[1])
    return UNKNOWN


def meetStates(first, second):
    """The state that is at most what both @p first and @p second know (traceAccesses(), JOINED_STATES): it masks,
    makes safe and bounds no more than either, so a path traced from it finds every access either path would."""
    where, address, firstValues, firstFlags, firstPoisoned = first
    _, _, secondValues, secondFlags, secondPoisoned = second
    firstValues = dict(firstValues)
    secondValues = dict(secondValues)
    values = {key: meetValues(firstValues.get(key, entryValue(key)), secondValues.get(key, entryValue(key)),
                              ("phi", where, address, key))
              for key in firstValues.keys() | secondValues.keys()}
    flags = None if firstFlags is None or secondFlags is None else meetValues(firstFlags, secondFlags,
                                                                              ("phi", where, address, "flags"))
    return (where, address, frozenset(values.items()), flags, firstPoisoned or secondPoisoned)


def traceAccesses(instructions, start, calleeCheck, isa=X86, entry=None, budget=None, locate=None,
                  origin=(None, None), loadsBase=False, boundary=None, dispatched=None, clobbers=None,
                  bulkProof=None):
    """The Verdict of the paths from @p start (along every branch, up to an indirect jump or a return): whether the
    mask's value forms the address of a memory access, or of a bulk call's every address and its count, or an
    isoline callee's proof does (@p calleeCheck, given its symbol, or the Place of a function the assembler names by
    its section, the abstract value of each argument register at the call (calleeArguments()), and @p loadsBase).
    @p entry is what registers hold at @p start ({register: value}: a handler's arguments (handlerEntry()), a callee's;
    any other holds a guest value of its own).

    Every path is followed, and every access must be formed of the base, the mask's value and the safe alone: one with
    a register of any other value (a guest's, what is not understood) is unmasked, as is one through the base that no
    mask's value forms, unless it is the base itself (BASE: plus nothing but a known 0, as GCC adds an empty
    std::optional's index), where the mask's own zero puts a masked access. A bulk call the mask's value or the base reaches must have every address and its count the
    mask's.

    Each register and stack slot holds one abstract value (BASE, a mask's, ...), and an instruction's destination gets
    the value its row of the transfer table makes of its sources' (Isa.ROWS, TRANSFERS): the mask is made only there,
    of a sign select, or a sign spread cleared from a guest's value, where the sign is that of the items left after
    that very value (("left", sites)), and kept by an and or a bic of it. Of any other instruction, the destination is
    safe where pointerWrites() takes it for a pointer, and a new guest value otherwise; one it is not understood to
    write, or writes without naming it, is unknown. The flags hold the value whose sign they are (Isa.flagTerms()).
    Where @p loadsBase is True (a shared row's trace, and its callees'), a load of a field of LOADED_FIELDS through the
    interpreter's pointer is the memory's base or size, and a reload from the stack is not known. Where it is
    IDENTIFIED (an unshared memory's bulk row), the trace only identifies the base: through CHAINED_FIELDS to the
    vtable call VIRTUAL_RESULTS names, whose results are the base and size.

    A call loses its caller-saved registers, and of the stack what it may write (CALL_RESULTS, WRITTEN_PARAMETERS:
    its result in memory, a reference parameter's bytes, a closure's captures; past any other stack address it is
    handed, reaches through a slot it may write, or the path let escape, ESCAPED): every other slot keeps its value. A
    result CALL_RESULTS or VIRTUAL_RESULTS names is what it holds after. A store into the stack loses the slots it
    overlaps (SLOT_BYTES).

    A branch stays in the function where it targets an instruction of @p instructions, or, by relocation, a section
    symbol or a *.cold part (isEdgeSymbol()), or another instruction of the section of @p origin: @p locate (a
    SectionCode's or an ObjectCode's, given the origin, the symbol or None and the offset) finds that code, and the
    trace follows it with every register's value. A branch by relocation against a function symbol is a tail call,
    conditional or not. A branch or call no code is found for is a finding: what it reaches is not proven. No path
    falls through into another function's entry (@p boundary, given the origin and the address): a call before it
    returns nowhere. Each path that ends in an indirect jump hands @p dispatched, where given, what the registers and
    stack slots hold there ({key: value}). The budget is TRACE_BUDGET where @p budget is None, read at the call."""
    budget = TRACE_BUDGET if budget is None else budget
    places = {origin: instructions}
    followers = {}
    # A shared row's trace loads its memory's fields through any pointer; an identifying one, through the shared
    # memory it identified (CHAINED_FIELDS).
    fields = {offset: value for name, offset, value in LOADED_FIELDS if name == isa.name} if loadsBase is True else {}
    chained = {(through, offset): value for name, through, offset, value in CHAINED_FIELDS
               if name == isa.name} if loadsBase else {}
    virtuals = {(vtable, slot): results for name, vtable, slot, results in VIRTUAL_RESULTS
                if name == isa.name} if loadsBase else {}
    def following(where, address):
        if where not in followers:
            ordered = sorted(places[where])
            followers[where] = {address: ordered[index + 1] for index, address in enumerate(ordered[:-1])}
        after = followers[where].get(address)
        return None if after is None or (boundary is not None and boundary(where, after)) else after
    def find(where, symbol, offset):
        place = locate(where, symbol, offset) if locate is not None else None
        if place is not None:
            places.setdefault(place.origin, place.instructions)
        return place
    # (place, address, values, the flags' value, whether a store poisoned later loads)
    pending = [(origin, start, frozenset((entry or {}).items()), None, False)]
    seen = set()
    arrivals = {}
    joined = {}
    verdict = Verdict()
    while pending:
        if len(seen) >= budget:
            verdict.complete = False
            break
        state = pending.pop()
        place = state[:2]
        if state in seen or state[1] not in places[state[0]]:
            continue
        arrivals[place] = arrivals.get(place, 0) + 1
        if arrivals[place] > JOINED_STATES:
            # Past so many paths to one instruction, each further one is joined into one state that knows no more
            # than any of them, traced again only where the join lost something.
            state = meetStates(joined[place], state) if place in joined else state
            joined[place] = state
            if state in seen:
                continue
        seen.add(state)
        where, address, held, flags, poisoned = state
        code = places[where]
        instruction = code[address]
        (accesses, flow, isCall, (destinations, overwrites), reads, operation, zeroes, flagsEffect, flagTerms,
         writeback) = instruction.factsOf(isa)
        values = dict(held)
        def valueOf(key):
            return values[key] if key in values else entryValue(key)
        def safe(register):
            return isSafe(valueOf(register)) or register in (isa.STACK_POINTER, isa.STATIC_POINTER)
        def kindOf(register):
            """What @p register holds to pointerWrites(): "frame", "pointer" or None."""
            if register == isa.STACK_POINTER or isFrame(valueOf(register)):
                return "frame"
            return "pointer" if register == isa.STATIC_POINTER or isSafe(valueOf(register)) else None
        def masked(registers):
            return {register for register in registers if isMasked(valueOf(register))}
        # An indirect jump's read is the switch dispatch's of its own jump table, by the opcode of the code the
        # interpreter compiled, never through the memory's base: the next operation's, not this one's.
        for registers, scaled in ([] if isa.isIndirectJump(instruction) else accesses):
            maskedOnes = masked(registers)
            bases = {register for register in registers if reachesBase(valueOf(register))}
            formed = all(register in maskedOnes or isBase(valueOf(register)) or safe(register)
                         for register in registers)
            if formed and maskedOnes and not maskedOnes & scaled:
                verdict.fed = True
            elif registers and all(valueOf(register) == BASE or constantOf(valueOf(register)) == 0
                                   for register in registers) and BASE in map(valueOf, registers):
                # The base itself, plus nothing but a known 0: where the mask's own zero puts an access it masked.
                pass
            elif (loadsBase is True and not formed) or bases or maskedOnes:
                verdict.unmasked.append(f"{address:x}: {instruction.mnemonic} {', '.join(instruction.operands)}")
        transfer = flow[0] in ("jump", "branch")
        relocation = instruction.relocations[0] if instruction.relocations else None
        symbol, addend = relocationTarget(relocation) if relocation else (None, 0)
        def callee(what):
            # The callee runs under the caller's rule, from what the caller's argument registers hold, and its
            # stack arguments (STACK_ARGUMENTS), past the return address a call pushes (a tail call's is the
            # caller's own). A stack address among them is not followed: the callee's stack pointer is not the
            # caller's.
            arguments = {register: valueOf(register) for register in isa.ARGUMENTS}
            arguments = {register: pointeeOf(value[1], values) if value is not None and value[0] == "frameAt" else value
                         for register, value in arguments.items()}
            pushed = isa.RETURN_ADDRESS_BYTES if isCall else 0
            arguments |= {slotKey(offset + pushed): value for key, value in values.items()
                          if (offset := slotOffsetOf(key)) is not None and 0 <= offset < STACK_ARGUMENTS
                          and value not in (None, UNKNOWN) and not isFrame(value)}
            verdict.merge(calleeCheck(what, calleeArguments(arguments), loadsBase))
        def unresolved(what):
            verdict.unfollowed.append(f"{address:x}: {instruction.mnemonic} to {what}")
        # Where a branch goes on, in the function: by its relocation (in an object, its displacement awaits it and
        # names the next instruction, which is not where it goes), or by its target.
        target = None
        tailCall = False
        if transfer and symbol is not None:
            if isEdgeSymbol(symbol):
                target = find(where, symbol, addend + isa.BRANCH_ADDEND)
                if target is None:
                    unresolved(relocation)
            else:
                tailCall = True
        elif transfer:
            if flow[1] in code:
                target = Place(where, code, flow[1])
            else:
                target = find(where, None, flow[1])
                if target is None:
                    unresolved(f"{flow[1]:x}")
        calleeSymbol = calleeOf(instruction)
        if isCall or tailCall:
            # The runtime's own bulk functions are proven as the C library's where their bodies are (boundedBody()).
            unproven = (bulkProof(symbol) if bulkProof is not None else "its body is not read") if (
                symbol in UNPROVEN_BULK_CALLS) else None
            bulkRow = BULK_CALLS.get(symbol) or (UNPROVEN_BULK_CALLS[symbol] if symbol in UNPROVEN_BULK_CALLS
                                                 and unproven is None else None)
            if bulkRow is not None:
                positions, count = bulkRow
                required = [isa.ARGUMENTS[position] for position in (*positions, count)]
                addresses = [valueOf(isa.ARGUMENTS[position]) for position in positions]
                if bulkMasked(addresses, valueOf(required[-1])) or granuleMasked(addresses, valueOf(required[-1])):
                    verdict.fed = True
                elif any(isMasked(value) or reachesBase(value) for value in addresses) or loadsBase is True and not all(
                        safe(isa.ARGUMENTS[position]) for position in positions):
                    # Guarded in part, or not at all: an unmasked address or count reaches past the masked range. The
                    # rule is an access's: an address of the memory is the base's, and only a trace that loads the
                    # base itself must prove every other address the interpreter's own.
                    verdict.unmasked.append(f"{address:x}: {symbol} without every address and its count masked")
            elif symbol in UNPROVEN_BULK_CALLS:
                positions, _ = UNPROVEN_BULK_CALLS[symbol]
                addresses = [valueOf(isa.ARGUMENTS[position]) for position in positions]
                if loadsBase is True or any(isMasked(value) or reachesBase(value) for value in addresses):
                    verdict.unmasked.append(f"{address:x}: {symbol}, not proven bounded by its count: {unproven}")
            elif (accessed := accessCall(symbol, isa)) is not None:
                if isMasked(valueOf(accessed)):
                    verdict.fed = True
                else:
                    verdict.unmasked.append(f"{address:x}: {symbol} at an unmasked address")
            elif calleeSymbol:
                callee(calleeSymbol)
            elif symbol is not None and isEdgeSymbol(symbol):
                # A function the assembler names by its section: traced where it is isoline's own.
                place = find(where, symbol, addend + isa.BRANCH_ADDEND)
                if place is None:
                    unresolved(relocation)
                elif isIsolineFunction(place.function):
                    callee(place)
        elif calleeSymbol:
            # An address taken: the function runs later, from nothing this path knows.
            verdict.merge(calleeCheck(calleeSymbol, {}, loadsBase))
        # Its row of the transfer table, where the destination is a 64-bit register: none makes the mask of less.
        def termValue(term):
            if term[0] == "slot":
                # A reload from the stack is not known where the trace loads its base, as what is stored there through
                # another register is not tracked; nor is a slot no instruction of the path wrote: either is what any
                # load is.
                return None if loadsBase is True or valueOf(term[1]) == UNKNOWN else valueOf(term[1])
            if term[0] == "register":
                return valueOf(term[1])
            if term[0] == "constant":
                return term
            if term[0] == "spread":
                value = valueOf(term[1])
                return ("spread", value[1]) if value[0] == "left" else None
            if term[0] == "transformed":
                return POINTER if termSafe(term[1]) else UNKNOWN
            if term[0] == "field":
                return chained.get((valueOf(term[1]), term[2]))
            # A scaled index is the mask's no longer: it reaches as many times past the memory.
            return POINTER if term[0] == "scaled" and safe(term[1]) else None
        def termSafe(term):
            return term[0] == "constant" or term[0] in ("register", "scaled") and safe(term[1])
        made = None
        shift = None
        if operation is not None and (operation[2] or operation[0] == "and"):
            kind, destination, wide, terms, condition = operation
            termValues = [termValue(term) for term in terms]
            if wide:
                made = TRANSFERS[kind](termValues, [termSafe(term) for term in terms], flags, condition)
            if wide and kind in ("combine", "subtract") and ("register", destination) in terms and all(
                    term == ("register", destination) or term[0] == "constant" and term[1] is not None
                    for term in terms) and terms.count(("register", destination)) == 1 and (
                    kind == "combine" or terms[0] == ("register", destination)):
                # The register offset by a constant in place: what is related to it shifts with it (related()); a
                # number it held is a counter's, known once.
                added = sum(term[1] for term in terms if term[0] == "constant")
                shift = (destination, -added if kind == "subtract" else added)
                if made is None and (number := knownOf(valueOf(destination))) is not None:
                    made = ("counter", number + shift[1] if valueOf(destination)[0] == "constant" else None)
            if made is None and kind in ("combine", "subtract", "or", "and"):
                known = {key: number for key, value in values.items() if (number := knownOf(value)) is not None}
                made = relatedRow(kind, terms, termValues, known)
            made = (destination, made) if made is not None else None
        # The flags, from the values the instruction reads (Isa.flagTerms()).
        if flagsEffect == "set":
            if flagTerms is None:
                newFlags = None
            elif flagTerms[0] == "result" and operation is not None and operation[0] == "subtract" and (
                    isMasked(subtrahend := termValue(operation[3][0])) or isRest(subtrahend)) and (
                    constantOf(termValue(operation[3][1])) is not None):
                # Less a constant, the carry is the unsigned order of the two (cmp's): what a min() selects on.
                newFlags = ("compared", subtrahend, termValue(operation[3][1]))
            elif flagTerms[0] == "result":
                newFlags = made[1] if made is not None else None
            elif flagTerms[0] == "value":
                newFlags = termValue(flagTerms[1])
            else:
                compared = [termValue(term) for term in flagTerms[1:]]
                newFlags = subtracted(compared, None, None, None)
                if newFlags is None and all(isMasked(value) or isRest(value) or constantOf(value) is not None
                                            for value in compared):
                    # The order of the mask's value and a constant (maskOfSelect()); no other has an identity the
                    # flags could keep.
                    newFlags = ("compared", *compared)
        else:
            newFlags = flags if flagsEffect == "keep" else None
        written = pointerWrites(instruction, isa, destinations, reads, overwrites, kindOf, poisoned)
        poisoned = poisoned or poisons(instruction, isa, kindOf)
        loadedFields = isa.fieldLoads(instruction)
        transfers = isa.slotTransfers(instruction, valueOf)
        def transferred(source, toSlot):
            if source[0] == "pair":
                return ("slots", *(termValue(("slot", slot)) or UNKNOWN for slot in source[1:]))
            if source[0] == "half":
                held = valueOf(source[1])
                return held[1 + source[2]] if held[0] == "slots" else UNKNOWN
            return valueOf(source) if toSlot else termValue(("slot", source))
        sources = [*reads, *([] if overwrites else destinations)]
        defined = set()
        updates = {}
        for key in dict.fromkeys([*destinations, *written, *transfers]):
            pointerKind = written.get(key)
            field = None
            if key in loadedFields:
                # Through a field's address (("fieldAt", pointer, k): the pointer plus k), the field past it.
                offset, through = loadedFields[key]
                holder = valueOf(through)
                field = (holder[1], holder[2] + offset) if holder[0] == "fieldAt" else (holder, offset)
            if made is not None and made[0] == key:
                updates[key] = made[1]
            elif key in transfers and (moved := transferred(transfers[key], key.startswith("slot:"))) is not None:
                # A register from its own slot, or a slot from its own register (Isa.slotTransfers()).
                updates[key] = moved
            elif field is not None and field in chained:
                updates[key] = chained[field]
            elif field is not None and field[1] in fields and pointerKind == "pointer":
                updates[key] = fields[field[1]]
            elif field is not None and field[0] == STATE and field[1] in STATE_FIELDS:
                updates[key] = STATE_FIELDS[field[1]]
            elif field is not None and not poisoned and field[0][0] == "pointee" and field[1] in (
                    pointeeFields := dict(field[0][1])):
                # A field of the caller's stack the callee was handed (runStep()'s copy of the State).
                updates[key] = pointeeFields[field[1]]
            elif zeroes and key in destinations:
                updates[key] = ("constant", 0)
            elif pointerKind is not None:
                updates[key] = POINTER if pointerKind == "pointer" else FRAME
            elif key.startswith("slot:") and len(reads) == 1:
                updates[key] = valueOf(reads[0])
            elif key not in destinations or isa.pointerFlow(instruction)[0] == "unknown":
                updates[key] = UNKNOWN
            elif any(isBase(valueOf(source)) or valueOf(source) == BASED for source in sources) and not zeroes:
                updates[key] = BASED
            else:
                site = (where, address, key)
                defined.add(site)
                updates[key] = ("guest", site)
        if writeback is not None and writeback not in updates:
            # The base register offset by a constant: what it was where that was safe or the base, a new value
            # otherwise (the mask's offset again is no longer the mask's).
            value = valueOf(writeback)
            if isBase(value):
                value = OFFSET_BASE
            elif not isSafe(value):
                site = (where, address, writeback)
                defined.add(site)
                value = ("guest", site)
            updates[writeback] = value
        if isCall:
            called = calledSymbol(instruction)
            # A callee writes the registers the ABI lets it, or those its code is seen to (@p clobbers): by its
            # relocation's symbol, or its address where the assembler resolved the call.
            callee = called or isa.callTarget(instruction)
            updates |= {register: UNKNOWN for register in (
                isa.CLOBBERED if clobbers is None or callee is None else clobbers(where, callee))}
            # What a callee is handed the stack at it may write: past the lowest such address no slot is known after.
            resultAddress = valueOf(isa.RESULT_ADDRESS)
            result = next(((size, fields) for fragment, size, fields in CALL_RESULTS if fragment in called),
                          None) if called and resultAddress[0] == "frameAt" else None
            row = next(((inMemory, count, parameters, captures) for fragment, inMemory, count, parameters, captures
                        in WRITTEN_PARAMETERS if called and fragment in called), None)
            arguments = isa.ARGUMENTS if row is None else (*isa.parameterRegisters(tuple(range(row[1])), row[0]),
                                                           *((isa.RESULT_ADDRESS,) if row[0] else ()))
            row = row or (False, 0, {}, {})
            extents = dict(zip(isa.parameterRegisters(tuple(row[2]), row[0]), row[2].values()))
            # The stack addresses the callee is given in a register or reaches through one, and what it writes there:
            # its result's bytes where the trace knows their size (CALL_RESULTS), a parameter's or a capture's where
            # WRITTEN_PARAMETERS has them, everything past any other address, and past one held on the stack.
            captured = {}
            for (parameter, field), size in row[3].items():
                holder = valueOf(isa.parameterRegisters((parameter,), row[0])[0])
                if holder[0] == "frameAt" and (pointer := valueOf(slotKey(holder[1] + field)))[0] == "frameAt":
                    captured[slotKey(holder[1] + field)] = (pointer[1], pointer[1] + size)
            written = [(valueOf(register)[1], None if register not in extents else valueOf(register)[1] + extents[
                register]) for register in arguments if valueOf(register)[0] == "frameAt"
                       and not (result is not None and register == isa.RESULT_ADDRESS)]
            written += list(captured.values())
            # A stack address held in a slot the callee may write is one it may reach, transitively.
            held = {slotOffsetOf(key): value[1] for key, value in values.items() if value is not None and value[
                0] == "frameAt" and slotOffsetOf(key) is not None and key not in captured}
            def reached(offset):
                # A slot is a register's spill: it holds SLOT_BYTES, so a write that starts within them reaches it.
                return any(low < offset + SLOT_BYTES and (high is None or offset < high) for low, high in written)
            while reachable := [held.pop(slot) for slot in list(held) if reached(slot)]:
                written += [(low, None) for low in reachable]
            escaped = values.get(ESCAPED)
            written += [] if escaped is None else [(escaped[1] if escaped[0] == "frameAt" else -(1 << 63), None)]
            written += [(resultAddress[1], resultAddress[1] + result[0])] if result is not None else []
            updates |= {key: UNKNOWN for key in values if (slotOffset := slotOffsetOf(key)) is not None and reached(
                slotOffset)}
            if result is not None:
                # A result returned in memory the trace knows the fields of.
                updates |= {slotKey(resultAddress[1] + offset): field for offset, field in result[1].items()}
            if (method := isa.virtualSlot(instruction)) is not None and (
                    results := virtuals.get((valueOf(method[0]), method[1]))) is not None:
                # A virtual call of a storage the trace identified (CHAINED_FIELDS): what it returns is known.
                updates |= dict(zip(isa.RESULTS, results))
            if loadsBase and called and (results := next((results for fragment, results in REGISTER_RESULTS
                                                          if fragment in called), None)) is not None:
                updates |= dict(zip(isa.RESULTS, results))
        if (frameOffset := isa.frameOffset(instruction)) is not None and frameOffset[0] in updates and (
                frameOffset[2] == isa.STACK_POINTER or (through := valueOf(frameOffset[2]))[0] == "frameAt"):
            # The stack pointer plus k, or a stack address plus k: the stack address past it.
            updates[frameOffset[0]] = ("frameAt", frameOffset[1] + (0 if frameOffset[2] == isa.STACK_POINTER
                                                                    else through[1]))
        # A stack address is the slots' while the stack pointer moves by what is known (movedStack()), and a
        # callee's fields while nothing stores through it or is called.
        delta = isa.stackDelta(instruction)
        lost = {"frameAt"} if delta is None else set()
        if delta is None:
            # The slots are named by their offset from the stack pointer: once it moves by what is not known, none
            # is the slot it was.
            updates |= {key: UNKNOWN for key in values if slotOffsetOf(key) is not None and key not in updates}
        storedTo = isa.stored(instruction)
        if isCall or storedTo is not None and any(valueOf(register)[0] == "pointee" for register in storedTo[1]):
            lost.add("pointee")
        if lost:
            values = {key: FRAME if value is not None and value[0] in lost else value for key, value in values.items()}
        if storedTo is not None and (overlapped := isa.storedSlot(instruction, valueOf)) is not None:
            # A store into the stack writes over every slot whose bytes it reaches, not only its own.
            reach = isa.storeBytes(instruction) or POINTEE_SPAN
            updates |= {key: UNKNOWN for key in values if (slotOffset := slotOffsetOf(key)) is not None
                        and slotOffset != overlapped and slotOffset < overlapped + reach
                        and overlapped < slotOffset + SLOT_BYTES and key not in transfers}
        if storedTo is not None and (storedSlot := isa.frameStore(instruction, valueOf)) is not None and (
                slotKey(storedSlot) not in transfers):
            # A store through a stack address is to that slot.
            updates[slotKey(storedSlot)] = UNKNOWN
        elif storedTo is not None and storedTo[1] != [isa.STACK_POINTER] and (escapes := [
                valueOf(register)[1] for register in storedTo[0] if valueOf(register)[0] == "frameAt"]):
            # A stack address stored where no slot is: any later call may write past it (ESCAPED).
            low = min(escapes)
            if (previous := values.get(ESCAPED)) is not None:
                low = min(low, previous[1]) if previous[0] == "frameAt" else -(1 << 63)
            updates[ESCAPED] = ("frameAt", low)
        if defined:
            values = {key: scrubbed(value, defined) for key, value in values.items()}
            newFlags = scrubbed(newFlags, defined)
        # What is related to a register written (a granule loop's counter) shifts with it or is lost.
        changed = set(updates)
        values = {key: related(value, changed, shift) for key, value in values.items()}
        newFlags = related(newFlags, changed, shift)
        updates = {key: related(value, {key}, None) for key, value in updates.items()}
        values |= updates
        if operation is not None and operation[0] == "copy" and operation[2] and operation[3][0][0] in (
                "register", "slot") and (copied := operation[3][0][1]) != operation[1]:
            # A copy of the counter (a spill, a reload) is the counter too.
            values = {key: copiedRelation(value, copied, operation[1]) for key, value in values.items()}
        if delta:
            values = movedStack(values, delta, updates)
        if flow[0] == "stop":
            if dispatched is not None and isa.isIndirectJump(instruction):
                dispatched(values)
            continue
        carried = (frozenset(values.items()), newFlags, poisoned)
        if target is not None:
            pending.append((target.origin, target.address, *carried))
        if flow[0] == "jump":
            continue
        after = following(where, address)
        if after is not None:
            pending.append((where, after, *carried))
    return verdict


class Traced:
    """The traces of one row, by where they start and with what masked arguments, and how often one was reached
    again: its verdict is in the row's already, from its first trace, so the second answers nothing (a cut)."""

    def __init__(self):
        self.started = set()
        self.cuts = 0


def placeVerdict(code, place, isa=X86, entry=None, seen=None, loadsBase=False):
    """The Verdict of the function at @p place (traceAccesses() from there, with @p entry and @p loadsBase), with those
    of the isoline functions it calls, to any depth, in @p code (codeOf()), each under its caller's rule from what its
    arguments hold. A trace that reaches no recursion is the same wherever it is called from: kept on @p code (its
    `verdicts`), every callee is traced once per entry state, over all the rows that call it; one that was cut is
    traced again for the next row."""
    seen = Traced() if seen is None else seen
    key = (place.key(), None if entry is None else frozenset(entry.items()), loadsBase)
    verdicts = code.verdicts
    if key in verdicts:
        return verdicts[key]
    if key in seen.started:
        seen.cuts += 1
        return Verdict()
    seen.started.add(key)
    cuts = seen.cuts
    def calleeCheck(callee, arguments, calleeLoadsBase):
        found = callee if isinstance(callee, Place) else code.function(f".text.{callee}")
        return (placeVerdict(code, found, isa, arguments, seen, calleeLoadsBase) if found is not None
                else Verdict())
    verdict = traceAccesses(place.instructions, place.address, calleeCheck, isa, entry, locate=code.locate,
                            origin=place.origin, loadsBase=loadsBase, boundary=code.isEntry,
                            clobbers=getattr(code, "clobbers", None), bulkProof=getattr(code, "bulkProof", None))
    if seen.cuts == cuts:
        verdicts[key] = verdict
    return verdict


def sectionVerdict(disassembleSection, section, isa=X86, entry=None, seen=None):
    """The Verdict of the function of @p section (placeVerdict() from its entry), in the code of
    @p disassembleSection (a function that disassembles a section, or an ObjectCode)."""
    code = codeOf(disassembleSection, isa)
    place = code.function(section)
    return placeVerdict(code, place, isa, entry, seen) if place is not None else Verdict()


def problemsOf(name, verdict):
    """The messages of a Verdict that proves nothing, for the row or function @p name."""
    if verdict.proves():
        return []
    problems = []
    if not verdict.complete:
        problems.append(f"{name}: the trace passed its budget of {TRACE_BUDGET} states: nothing proven")
    elif not verdict.fed:
        problems.append(f"{name}: no sign select feeds an access: the Spectre mask was folded or lost")
    # Each access once, however many paths reach it.
    problems += [f"{name}: an access through the memory's base no sign select masks, at {access}"
                 for access in dict.fromkeys(verdict.unmasked)]
    problems += [f"{name}: no code found for the branch or call at {edge}: nothing past it is proven"
                 for edge in dict.fromkeys(verdict.unfollowed)]
    return problems


def findings(disassembleSection, operations, isa=X86):
    """The handlers whose mask feeds no access, or that access the guest's memory 0 past it, as messages;
    @p disassembleSection gives a section's disassembly with its relocations, or an empty string where the objects
    have no such section (or is an ObjectCode)."""
    code = codeOf(disassembleSection, isa)
    problems = []
    for value, name, loadsBase in operations:
        place = code.function(handlerSection(value))
        if place is None:
            problems.append(f"{name}: no handler in the object")
            continue
        problems += problemsOf(name, placeVerdict(code, place, isa, handlerEntry(isa), loadsBase=loadsBase))
    return problems


def pointerKinds(instruction, isa, kindOf, poisoned):
    """What each value @p instruction loads from memory is (pointerWrites()): a pointer where every register of its
    address is one, and no store of the path has @p poisoned what a load reads."""
    flow = isa.pointerFlow(instruction)
    loads = [flow[1]] if flow[0] == "load" else flow[1] if flow[0] == "derived" else []
    return ["pointer" if not poisoned and all(kindOf(register) == "pointer" for register in registers) else None
            for registers in loads]


def poisons(instruction, isa, kindOf):
    """Whether @p instruction stores a value that is no pointer (an immediate is one) to memory the stack is not: a
    load from there may read it back, so no later load of the path is known (pointerWrites())."""
    stored = isa.stored(instruction)
    return stored is not None and stored[1] != [isa.STACK_POINTER] and any(
        kindOf(register) != "pointer" for register in stored[0])


def pointerWrites(instruction, isa, destinations, reads, overwrites, kindOf, poisoned):
    """{register: "pointer", "frame" or None} of every register @p instruction may write (@p destinations, with @p reads
    its sources, and the destinations themselves unless it @p overwrites them), by what each register held before it
    (@p kindOf, given a register: "frame", "pointer" or None; isa.pointerFlow()). A pointer is the interpreter's own: an
    argument's, a constant, or what is loaded through or computed from nothing but pointers, as the context's structures
    and the code's immediates are. A frame is an address of the frame or the stack: what is loaded through it is the
    guest's or a spill, not known, and so is any load once the path has stored what is no pointer (@p poisoned,
    poisons()). Whatever is not understood writes nothing known, to every register it names and to those it writes
    without naming (isa.IMPLICIT_WRITES).

    A pointer offset by the code's immediates, the base by a memory argument's offset among them, is not masked,
    and need not be: the validator bounded each immediate against the memory's declared limits, and a guest that
    chose one chose a fixed address no misspeculated branch moves; only a runtime value of the guest's, which the
    frame holds, can reach past the memory, and that the mask bounds."""
    flow = isa.pointerFlow(instruction)
    written = {register: None for pattern, registers in isa.IMPLICIT_WRITES if re.match(pattern, instruction.mnemonic)
               for register in registers}
    if flow[0] == "none":
        return written
    if flow[0] == "constant":
        return written | {register: "pointer" for register in destinations if not register.startswith("slot:")}
    if flow[0] == "unknown":
        return written | {register: None for operand in instruction.operands for register in isa.named(operand)}
    loaded = pointerKinds(instruction, isa, kindOf, poisoned)
    if flow[0] == "load":
        kind = loaded[0]
    else:
        sources = [*reads, *([] if overwrites else destinations)]
        kinds = [None if register.startswith("slot:") else kindOf(register)
                 for register in sources] + loaded
        kind = None if None in kinds else "frame" if "frame" in kinds else "pointer"
    return written | {register: kind for register in destinations if not register.startswith("slot:")}


def functionFindings(disassembleSection, sections, isa=X86):
    """The CHECKED_FUNCTIONS instantiations among @p sections whose mask feeds no access or that access the guest's
    memory past it, as messages, and how many were checked; none found is a finding of its own."""
    code = codeOf(disassembleSection, isa)
    problems = []
    checked = 0
    for function, arguments, kinds in CHECKED_FUNCTIONS:
        marker = f"{len(function)}{function}I"
        instances = sorted(section for section in sections if section.startswith(f".text._ZN7isoline11interpreter{marker}"))
        for kind, fragment in kinds:
            if not any(fragment in section for section in instances):
                problems.append(f"{function}<{kind}>: no instantiation in the objects")
        for section in instances:
            if not any(fragment in section for _, fragment in kinds):
                problems.append(f"{section[len('.text.'):]}: an instantiation of no kind CHECKED_FUNCTIONS lists")
        entry = dict(zip(isa.ARGUMENTS, arguments))
        for section in instances:
            checked += 1
            problems += problemsOf(section[len(".text."):], sectionVerdict(code, section, isa, entry))
    return problems, checked


def operationEntries(relocationsText, count):
    """The entry of each operation, by OperationId, in the one run of @p count table relocations into one section
    of @p relocationsText (objdump -r of a data section): (section, [offset, ...]); None where there is none."""
    entries = []
    for line in relocationsText.splitlines():
        match = TABLE_RELOCATION.match(line.strip())
        if match:
            entries.append((int(match.group(1), 16), match.group(2), match.group(3), int(match.group(4) or "0", 16)))
    runs = []
    for entry in entries:
        stride = 8 if entry[1] == "R_X86_64_64" else 4
        if runs and runs[-1][-1][1] == entry[1] and runs[-1][-1][2] == entry[2] and runs[-1][-1][0] + stride == entry[0]:
            runs[-1].append(entry)
        else:
            runs.append([entry])
    tables = [run for run in runs if len(run) == count]
    if len(tables) != 1:
        return None
    table = tables[0]
    first = table[0][0]
    # An absolute entry is the target; a relative one (S + A - P) its target less its distance from the table.
    targets = [addend if kind == "R_X86_64_64" else addend - (offset - first) for offset, kind, _, addend in table]
    return table[0][2], targets


def loopFindings(dispatch, disassembleSection, relocationsOf, operations, count, isa=X86):
    """The rows of a loop dispatch (Threaded or Switch) whose traced code feeds no access from a mask, as messages."""
    located = None
    for relocations in relocationsOf():
        located = operationEntries(relocations, count)
        if located is not None:
            break
    if located is None:
        return [f"{dispatch}: no table of {count} operation entries in the object"]
    section, targets = located
    code = codeOf(disassembleSection, isa)
    loop = code.function(section)
    if loop is None:
        return [f"{dispatch}: no code in {section}, which its table points into"]
    # Outside -ffunction-sections (GCC's) the section holds other functions too: the loop is the one its operations
    # are in.
    loop = code.entryOf(loop.origin, min(targets)) or loop
    code.operationEntries[loop.origin] = frozenset(targets)
    entry = loopEntry(code, loop, isa)
    if entry is None:
        return [f"{dispatch}: no path from its entry reaches its dispatch"]
    problems = []
    for value, name, loadsBase in operations:
        place = Place(loop.origin, loop.instructions, targets[value], loop.function)
        problems += problemsOf(f"{dispatch} {name}", placeVerdict(code, place, isa, entry, loadsBase=loadsBase))
    return problems


def loopEntry(code, loop, isa=X86):
    """What the registers and stack slots of the loop function @p loop hold where it dispatches its first operation
    ({key: value}), from its entry, given its State (STATE_FIELDS) in the first argument; None where no path reaches an
    indirect jump. The State's fields stay where the prologue put them for every operation after: a target of the
    table is entered from every dispatch, so what it reads of them is where the first dispatch left them."""
    states = []
    traceAccesses(loop.instructions, loop.address, lambda *_: Verdict(), isa, {isa.ARGUMENTS[0]: STATE},
                  locate=code.locate, origin=loop.origin, boundary=code.isEntry, dispatched=states.append,
                  clobbers=getattr(code, "clobbers", None), bulkProof=getattr(code, "bulkProof", None))
    if not states:
        return None
    entry = states[0]
    for state in states[1:]:
        entry = dict(meetStates((None, None, frozenset(entry.items()), None, False),
                                (None, None, frozenset(state.items()), None, False))[2])
    return entry


# A symbol of objdump -t: value, the 7 flag columns, its section, size and name (GNU's and LLVM's alike).
SYMBOL = re.compile(r"^([0-9a-f]+) (.{7}) (\S+)\s+([0-9a-f]+)\s+(?:\.hidden\s+)?(\S+)$", re.MULTILINE)


class ObjectCode:
    """The code of a build's objects, as the traces walk it, by @p run (objdump with the given arguments, its
    standard output): a function is found in @p primary first, then in the first other of @p objects that defines it
    (a callee in another translation unit, as the switch's cold operations are), and a branch stays in the object it
    leaves: the .text.unlikely a jump of callFunction() goes to is its own object's. Each section is disassembled
    once, whole, so that a branch past a function's symbol lands on code too."""

    def __init__(self, run, objects, primary, isa=X86):
        self.run = run
        self.objects = [primary] + [path for path in objects if path != primary]
        self.isa = isa
        self.sections = {}
        self.symbols = {}
        self.clobbered = {}
        self.code = {}
        self.bulkProofs = {}
        self.places = {}
        self.functions = {}
        self.entries = {}
        # placeVerdict()'s verdicts of the traces that no recursion cut.
        self.verdicts = {}
        # A loop dispatch's operation entries, by the origin of its function (loopFindings()): entries isEntry() knows
        # as a function's, so that no path falls through from one operation into the next.
        self.operationEntries = {}

    def preferring(self, primary):
        """This code with @p primary searched first, sharing what was disassembled already."""
        other = ObjectCode(self.run, self.objects, primary, self.isa)
        other.sections, other.symbols, other.code = self.sections, self.symbols, self.code
        other.places, other.verdicts, other.entries = self.places, self.verdicts, self.entries
        other.bulkProofs = self.bulkProofs
        return other

    def sectionNames(self, path):
        if path not in self.sections:
            self.sections[path] = set(re.findall(r"^\s*\d+\s+(\S+)", self.run("-h", path), re.MULTILINE))
        return self.sections[path]

    def symbolTable(self, path):
        """[(value, section, size, name)] of the functions @p path defines."""
        if path not in self.symbols:
            self.symbols[path] = [(int(value, 16), section, int(size, 16), name)
                                  for value, flags, section, size, name in SYMBOL.findall(self.run("-t", path))
                                  if flags.strip().endswith("F") and section.startswith(".text")]
        return self.symbols[path]

    def instructions(self, path, section):
        if (path, section) not in self.code:
            text = self.run("-dr", "--no-show-raw-insn", "-j", section, path)
            self.code[(path, section)] = parseInstructions(text, self.isa) if "<" in text else {}
        return self.code[(path, section)]

    def functionAt(self, path, section, address):
        """The function of @p path whose code in @p section holds @p address; None where none does."""
        return next((name for value, where, size, name in self.symbolTable(path)
                     if where == section and value <= address < value + max(size, 1)), None)

    def function(self, name):
        """The Place of the entry of the function of section @p name (.text.<symbol>), or of the symbol where it has
        no section of its own (an ordinary function, outside -ffunction-sections); None where no object has it."""
        if name not in self.functions:
            self.functions[name] = self.findFunction(name)
        return self.functions[name]

    def findFunction(self, name):
        symbol = name[len(".text."):] if name.startswith(".text.") else None
        for path in self.objects:
            if name in self.sectionNames(path):
                instructions = self.instructions(path, name)
                if instructions:
                    return Place((path, name), instructions, min(instructions), symbol)
        for path in self.objects:
            for value, section, _, defined in self.symbolTable(path):
                if defined == symbol:
                    instructions = self.instructions(path, section)
                    if value in instructions:
                        return Place((path, section), instructions, value, symbol)
        return None

    def bulkProof(self, symbol):
        """Why the body of the bulk function @p symbol (UNPROVEN_BULK_CALLS) is not proven bounded by its count
        (boundedBody()), or None where it is."""
        return bulkProofOf(self, symbol)

    def clobbers(self, origin, symbol, seen=frozenset()):
        """The registers a call of @p symbol (or, an int, of the function at that address of @p origin's section: a
        call the assembler resolved) from @p origin's object may write, of Isa.CLOBBERED: those its code
        names, in any operand, or writes without naming (IMPLICIT_WRITES), and its callees', to any depth. GCC keeps
        a caller's value in a register the callee is seen not to write (-fipa-ra), which only its own translation unit
        can see: every one of CLOBBERED where the code is not wholly known, a function of another object, a branch
        or a jump that leaves its symbol's range, an indirect call or jump, or a recursion."""
        everything = frozenset(self.isa.CLOBBERED)
        path = origin[0]
        if isinstance(symbol, int):
            symbol = next((name for value, section, _, name in self.symbolTable(path)
                           if section == origin[1] and value == symbol), None)
        defined = next(((value, section, size) for value, section, size, name in self.symbolTable(path)
                        if name == symbol), None)
        if defined is None or symbol in seen or path is None:
            return everything
        key = (path, symbol)
        if key in self.clobbered:
            return self.clobbered[key]
        value, section, size = defined
        named = set()
        for address, instruction in self.instructions(path, section).items():
            if not value <= address < value + size:
                continue
            flow = self.isa.control(instruction)
            if self.isa.isCall(instruction):
                callee = calledSymbol(instruction) or self.isa.callTarget(instruction)
                named |= everything if callee is None else self.clobbers((path, section), callee, seen | {symbol})
            elif self.isa.isIndirectJump(instruction) or flow[0] in ("jump", "branch") and (
                    instruction.relocations or not value <= flow[1] < value + size):
                named |= everything
            named |= set(self.isa.named(*instruction.operands))
            named |= {register for operand in instruction.operands
                      for register in self.isa.addressRegisters(operand) or ()}
            named |= {register for pattern, registers in self.isa.IMPLICIT_WRITES
                      if re.match(pattern, instruction.mnemonic) for register in registers}
        self.clobbered[key] = frozenset(named) & everything
        return self.clobbered[key]

    def entryOf(self, origin, address):
        """The Place of the entry of the function of @p origin's section whose code holds @p address, by the symbol
        table (functionAt()); None where none does."""
        path, section = origin
        start = next(((value, name) for value, where, size, name in self.symbolTable(path)
                      if where == section and value <= address < value + max(size, 1)), None)
        return None if start is None else Place(origin, self.instructions(path, section), start[0], start[1])

    def isEntry(self, origin, address):
        """Whether a function of @p origin's object, or an operation, has its entry at @p address of @p origin's
        section."""
        if address in self.operationEntries.get(origin, ()):
            return True
        if origin not in self.entries:
            path, section = origin
            self.entries[origin] = {value for value, where, _, _ in self.symbolTable(path) if where == section}
        return address in self.entries[origin]

    def locate(self, origin, symbol, offset):
        """The Place @p offset into @p symbol (a section, a local function such as a *.cold part, or None: the section
        of @p origin) of @p origin's object; None where that is no instruction."""
        key = (origin, symbol, offset)
        if key not in self.places:
            self.places[key] = self.find(origin, symbol, offset)
        return self.places[key]

    def find(self, origin, symbol, offset):
        path, section = origin
        if symbol is not None and symbol.startswith("."):
            section = symbol
        elif symbol is not None:
            defined = next(((value, where) for value, where, _, name in self.symbolTable(path) if name == symbol), None)
            if defined is None:
                return None
            offset += defined[0]
            section = defined[1]
        instructions = self.instructions(path, section)
        if offset not in instructions:
            return None
        return Place((path, section), instructions, offset, self.functionAt(path, section, offset))


def offsetsOf(table, isa, through, value):
    """The offsets @p table (CHAINED_FIELDS' rows, or LOADED_FIELDS' with @p through None) names for @p isa, where
    what is loaded through @p through is @p value."""
    return [row[-2] for row in table if row[0] == isa.name and row[-1] == value
            and (through is None or row[1] == through)]


# The layout probes (src/isoline/interpreter/SpectreLayoutProbes.cpp), by symbol, and the offsets each one's code must
# load at on an ISA, from the tables they pin: the fields a trace reads the objects by. A field moved is a probe that
# loads elsewhere, a finding on that very target.
LAYOUT_PROBES = (
    ("isolineSpectreProbeSharedBase", lambda isa: offsetsOf(LOADED_FIELDS, isa, None, BASE)),
    ("isolineSpectreProbeSharedLength", lambda isa: offsetsOf(LOADED_FIELDS, isa, None, SIZE)),
    ("isolineSpectreProbeMemoryShared", lambda isa: offsetsOf(CHAINED_FIELDS, isa, POINTER, SHARED)),
    ("isolineSpectreProbeUnsharedBytes", lambda isa: [
        *offsetsOf(CHAINED_FIELDS, isa, POINTER, STORAGE), *offsetsOf(CHAINED_FIELDS, isa, STORAGE, VTABLE),
        *(slot for name, _, slot, _ in VIRTUAL_RESULTS if name == isa.name)]),
    ("isolineSpectreProbeTableBegin", lambda isa: offsetsOf(CHAINED_FIELDS, isa, TABLE, BASE)),
    ("isolineSpectreProbeTableEnd", lambda isa: offsetsOf(CHAINED_FIELDS, isa, TABLE, TABLE_END)),
)


def probeOffsets(place, isa):
    """The displacements the probe at @p place loads at, up to its return or tail call: its loads through a register
    (Isa.fieldLoads()) and the slot of a call through a vtable (Isa.virtualSlot())."""
    offsets = []
    for address in sorted(place.instructions):
        if address < place.address:
            continue
        instruction = place.instructions[address]
        offsets += [offset for offset, _ in isa.fieldLoads(instruction).values()]
        if (method := isa.virtualSlot(instruction)) is not None:
            offsets.append(method[1])
        if isa.control(instruction)[0] in ("stop", "jump"):
            break
    return offsets


def layoutFindings(code, isa):
    """The LAYOUT_PROBES that @p code has none of, or whose code does not load at every offset the tables name for
    @p isa: the layout the traces read the objects by has moved."""
    problems = []
    for symbol, expected in LAYOUT_PROBES:
        place = code.function(f".text.{symbol}")
        if place is None:
            problems.append(f"{symbol}: no layout probe among the objects (SpectreLayoutProbes.cpp)")
            continue
        loaded = probeOffsets(place, isa)
        if not expected(isa) or any(loaded.count(offset) < expected(isa).count(offset) for offset in expected(isa)):
            problems.append(f"{symbol}: loads at {[hex(offset) for offset in loaded]}, where the tables name "
                            f"{[hex(offset) for offset in expected(isa)]} on {isa.name}: the layout moved")
    return problems


# Each dispatch's object, by the file stem of its source: what --dispatches names is checked in it.
DISPATCH_OBJECTS = {"tailcall": "TailCallMemory", "threaded": "ThreadedDispatch", "switch": "SwitchDispatch"}


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--dispatches", required=True, nargs="+")
    parser.add_argument("--object", required=True, nargs="+", action="extend")
    parser.add_argument("--objdump", default="objdump")
    parser.add_argument("--operations", default=str(OPERATIONS))
    parser.add_argument("--inline-atomics", default=str(INLINE_ATOMICS))
    arguments = parser.parse_args(argv)
    sources = (pathlib.Path(arguments.operations).read_text(), pathlib.Path(arguments.inline_atomics).read_text())
    rows = operationRows(*sources)
    operations = checkedOperations(*sources)
    # A CMake list reaches the script as one argument where the generator expression is not expanded.
    objects = [path for argument in arguments.object for path in argument.split(";") if path]
    def objectNamed(stem):
        found = [path for path in objects if pathlib.Path(path).name.startswith(f"{stem}.")]
        return found[0] if len(found) == 1 else None
    def run(*command):
        return subprocess.run([arguments.objdump, *command], capture_output=True, text=True, check=False)
    def objdump(*command):
        return run(*command).stdout
    codes = {}
    def codeOfObject(path, isa):
        """The objects' code, @p path searched first, one disassembly of each section per ISA."""
        if isa not in codes:
            codes[isa] = ObjectCode(objdump, objects, path, isa)
        return codes[isa].preferring(path)
    def relocationsOf(path):
        """The relocation listings of @p path's data sections, one per section: split from one objdump -r, which
        GNU's and LLVM's objdump print alike, where -j of a data section lists nothing under LLVM's."""
        def sections():
            blocks = re.split(r"^RELOCATION RECORDS FOR \[(\S+)\]:$", run("-r", path).stdout, flags=re.MULTILINE)
            for name, block in zip(blocks[1::2], blocks[2::2]):
                if re.match(r"\.(?:rodata|data\.rel\.ro)", name):
                    yield block
        return sections
    dispatches = [name for argument in arguments.dispatches for name in argument.split(";") if name]
    unknown = [name for name in dispatches if name not in DISPATCH_OBJECTS]
    if unknown or not dispatches:
        print(f"check-spectre-select: --dispatches takes {', '.join(DISPATCH_OBJECTS)}, not {dispatches}",
              file=sys.stderr)
        return 2
    paths = {name: objectNamed(DISPATCH_OBJECTS[name]) for name in dispatches}
    missing = [DISPATCH_OBJECTS[name] for name, path in paths.items() if path is None]
    if missing:
        print(f"check-spectre-select: no one object of {', '.join(missing)} among {objects}", file=sys.stderr)
        return 2
    count = len(rows)
    problems = []
    checked = []
    for dispatch, path in paths.items():
        header = run("-f", path).stdout
        isa = next((isa for marker, isa in ISAS.items() if marker in header), None)
        if isa is None:
            print(f"check-spectre-select: {dispatch}: an object of neither {' nor '.join(ISAS)}, not checked")
            continue
        if dispatch == "tailcall":
            problems += findings(codeOfObject(path, isa), operations, isa)
            checked.append(dispatch)
            continue
        if isa is not X86:
            print(f"check-spectre-select: {dispatch}: its table is read on x86-64 objects only, not checked")
            continue
        problems += loopFindings(dispatch, codeOfObject(path, isa), relocationsOf(path), operations, count, isa)
        checked.append(dispatch)
    functionsChecked = 0
    if checked:
        first = paths[checked[0]]
        header = run("-f", first).stdout
        isa = next(isa for marker, isa in ISAS.items() if marker in header)
        code = codeOfObject(first, isa)
        sections = set().union(*(code.sectionNames(path) for path in objects))
        functionProblems, functionsChecked = functionFindings(code, sections, isa)
        problems += functionProblems
        problems += layoutFindings(code, isa)
    for problem in problems:
        print(problem)
    if problems:
        print(f"check-spectre-select: {len(problems)} findings over {len(operations)} masked rows and "
              f"{functionsChecked} access functions", file=sys.stderr)
        return 1
    print(f"check-spectre-select: {len(operations)} masked rows under {', '.join(checked)} and {functionsChecked} "
          "access functions feed their accesses from a sign select, every access through the base masked where "
          "the base is an argument")
    return 0


if __name__ == "__main__":
    sys.exit(main())
