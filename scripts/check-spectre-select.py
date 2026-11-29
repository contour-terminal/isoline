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

From the code's entry, every path is followed, branch by branch, up to the next indirect jump or return, and a
register's taint with it: a sign select (a conditional select on the sign, or the sign spread itself, Isa.seeds)
taints the register it writes, an instruction that computes a register from a tainted one taints it, one that
computes it from none clears it, and a spill to the stack and its reload keep it. The row passes where, on one
of those paths, a tainted register forms the address of a memory access (a load's or a store's memory operand,
or the destination or source of a memset, memmove or memcpy call). A select on the trap's path, or one whose
value no access reads, proves nothing and is not counted.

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
# The (form, family) of the rows whose handlers mask a memory or table access: memory 0's loads and stores, and
# the bulk operations (the memory-0 twins behind runtime::checkedRanges()'s barrier among them).
CHECKED_ROWS = {("Load", "Memory"), ("Store", "Memory"), ("LoadAdded", "Memory"), ("Bulk", "Variable")}
# The rows checked by name: the table element accesses (elementChecked()), and the indirect calls, whose callee
# resolution reads the table element at the masked index.
CHECKED_NAMES = {"TableGet", "TableSet", "CallIndirect", "ReturnCallIndirect"}
# The functions checked by their symbols, every instantiation in the objects, and the argument that holds the
# guest memory's base: accessMemory<Id>(state, base, size, offset, lane), the access of a memory other than
# memory 0 (load.indexed, store.indexed), which those rows reach through a table of function pointers no trace
# follows.
CHECKED_FUNCTIONS = (("accessMemory", 1),)
# The handler argument that holds memory 0's base (Handler: pc, fp, context, memory0, memory0Size, stepsLeft).
HANDLER_BASE_ARGUMENT = 3
ROW = re.compile(r'ISOLINE_INTERPRETER_OPERATION\((\w+), "([^"]*)", (\w+), \d+, \d+, (\w+)')
# The C library's bulk functions, the arguments that are addresses (memset's destination, memmove's and memcpy's
# destination and source) and the count, by argument position: a call proves its mask only where every one of them
# is tainted, the count too, which bounds how far past the masked address it writes or reads.
BULK_CALLS = {"memset": ((0,), 2), "memmove": ((0, 1), 2), "memcpy": ((0, 1), 2)}
# The paths a trace follows from one entry, at most: (instruction, taint) states visited. GCC's indirect calls
# need about 4 times the 6000 it was once, their path through Invocation::call() longer since the entry is
# inlined.
TRACE_BUDGET = 24000
# An instruction or a relocation line, as GNU objdump ("  3e:\tmov ...") and llvm-objdump ("  3e:   \tmov ...")
# print them.
INSTRUCTION = re.compile(r"^\s*([0-9a-f]+):[ \t]+(\S+)[ \t]*(.*)$")
TRACE_RELOCATION = re.compile(r"^\s*[0-9a-f]+:\s+(R_\w+)\s+(\S+)$")
TABLE_RELOCATION = re.compile(r"^([0-9a-f]+)\s+(R_X86_64_64|R_X86_64_PC32)\s+(\S+?)(?:\+0x([0-9a-f]+))?$")


