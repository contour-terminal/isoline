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
# The functions checked by their symbols, every instantiation in the objects, the argument that holds the
# guest memory's base, and the kinds of instantiation each must have, by the mangled fragment of the template
# argument that tells them apart: accessMemory<Id, Bytes>(state, base, size, offset, lane), the access of a
# memory other than memory 0, which its rows reach through a table of function pointers no trace follows, so
# that each table's instantiations are the trace's roots: PlainBytes, an unshared memory's (load.indexed and
# store.indexed, detail::IndexedAccessFunctions), and SharedBytes, a shared memory's relaxed accesses
# (load.shared and store.shared, detail::SharedAccessFunctions). A kind with no instantiation, and an
# instantiation of no kind listed here, are findings: neither table's accesses go unchecked unseen.
CHECKED_FUNCTIONS = (("accessMemory", 1, (("PlainBytes", "10PlainBytesE"), ("SharedBytes", "11SharedBytesE"))),)
# The sharings of the InlineAtomics.def rows whose memory's base the handler loads itself, from the store through its
# context: the shared.* rows, a shared memory's (SharedLinearMemory's base). Its base is in no argument and no
# trace can tell it from the pointers loaded beside it, so a guarded trace holds every access to the mask that it
# cannot prove the interpreter's own (traceAccesses()). operationRows() tags each row with its sharing, so no name
# is parsed.
LOADED_BASE_SHARINGS = frozenset({"Shared"})
# The handler argument that holds memory 0's base (Handler: pc, fp, context, memory0, memory0Size, stepsLeft).
HANDLER_BASE_ARGUMENT = 3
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
    return [(index, name, sharing in LOADED_BASE_SHARINGS) for index, (name, form, family, sharing) in enumerate(rows)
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
        how it leaves the flags and from what, and the base its addressing writes back."""
        if self.facts is None:
            self.facts = (isa.accesses(self), isa.control(self), isa.isCall(self), isa.destinations(self),
                          isa.sources(self), isa.operation(self), isa.zeroes(self), isa.flagsEffect(self),
                          isa.flagSources(self), isa.writeback(self))
        return self.facts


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
    # Arguments a result returned in memory takes before the first: its pointer is the first argument (rdi).
    RESULT_POINTER = 1
    # Where a branch's PC-relative relocation goes, from its addend: the rel32 field is the instruction's last 4
    # bytes, and the processor adds it to the next instruction's address (S + A - P + 4).
    BRANCH_ADDEND = 4
    CLOBBERED = {"rax", "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11"}
    STACK = ("rsp", "rbp")
    PREFIXES = {"rep", "repz", "repe", "repnz", "repne", "lock", "cs", "ds", "es", "fs", "gs", "ss", "notrack",
                "bnd", "data16"}
    # The transfer table (TRANSFERS): each row's mnemonics and the operation they are, of 64-bit registers only
    # (operation()). sar spreads a sign only by 63: a 32-bit one's count is masked to 31.
    ROWS = ((r"^movq?$", "copy"), (r"^sarq?$", "spread"), (r"^notq?$", "not"), (r"^andq?$", "and"),
            (r"^(addq?|leaq?)$", "combine"), (r"^cmov[a-z]+$", "select"))
    # The conditions on the sign (SIGN_CONDITIONS), by their names: what the mask's select is conditioned on (the
    # sign of the items left). A select on equality or on a carry (a choice of memory, std::min()) is no mask.
    CONDITIONS = {"s": "negative", "l": "negative", "nge": "negative", "ns": "nonnegative", "ge": "nonnegative",
                  "nl": "nonnegative"}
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
                       (r"^((i?mul|i?div)[bwlq]?|cqto|cltd|cwtd|cltq|cwtl|cbtw|cqo|cdqe?)$", ("rax", "rdx")),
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
        implicit = [register for pattern, registers in cls.IMPLICIT_STORES if re.match(pattern, instruction.mnemonic)
                    for register in registers]
        return [*cls.named(*operands[:-1]), *implicit], address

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
        """What @p operand gives an operation (TRANSFERS): ("register", name), ("slot", slot), ("constant",) for an
        immediate, or ("memory",) for what is loaded."""
        if operand.startswith("$"):
            return ("constant",)
        if (register := cls.register(operand)) is not None:
            return ("register", register)
        return ("slot", slot) if (slot := cls.stackSlot(operand)) else ("memory",)

    @classmethod
    def operation(cls, instruction):
        """The row of the transfer table @p instruction is (TRANSFERS): (operation, destination, whether every
        register it names is a 64-bit one, its sources' terms, a select's sign condition), or None. AT&T's
        destination is the last operand, and a two-operand one reads it too: `and %a, %b` is b & a, and
        `cmovCC %a, %b` chooses a where the condition holds, b where it does not."""
        mnemonic = instruction.mnemonic
        operands = instruction.operands
        kind = next((kind for pattern, kind in cls.ROWS if re.match(pattern, mnemonic)), None)
        if kind is None or not operands or (destination := cls.term(operands[-1]))[0] not in ("register", "slot"):
            return None
        wide = all(cls.ALIASES.get(operand[1:]) == operand[1:] for operand in operands if cls.register(operand))
        condition = None
        if kind == "spread" and operands[0] != "$0x3f":
            return None
        if kind == "spread":
            sources = [destination]
        elif kind in ("copy", "not"):
            sources = [cls.term(operands[0])]
        elif kind == "combine" and mnemonic.startswith("lea"):
            sources = [("register", register) for register in cls.addressRegisters(operands[0]) or []]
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
    def flagSources(cls, instruction):
        """The registers whose values @p instruction sets the flags from: every one it names."""
        return cls.named(*instruction.operands)

    @classmethod
    def writeback(cls, instruction):
        """The base register @p instruction's addressing writes back: none on x86-64 (push and pop write the stack
        pointer, which is the stack's whatever it holds)."""
        return None

    @classmethod
    def accesses(cls, instruction):
        """The address registers of every memory operand @p instruction accesses (lea and nop access none)."""
        if instruction.mnemonic.startswith(("lea", "nop", "prefetch")) or cls.isCall(instruction):
            return []
        return [registers for operand in instruction.operands
                if (registers := cls.addressRegisters(operand)) is not None]


class AArch64:
    """AArch64 as objdump prints it: the destination is the first operand."""

    name = "aarch64"
    ARGUMENTS = tuple(f"x{number}" for number in range(8))
    # Arguments a result returned in memory takes before the first: none, its pointer is x8.
    RESULT_POINTER = 0
    # A branch's relocation (JUMP26, CONDBR19, CALL26) is relative to the branch itself: its addend is the target.
    BRANCH_ADDEND = 0
    CLOBBERED = {f"x{number}" for number in range(19)}
    STACK = ("sp", "x29")
    # The transfer table's rows (X86.ROWS): a register's copy, its sign spread (asr by 63), its complement, and,
    # bic (a & ~b), an offset added, a select and csetm (all ones where the condition holds).
    ROWS = ((r"^mov$", "copy"), (r"^asr$", "spread"), (r"^mvn$", "not"), (r"^ands?$", "and"), (r"^bics?$", "bic"),
            (r"^add$", "combine"), (r"^cs(el|inv|neg|inc)$", "select"), (r"^csetm$", "condition"))
    CONDITIONS = {"mi": "negative", "lt": "negative", "pl": "nonnegative", "ge": "nonnegative"}
    SETS_FLAGS = re.compile(r"^(cmp|cmn|tst|adds|subs|ands|bics|negs|adcs|sbcs|ngcs)$")
    CLOBBERS_FLAGS = re.compile(r"^(ccmp|ccmn|fcmpe?|fccmpe?|msr|setf8|setf16|rmif|cfinv|axflag|xaflag)$")
    STORES = re.compile(r"^(st[a-z0-9]*)$")
    LOADS = re.compile(r"^(ld[a-z0-9]*)$")
    NO_DESTINATION = re.compile(r"^(cmp|cmn|tst|ccmp|ccmn|fcmp[e]?|nop|prfm|prfum|hint|bti|brk|dmb|dsb|isb)$")
    READS_DESTINATION = re.compile(r"^(movk|bfi|bfxil|bfm|ins|mov\.)$")
    MEMORY = re.compile(r"\[([^\]]*)\]")
    REGISTER = re.compile(r"^([xwvqdshb])(\d+)$")
    # A load of one register (X86.LOADS); the pair, exclusive, acquiring and atomic loads are not understood.
    SINGLE_LOADS = re.compile(r"^ldu?r(b|h|sb|sh|sw)?$")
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
        which keeps what it is; any other instruction with a memory operand, a pair's load or an atomic one, is not
        understood."""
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

    @classmethod
    def stackSlot(cls, operand):
        registers = cls.addressRegisters(operand)
        if registers and len(registers) == 1 and registers[0] in cls.STACK:
            return f"slot:{operand}"
        return None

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
        if operand.startswith("#") or operand in ("xzr", "wzr"):
            return ("constant",)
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
        shapes = {"copy": (2,), "spread": (3,), "not": (2,), "and": (3, 4), "bic": (3, 4), "combine": (3, 4),
                  "select": (4,), "condition": (2,)}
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
        if len(operands) > 2:
            sources.append(cls.term(operands[2], operands[3] if len(operands) == 4 else None))
        return kind, destination, wide, sources, condition

    @classmethod
    def flagsEffect(cls, instruction):
        """X86.flagsEffect(): only the S-suffixed operations and the comparisons set them."""
        if cls.isCall(instruction) or cls.CLOBBERS_FLAGS.match(instruction.mnemonic):
            return None
        return "set" if cls.SETS_FLAGS.match(instruction.mnemonic) else "keep"

    @classmethod
    def flagSources(cls, instruction):
        """X86.flagSources(): every register a comparison names, every source of an operation."""
        operands = instruction.operands
        return cls.named(*(operands if cls.NO_DESTINATION.match(instruction.mnemonic) else operands[1:]))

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
        return [registers for operand in instruction.operands
                if (registers := cls.addressRegisters(operand)) is not None]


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
        # placeVerdict()'s verdicts of the traces that no recursion cut.
        self.verdicts = {}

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


def asVerdict(result):
    """A callee check's result as a Verdict: a bool from a test's callee proves or does not, nothing more."""
    return result if isinstance(result, Verdict) else Verdict(fed=bool(result))


# The abstract value a register or a tracked stack slot holds on a path (traceAccesses()), exactly one each:
# - ("guest", site, roots): a runtime value of the guest's, or computed from one. The site of its definition (an
#   instruction and the register it wrote) names it: a copy keeps the name, a redefinition gives a new one, and
#   roots are the sites it was computed from, its own among them.
# - ("spread", roots) and ("notspread", roots): the sign spread (all ones or all zeros) of a value computed from
#   roots, and its complement.
# - MASKED: a guest's address the mask forced into the memory's range.
# - POINTER and FRAME, the safe ones (pointerWrites()): the interpreter's own pointer or a constant, and an address
#   of the frame or the stack, through which what is loaded is the guest's.
# - UNKNOWN: anything else, and what an instruction or form the transfer table has no row for leaves.
UNKNOWN = ("unknown",)
MASKED = ("masked",)
POINTER = ("pointer",)
FRAME = ("frame",)


def rootsOf(value):
    """The sites @p value was computed from: a guest value's, or the value a sign spread is of."""
    if value is None or value[0] not in ("guest", "spread", "notspread"):
        return frozenset()
    return value[2] if value[0] == "guest" else value[1]


def isGuestOf(value, roots):
    """Whether @p value is a guest value defined at one of @p roots: the value a spread of @p roots is computed from."""
    return value is not None and value[0] == "guest" and value[1] in roots


def maskOfAnd(values, safes, flags, condition):
    """a & b: a subset of the bits of either, so the mask's value where either is; and the guest's value with the
    complement of a sign spread computed from it cleared, rangeMask()'s arithmetic as GCC keeps it (sar, not, and)."""
    if MASKED in values:
        return MASKED
    first, second = values
    return MASKED if any(other is not None and other[0] == "notspread" and isGuestOf(value, other[1])
                         for value, other in ((first, second), (second, first))) else None


def maskOfBic(values, safes, flags, condition):
    """a & ~b: a subset of a's bits, so the mask's value where a is; and the guest's value with a sign spread
    computed from it cleared (asr and bic, or bic with the spread folded into its shifted operand)."""
    value, cleared = values
    if value == MASKED or (cleared is not None and cleared[0] == "spread" and isGuestOf(value, cleared[1])):
        return MASKED
    return None


def maskOfSelect(values, safes, flags, condition):
    """A select on the sign of a value computed from the guest's (the flags' roots), choosing a safe value or the
    mask's where it is negative and that guest's value where it is not, is the mask (cmovns, csel ..., mi). Any
    other is the mask's only where every source is; safe only where every source is (pointerWrites()), and a new
    guest value otherwise, which a spread matches only where it is computed from that select."""
    if condition is not None and flags is not None:
        chosen = 0 if condition == "negative" else 1
        if (safes[chosen] or values[chosen] == MASKED) and isGuestOf(values[1 - chosen], flags):
            return MASKED
    return MASKED if all(value == MASKED for value in values) else None


# The transfer table: what each operation of an Isa's ROWS makes of its sources' values (@p values, None for
# what no row knows, and whether each is safe, @p safes), the flags' roots and a select's sign condition. A row
# answers None where it makes nothing of them: the instruction is then what any other is (traceAccesses()).
TRANSFERS = {
    # A copy is the value it copies: a copy of the guest's value made after its spread still matches it.
    "copy": lambda values, safes, flags, condition: values[0],
    # sar $63 / asr #63 of a 64-bit register: the sign spread of the value, all ones or all zeros.
    "spread": lambda values, safes, flags, condition: ("spread", rootsOf(values[0])),
    "not": lambda values, safes, flags, condition: (
        ("notspread", values[0][1]) if values[0] is not None and values[0][0] == "spread" else
        ("spread", values[0][1]) if values[0] is not None and values[0][0] == "notspread" else None),
    "and": maskOfAnd,
    "bic": maskOfBic,
    # An offset added to a safe base (add, lea, a scaled index): the mask's value where every source is the
    # mask's or safe, as the masked address is formed from memory 0's base.
    "combine": lambda values, safes, flags, condition: (
        MASKED if MASKED in values and all(value == MASKED or safe for value, safe in zip(values, safes)) else None),
    "select": maskOfSelect,
    # csetm: all ones where the condition holds: the sign spread of what set the flags, or its complement.
    "condition": lambda values, safes, flags, condition: (
        None if condition is None or flags is None else
        ("spread" if condition == "negative" else "notspread", flags)),
}


def scrubbed(value, sites):
    """@p value once @p sites are defined again: a guest value of one of them is no longer the one they hold now,
    and a spread computed from them is no longer computed from it."""
    if value is None or not sites.intersection(rootsOf(value)):
        return value
    if value[0] == "guest":
        return UNKNOWN if value[1] in sites else ("guest", value[1], value[2] - sites)
    return (value[0], value[1] - sites)


def entryValue(key):
    """What @p key holds where no instruction of the path wrote it: a register, what it held at the trace's entry, a
    guest value of its own; a stack slot, nothing known."""
    return UNKNOWN if key.startswith("slot:") else ("guest", ("entry", key), frozenset({("entry", key)}))


def meetValues(first, second, phi):
    """What a register holds where paths that hold @p first and @p second join: what both hold, or less. Two guest
    values are a new one, @p phi, the join's, computed from what both are computed from."""
    if first == second:
        return first
    if first[0] == "guest" and second[0] == "guest":
        return ("guest", phi, frozenset({phi}) | (first[2] & second[2]))
    if first[0] == second[0] and first[0] in ("spread", "notspread"):
        return (first[0], first[1] & second[1])
    return UNKNOWN


def meetStates(first, second, guarded):
    """The state that is at most what both @p first and @p second know (traceAccesses(), JOINED_STATES): it masks,
    makes safe and links no more than either, so a path traced from it finds every access either path would."""
    where, address, firstValues, firstBased, firstFlags, firstPoisoned = first
    _, _, secondValues, secondBased, secondFlags, secondPoisoned = second
    firstValues = dict(firstValues)
    secondValues = dict(secondValues)
    values = {key: meetValues(firstValues.get(key, entryValue(key)), secondValues.get(key, entryValue(key)),
                              ("phi", where, address, key))
              for key in firstValues.keys() | secondValues.keys()}
    # The base's registers are safe where the trace is guarded, and only report where it is not.
    based = firstBased & secondBased if guarded else firstBased | secondBased
    flags = None if firstFlags is None or secondFlags is None else firstFlags & secondFlags
    return (where, address, frozenset(values.items()), based, flags, firstPoisoned or secondPoisoned)


def traceAccesses(instructions, start, calleeCheck, isa=X86, tainted=frozenset(), base=frozenset(),
                  budget=None, locate=None, origin=(None, None), guarded=False):
    """The Verdict of the paths from @p start (along every branch, up to an indirect jump or a return): whether the
    mask's value forms the address of a memory access, or of a bulk call's every address and its count, or an
    isoline callee's proof does (@p calleeCheck, given its symbol, or the Place of a function the assembler names by
    its section, and the argument registers the path holds the mask's value and the base in at the call).
    @p tainted are the registers that hold the mask's value at @p start, @p base those holding the guest memory's
    base (a callee's arguments). Every path is followed: every access whose address the base forms must be formed by
    the mask's value too, and a bulk call the mask's value reaches must have every address and its count from it;
    anything else is unmasked.

    Each register and stack slot holds one abstract value (UNKNOWN, MASKED, ...), and an instruction's
    destination gets the value its row of the transfer table makes of its sources' (Isa.ROWS, TRANSFERS): the mask
    is made only there, of a sign select or of the sign spread cleared from the value it is computed from, and kept
    by an and or a bic of it. Of any other instruction, the destination is safe where pointerWrites() takes it for a
    pointer, and a new guest value otherwise; one it is not understood to write, or writes without naming it, is
    unknown. The flags hold the roots of what set them (Isa.flagsEffect()), so that a select is the mask only on
    the sign of a value computed from the one it chooses.

    A branch stays in the function where it targets an instruction of @p instructions, or, by relocation, a section
    symbol or a *.cold part (isEdgeSymbol()), or another instruction of the section of @p origin: @p locate (a
    SectionCode's or an ObjectCode's, given the origin, the symbol or None and the offset) finds that code, and the
    trace follows it with every register's value. A branch by relocation against a function symbol is a tail call,
    conditional or not. A branch or call no code is found for is a finding: what it reaches is not proven.

    A @p guarded trace, a shared row's, whose memory's base the handler loads itself, starts with the pointers its
    arguments hold, and holds every access to the mask or the safe: one with any register that is neither is
    unmasked, one formed in a way the trace does not understand included. The mask's value stays the mask's only by
    a row of the table, and a reload from the stack is not known. Any other trace keeps master's rule: an access is
    the mask's where any register of it is, and whatever is computed from the mask's value is the mask's. The budget
    is TRACE_BUDGET where @p budget is None, read at the call."""
    budget = TRACE_BUDGET if budget is None else budget
    places = {origin: instructions}
    followers = {}
    def following(where, address):
        if where not in followers:
            ordered = sorted(places[where])
            followers[where] = {address: ordered[index + 1] for index, address in enumerate(ordered[:-1])}
        return followers[where].get(address)
    def find(where, symbol, offset):
        place = locate(where, symbol, offset) if locate is not None else None
        if place is not None:
            places.setdefault(place.origin, place.instructions)
        return place
    entry = {register: MASKED for register in tainted}
    if guarded:
        entry |= {isa.ARGUMENTS[index]: POINTER for index in HANDLER_POINTER_ARGUMENTS}
        entry[isa.ARGUMENTS[HANDLER_FRAME_ARGUMENT]] = FRAME
    # (place, address, values, the base's registers, the flags' roots, whether a store poisoned later loads)
    pending = [(origin, start, frozenset(entry.items()), frozenset(base), None, False)]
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
            state = meetStates(joined[place], state, guarded) if place in joined else state
            joined[place] = state
            if state in seen:
                continue
        seen.add(state)
        where, address, held, based, flags, poisoned = state
        code = places[where]
        instruction = code[address]
        (accesses, flow, isCall, (destinations, overwrites), reads, operation, zeroes, flagsEffect, flagSources,
         writeback) = instruction.factsOf(isa)
        values = dict(held)
        def valueOf(key):
            return values[key] if key in values else entryValue(key)
        def safe(register):
            return (valueOf(register) in (POINTER, FRAME) or register in based
                    or register in (isa.STACK_POINTER, isa.STATIC_POINTER))
        def kindOf(register):
            """What @p register holds to pointerWrites(): "frame", "pointer" or None."""
            if register == isa.STACK_POINTER or valueOf(register) == FRAME:
                return "frame"
            return "pointer" if register == isa.STATIC_POINTER or valueOf(register) == POINTER else None
        def masked(registers):
            return {register for register in registers if valueOf(register) == MASKED}
        for registers in accesses:
            maskedOnes = masked(registers)
            if maskedOnes and (not guarded or all(register in maskedOnes or safe(register) for register in registers)):
                verdict.fed = True
            elif maskedOnes or based.intersection(registers) or (
                    guarded and not all(safe(register) for register in registers)):
                verdict.unmasked.append(f"{address:x}: {instruction.mnemonic} {', '.join(instruction.operands)}")
        transfer = flow[0] in ("jump", "branch")
        relocation = instruction.relocations[0] if instruction.relocations else None
        symbol, addend = relocationTarget(relocation) if relocation else (None, 0)
        arguments = frozenset(masked(isa.ARGUMENTS))
        baseArguments = frozenset(based.intersection(isa.ARGUMENTS))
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
        callee = calleeOf(instruction)
        if isCall or tailCall:
            if symbol in BULK_CALLS:
                positions, count = BULK_CALLS[symbol]
                required = {isa.ARGUMENTS[position] for position in (*positions, count)}
                addressArguments = {isa.ARGUMENTS[position] for position in positions}
                if required <= arguments:
                    verdict.fed = True
                elif arguments.intersection(addressArguments) or based.intersection(addressArguments):
                    # Guarded in part: an unmasked address or count reaches past the masked range.
                    verdict.unmasked.append(f"{address:x}: {symbol} without every address and its count masked")
            elif (accessed := accessCall(symbol, isa)) is not None:
                if accessed in arguments:
                    verdict.fed = True
                else:
                    verdict.unmasked.append(f"{address:x}: {symbol} at an unmasked address")
            elif callee:
                verdict.merge(asVerdict(calleeCheck(callee, arguments, baseArguments)))
            elif symbol is not None and isEdgeSymbol(symbol):
                # A function the assembler names by its section: traced where it is isoline's own.
                place = find(where, symbol, addend + isa.BRANCH_ADDEND)
                if place is None:
                    unresolved(relocation)
                elif isIsolineFunction(place.function):
                    verdict.merge(asVerdict(calleeCheck(place, arguments, baseArguments)))
            if isCall:
                values |= {register: UNKNOWN for register in isa.CLOBBERED}
                based = based - isa.CLOBBERED
        elif callee:
            verdict.merge(asVerdict(calleeCheck(callee, frozenset(), frozenset())))
        # The flags, from the values the instruction reads.
        if flagsEffect == "set":
            newFlags = frozenset() if zeroes else frozenset().union(*(rootsOf(valueOf(register))
                                                                      for register in flagSources))
        else:
            newFlags = flags if flagsEffect == "keep" else None
        # Its row of the transfer table, where the destination is a 64-bit register: none makes the mask of less.
        made = None
        if operation is not None and operation[2]:
            kind, destination, _, terms, condition = operation
            def termValue(term):
                if term[0] == "slot":
                    # A reload from the stack is not known where the trace is guarded, as what is stored there
                    # through another register is not tracked; nor is a slot no instruction of the path wrote: either
                    # is what any load is.
                    return None if guarded or valueOf(term[1]) == UNKNOWN else valueOf(term[1])
                if term[0] == "register":
                    return valueOf(term[1])
                if term[0] == "constant":
                    return POINTER
                if term[0] == "spread":
                    return ("spread", rootsOf(valueOf(term[1])))
                if term[0] == "scaled" and kind == "combine":
                    return valueOf(term[1])
                if term[0] == "transformed":
                    return POINTER if termSafe(term[1]) else UNKNOWN
                return None
            def termSafe(term):
                return term[0] == "constant" or (term[0] == "register" or (term[0] == "scaled" and kind == "combine")
                                                 ) and safe(term[1])
            made = TRANSFERS[kind]([termValue(term) for term in terms], [termSafe(term) for term in terms], flags,
                                   condition)
            made = (destination, made) if made is not None else None
        written = pointerWrites(instruction, isa, destinations, reads, overwrites, kindOf, poisoned)
        poisoned = poisoned or poisons(instruction, isa, kindOf)
        sources = [*reads, *([] if overwrites else destinations)]
        # Any other trace than a guarded one keeps master's rule: computed from the mask's value, it is the mask's.
        fromMask = not guarded and not zeroes and any(valueOf(source) == MASKED for source in sources)
        defined = set()
        updates = {}
        for key in dict.fromkeys([*destinations, *written]):
            pointerKind = written.get(key)
            if fromMask:
                updates[key] = MASKED
            elif made is not None and made[0] == key:
                updates[key] = made[1]
            elif pointerKind is not None:
                updates[key] = POINTER if pointerKind == "pointer" else FRAME
            elif key.startswith("slot:") and len(reads) == 1:
                updates[key] = valueOf(reads[0])
            elif key not in destinations or isa.pointerFlow(instruction)[0] == "unknown":
                updates[key] = UNKNOWN
            else:
                site = (where, address, key)
                defined.add(site)
                updates[key] = ("guest", site, frozenset({site}).union(*(rootsOf(valueOf(source))
                                                                         for source in sources)))
        if writeback is not None and writeback not in updates:
            # The base offset by a constant: what it was where that was safe or the mask's, a new value otherwise.
            value = valueOf(writeback)
            if value not in (POINTER, FRAME, MASKED):
                site = (where, address, writeback)
                defined.add(site)
                value = ("guest", site, frozenset({site}) | rootsOf(value))
            updates[writeback] = value
        if defined:
            values = {key: scrubbed(value, defined) for key, value in values.items()}
            newFlags = None if newFlags is None else newFlags - defined
        values |= updates
        fromBase = not zeroes and (
            bool(based.intersection(reads)) or (not overwrites and bool(based.intersection(destinations))))
        based = based.union(destinations) if fromBase else based.difference(destinations)
        if flow[0] == "stop":
            continue
        carried = (frozenset(values.items()), based, newFlags, poisoned)
        if target is not None:
            pending.append((target.origin, target.address, *carried))
        if flow[0] == "jump":
            continue
        after = following(where, address)
        if after is not None:
            pending.append((where, after, *carried))
    return verdict


def traceFeeds(instructions, start, calleeFeeds, isa=X86, tainted=frozenset(), base=frozenset(),
               budget=TRACE_BUDGET):
    """Whether traceAccesses() proves the mask: a select feeds an access, and with a base, no access escapes it.
    @p calleeFeeds may take the symbol and the masked arguments alone, and answer a bool."""
    def calleeCheck(symbol, arguments, baseArguments):
        try:
            return calleeFeeds(symbol, arguments, baseArguments)
        except TypeError:
            return calleeFeeds(symbol, arguments)
    return traceAccesses(instructions, start, calleeCheck, isa, tainted, base, budget).proves()


class Traced:
    """The traces of one row, by where they start and with what masked arguments, and how often one was reached
    again: its verdict is in the row's already, from its first trace, so the second answers nothing (a cut)."""

    def __init__(self):
        self.started = set()
        self.cuts = 0


def placeVerdict(code, place, isa=X86, tainted=frozenset(), base=frozenset(), seen=None, guarded=False):
    """The Verdict of the function at @p place (traceAccesses() from there, @p tainted and @p base its masked argument
    registers), with those of the isoline functions it calls, to any depth, in @p code (codeOf()). A trace that reaches
    no recursion is the same wherever it is called from: kept on @p code (its `verdicts`), every callee is traced once
    per masked argument set, over all the rows that call it; one that was cut is traced again for the next row."""
    seen = Traced() if seen is None else seen
    key = (place.key(), tainted, base, guarded)
    verdicts = code.verdicts
    if key in verdicts:
        return verdicts[key]
    if key in seen.started:
        seen.cuts += 1
        return Verdict()
    seen.started.add(key)
    cuts = seen.cuts
    def calleeCheck(callee, arguments, baseArguments):
        found = callee if isinstance(callee, Place) else code.function(f".text.{callee}")
        return placeVerdict(code, found, isa, arguments, baseArguments, seen) if found is not None else Verdict()
    verdict = traceAccesses(place.instructions, place.address, calleeCheck, isa, tainted, base, locate=code.locate,
                            origin=place.origin, guarded=guarded)
    if seen.cuts == cuts:
        verdicts[key] = verdict
    return verdict


def sectionVerdict(disassembleSection, section, isa=X86, tainted=frozenset(), base=frozenset(), seen=None):
    """The Verdict of the function of @p section (placeVerdict() from its entry), in the code of
    @p disassembleSection (a function that disassembles a section, or an ObjectCode)."""
    code = codeOf(disassembleSection, isa)
    place = code.function(section)
    return placeVerdict(code, place, isa, tainted, base, seen) if place is not None else Verdict()


def sectionFeeds(disassembleSection, section, isa=X86, tainted=frozenset(), base=frozenset(), seen=None):
    """Whether sectionVerdict() proves the mask."""
    return sectionVerdict(disassembleSection, section, isa, tainted, base, seen).proves()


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
    base = frozenset({isa.ARGUMENTS[HANDLER_BASE_ARGUMENT]})
    for value, name, loadsBase in operations:
        place = code.function(handlerSection(value))
        if place is None:
            problems.append(f"{name}: no handler in the object")
            continue
        problems += problemsOf(name, placeVerdict(code, place, isa, base=base, guarded=loadsBase))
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
    for function, baseArgument, kinds in CHECKED_FUNCTIONS:
        marker = f"{len(function)}{function}I"
        instances = sorted(section for section in sections if section.startswith(f".text._ZN7isoline11interpreter{marker}"))
        for kind, fragment in kinds:
            if not any(fragment in section for section in instances):
                problems.append(f"{function}<{kind}>: no instantiation in the objects")
        for section in instances:
            if not any(fragment in section for _, fragment in kinds):
                problems.append(f"{section[len('.text.'):]}: an instantiation of no kind CHECKED_FUNCTIONS lists")
        base = frozenset({isa.ARGUMENTS[baseArgument]})
        for section in instances:
            checked += 1
            problems += problemsOf(section[len(".text."):], sectionVerdict(code, section, isa, base=base))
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
    problems = []
    for value, name, _ in operations:
        entry = Place(loop.origin, loop.instructions, targets[value], loop.function)
        problems += problemsOf(f"{dispatch} {name}", placeVerdict(code, entry, isa))
    return problems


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
        self.code = {}
        self.places = {}
        self.functions = {}
        # placeVerdict()'s verdicts of the traces that no recursion cut.
        self.verdicts = {}

    def preferring(self, primary):
        """This code with @p primary searched first, sharing what was disassembled already."""
        other = ObjectCode(self.run, self.objects, primary, self.isa)
        other.sections, other.symbols, other.code = self.sections, self.symbols, self.code
        other.places, other.verdicts = self.places, self.verdicts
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


# Each dispatch's object, by the file stem of its source: what --dispatches names is checked in it.
DISPATCH_OBJECTS = {"tailcall": "TailCallMemory", "threaded": "ThreadedDispatch", "switch": "SwitchDispatch"}


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--dispatches", required=True, nargs="+")
    parser.add_argument("--object", required=True, nargs="+")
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