def checkedOperations(operationsText):
    """[(OperationId value, name)] of the rows whose handler masks an access (CHECKED_ROWS), by row order."""
    rows = [line for line in operationsText.splitlines() if line.startswith("ISOLINE_INTERPRETER_OPERATION(")]
    checked = []
    for index, line in enumerate(rows):
        match = ROW.match(line)
        if match and ((match.group(3), match.group(4)) in CHECKED_ROWS or match.group(1) in CHECKED_NAMES):
            checked.append((index, match.group(1)))
    return checked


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
    CLOBBERED = {"rax", "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11"}
    STACK = ("rsp", "rbp")
    PREFIXES = {"rep", "repz", "repe", "repnz", "repne", "lock", "cs", "ds", "es", "fs", "gs", "ss", "notrack",
                "bnd", "data16"}
    # Conditions on the sign: what the mask's select is conditioned on (the sign of the items left). A select on
    # equality or on a carry (a choice of memory, std::min()) is no mask.
    SIGN_SELECTS = re.compile(r"^cmov(s|ns|l|nl|ge|nge)[qlw]?$")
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
    def seeds(cls, instruction):
        """Whether @p instruction is a sign select: a conditional move on the sign, or the sign spread of the items
        left (an arithmetic shift right by 63), as GCC keeps runtime::rangeMask()'s arithmetic."""
        mnemonic = instruction.mnemonic
        operands = instruction.operands
        if cls.SIGN_SELECTS.match(mnemonic):
            return True
        return (re.match(r"^sar[qlw]?$", mnemonic) is not None and len(operands) == 2 and operands[0] == "$0x3f")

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
    CLOBBERED = {f"x{number}" for number in range(19)}
    STACK = ("sp", "x29")
    SIGN_CONDITIONS = {"lt", "ge", "mi", "pl"}
    STORES = re.compile(r"^(st[a-z0-9]*)$")
    LOADS = re.compile(r"^(ld[a-z0-9]*)$")
    NO_DESTINATION = re.compile(r"^(cmp|cmn|tst|ccmp|ccmn|fcmp[e]?|nop|prfm|prfum|hint|bti|brk|dmb|dsb|isb)$")
    READS_DESTINATION = re.compile(r"^(movk|bfi|bfxil|bfm|ins|mov\.)$")
    MEMORY = re.compile(r"\[([^\]]*)\]")
    REGISTER = re.compile(r"^([xwvqdshb])(\d+)$")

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
    def seeds(cls, instruction):
        mnemonic = instruction.mnemonic
        operands = instruction.operands
        if mnemonic in ("csel", "csinv", "csneg", "csinc", "cset", "csetm") and operands:
            return operands[-1] in cls.SIGN_CONDITIONS
        # The sign spread on its own (asr #63), or folded into its use as a shifted operand (bic x2, x9, x10, asr #63).
        return (mnemonic == "asr" and len(operands) == 3 and operands[2] == "#63") or "asr #63" in operands[2:]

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


def calleeOf(instruction):
    """The isoline function @p instruction calls, jumps to or takes the address of, by its relocation; None for
    none. An address taken is a call too: GCC's switch hands runOutOfLine<Id>() to the runStep() it jumps to."""
    symbol = calledSymbol(instruction)
    return symbol if symbol and symbol.startswith("_ZN7isoline") else None


class Verdict:
    """What a trace found: whether a sign select's value forms the address of an access (fed), the accesses through
    the guest memory's base that no select's value forms (unmasked, as messages), and whether every path was
    followed within the budget (complete)."""

    def __init__(self, fed=False, unmasked=(), complete=True):
        self.fed = fed
        self.unmasked = list(unmasked)
        self.complete = complete

    def merge(self, other):
        self.fed = self.fed or other.fed
        self.unmasked += other.unmasked
        self.complete = self.complete and other.complete

    def proves(self):
        """Whether the trace proves the mask: a select feeds an access, and no access through the base escapes it."""
        return self.fed and not self.unmasked and self.complete


def asVerdict(result):
    """A callee check's result as a Verdict: a bool from a test's callee proves or does not, nothing more."""
    return result if isinstance(result, Verdict) else Verdict(fed=bool(result))


def traceAccesses(instructions, start, calleeCheck, isa=X86, tainted=frozenset(), base=frozenset(),
                  budget=TRACE_BUDGET):
    """The Verdict of the paths from @p start (along every branch, up to an indirect jump or a return): whether a
    sign select's value forms the address of a memory access, or of a bulk call's every address and its count, or an
    isoline callee's proof does (@p calleeCheck, given its symbol and the argument registers the path has tainted
    with the mask and with the base at the call). @p tainted are the registers the mask taints at @p start, @p base
    those holding the guest memory's base (a callee's arguments). Every path is followed: every access whose address
    the base forms must be formed by a select's value too, and a bulk call that a select's value reaches must have
    every address and its count from one; anything else is unmasked."""
    addresses = sorted(instructions)
    following = {address: addresses[index + 1] for index, address in enumerate(addresses[:-1])}
    pending = [(start, frozenset(tainted), frozenset(base))]
    seen = set()
    verdict = Verdict()
    while pending:
        if len(seen) >= budget:
            verdict.complete = False
            break
        address, tainted, based = pending.pop()
        if (address, tainted, based) in seen or address not in instructions:
            continue
        seen.add((address, tainted, based))
        instruction = instructions[address]
        for registers in isa.accesses(instruction):
            if tainted.intersection(registers):
                verdict.fed = True
            elif based.intersection(registers):
                verdict.unmasked.append(f"{address:x}: {instruction.mnemonic} {', '.join(instruction.operands)}")
        callee = calleeOf(instruction)
        flow = isa.control(instruction)
        arguments = frozenset(tainted.intersection(isa.ARGUMENTS))
        baseArguments = frozenset(based.intersection(isa.ARGUMENTS))
        # A jump by relocation leaves the function, a tail call: in an object its displacement awaits the
        # relocation, and the target it names (the next instruction) is not where it goes.
        tailCall = flow[0] == "jump" and calledSymbol(instruction) is not None
        if isa.isCall(instruction) or tailCall or (flow[0] == "jump" and flow[1] not in instructions):
            symbol = calledSymbol(instruction)
            if symbol in BULK_CALLS:
                positions, count = BULK_CALLS[symbol]
                required = {isa.ARGUMENTS[position] for position in (*positions, count)}
                addressArguments = {isa.ARGUMENTS[position] for position in positions}
                if required <= tainted:
                    verdict.fed = True
                elif tainted.intersection(addressArguments) or based.intersection(addressArguments):
                    # Guarded in part: an unmasked address or count reaches past the masked range.
                    verdict.unmasked.append(f"{address:x}: {symbol} without every address and its count masked")
            elif callee:
                verdict.merge(asVerdict(calleeCheck(callee, arguments, baseArguments)))
            tainted = tainted - isa.CLOBBERED
            based = based - isa.CLOBBERED
        elif callee:
            verdict.merge(asVerdict(calleeCheck(callee, frozenset(), frozenset())))
        destinations, overwrites = isa.destinations(instruction)
        if destinations:
            reads = isa.sources(instruction)
            if isa.seeds(instruction):
                fed = True
            elif isa.zeroes(instruction):
                fed = False
            else:
                fed = bool(tainted.intersection(reads)) or (not overwrites and bool(tainted.intersection(destinations)))
            fromBase = not isa.zeroes(instruction) and (
                bool(based.intersection(reads)) or (not overwrites and bool(based.intersection(destinations))))
            tainted = tainted.union(destinations) if fed else tainted.difference(destinations)
            based = based.union(destinations) if fromBase else based.difference(destinations)
        if flow[0] == "stop" or tailCall:
            continue
        if flow[0] in ("jump", "branch"):
            pending.append((flow[1], tainted, based))
            if flow[0] == "jump":
                continue
        if address in following:
            pending.append((following[address], tainted, based))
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


def sectionVerdict(disassembleSection, section, isa=X86, tainted=frozenset(), base=frozenset(), seen=None):
    """The Verdict of the function of @p section (traceAccesses() from its entry, @p tainted and @p base its
    tainted argument registers), with those of the isoline functions it calls, to any depth."""
    seen = set() if seen is None else seen
    if (section, tainted, base) in seen:
        return Verdict()
    seen.add((section, tainted, base))
    instructions = parseInstructions(disassembleSection(section), isa)
    if not instructions:
        return Verdict()
    def calleeCheck(symbol, arguments, baseArguments):
        return sectionVerdict(disassembleSection, f".text.{symbol}", isa, arguments, baseArguments, seen)
    return traceAccesses(instructions, min(instructions), calleeCheck, isa, tainted, base)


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
    return problems


def findings(disassembleSection, operations, isa=X86):
    """The handlers whose mask feeds no access, or that access the guest's memory 0 past it, as messages;
    @p disassembleSection gives a section's disassembly with its relocations, or an empty string where the objects
    have no such section."""
    problems = []
    base = frozenset({isa.ARGUMENTS[HANDLER_BASE_ARGUMENT]})
    for value, name in operations:
        section = handlerSection(value)
        if not disassembleSection(section).strip():
            problems.append(f"{name}: no handler in the object")
        else:
            problems += problemsOf(name, sectionVerdict(disassembleSection, section, isa, base=base))
    return problems


def functionFindings(disassembleSection, sections, isa=X86):
    """The CHECKED_FUNCTIONS instantiations among @p sections whose mask feeds no access or that access the guest's
    memory past it, as messages, and how many were checked; none found is a finding of its own."""
    problems = []
    checked = 0
    for function, baseArgument in CHECKED_FUNCTIONS:
        marker = f"{len(function)}{function}I"
        instances = sorted(section for section in sections if section.startswith(f".text._ZN7isoline11interpreter{marker}"))
        if not instances:
            problems.append(f"{function}: no instantiation in the objects")
        base = frozenset({isa.ARGUMENTS[baseArgument]})
        for section in instances:
            checked += 1
            problems += problemsOf(section[len(".text."):],
                                   sectionVerdict(disassembleSection, section, isa, base=base))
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
    instructions = parseInstructions(disassembleSection(section), isa)
    seen = set()
    def calleeCheck(symbol, arguments, baseArguments):
        return sectionVerdict(disassembleSection, f".text.{symbol}", isa, arguments, baseArguments, seen)
    problems = []
    for value, name in operations:
        seen.clear()
        problems += problemsOf(f"{dispatch} {name}", traceAccesses(instructions, targets[value], calleeCheck, isa))
    return problems


# Each dispatch's object, by the file stem of its source: what --dispatches names is checked in it.
DISPATCH_OBJECTS = {"tailcall": "TailCallMemory", "threaded": "ThreadedDispatch", "switch": "SwitchDispatch"}


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--dispatches", required=True, nargs="+")
    parser.add_argument("--object", required=True, nargs="+")
    parser.add_argument("--objdump", default="objdump")
    parser.add_argument("--operations", default=str(OPERATIONS))
    arguments = parser.parse_args(argv)
    operations = checkedOperations(pathlib.Path(arguments.operations).read_text())
    # A CMake list reaches the script as one argument where the generator expression is not expanded.
    objects = [path for argument in arguments.object for path in argument.split(";") if path]
    def objectNamed(stem):
        found = [path for path in objects if pathlib.Path(path).name.startswith(f"{stem}.")]
        return found[0] if len(found) == 1 else None
    def run(*command):
        return subprocess.run([arguments.objdump, *command], capture_output=True, text=True, check=False)
    sectionsOf = {}
    def sectionNames(path):
        if path not in sectionsOf:
            sectionsOf[path] = set(re.findall(r"^\s*\d+\s+(\S+)", run("-h", path).stdout, re.MULTILINE))
        return sectionsOf[path]
    symbolsOf = {}
    def definedSymbols(path):
        """The symbols @p path defines in a code section."""
        if path not in symbolsOf:
            symbolsOf[path] = set(re.findall(r"^[0-9a-f]+\s+[gwl]\s+[FO ]?\s*F?\s*\.text\S*\s+[0-9a-f]+\s+(?:\.hidden\s+)?(\S+)$",
                                             run("-t", path).stdout, re.MULTILINE))
        return symbolsOf[path]
    def disassembler(path):
        """A section's disassembly from @p path, or from the first other object that defines it (a callee in
        another translation unit, as the switch's cold operations are)."""
        cache = {}
        def disassemble(section):
            if section not in cache:
                cache[section] = ""
                candidates = [path] + [other for other in objects if other != path]
                for candidate in candidates:
                    if section in sectionNames(candidate):
                        completed = run("-dr", "--no-show-raw-insn", "-j", section, candidate)
                        if completed.returncode == 0 and "<" in completed.stdout:
                            cache[section] = completed.stdout
                            break
                # A function of no section of its own (an ordinary function, outside -ffunction-sections): its
                # symbol's code alone, from the object that defines it.
                symbol = section[len(".text."):] if section.startswith(".text.") else None
                if not cache[section] and symbol:
                    for candidate in candidates:
                        if symbol in definedSymbols(candidate):
                            completed = run("-dr", "--no-show-raw-insn", f"--disassemble={symbol}", candidate)
                            if completed.returncode == 0 and f"<{symbol}>:" in completed.stdout:
                                cache[section] = completed.stdout
                                break
            return cache[section]
        return disassemble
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
    count = sum(1 for line in pathlib.Path(arguments.operations).read_text().splitlines()
                if line.startswith("ISOLINE_INTERPRETER_OPERATION("))
    problems = []
    checked = []
    for dispatch, path in paths.items():
        header = run("-f", path).stdout
        isa = next((isa for marker, isa in ISAS.items() if marker in header), None)
        if isa is None:
            print(f"check-spectre-select: {dispatch}: an object of neither {' nor '.join(ISAS)}, not checked")
            continue
        if dispatch == "tailcall":
            problems += findings(disassembler(path), operations, isa)
            checked.append(dispatch)
            continue
        if isa is not X86:
            print(f"check-spectre-select: {dispatch}: its table is read on x86-64 objects only, not checked")
            continue
        problems += loopFindings(dispatch, disassembler(path), relocationsOf(path), operations, count, isa)
        checked.append(dispatch)
    functionsChecked = 0
    if checked:
        first = paths[checked[0]]
        header = run("-f", first).stdout
        isa = next(isa for marker, isa in ISAS.items() if marker in header)
        sections = set().union(*(sectionNames(path) for path in objects))
        functionProblems, functionsChecked = functionFindings(disassembler(first), sections, isa)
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
