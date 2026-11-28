#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Checks that the interpreter's Spectre select survives optimization (docs/interpreter.md, "Spectre").

Every memory-0 load and store masks its offset with accessMask() (src/isoline/interpreter/Bounds.hpp), a
data-dependent select derived from the bound, not from the check's outcome. An optimizer may legally fold
it into the check's branch, which leaves the guest's offset to a speculative access. This script checks every
Load and Store row of the Memory family of Operations.def under every dispatch the objects hold:

- TailCall (an object of TailCallMemory.cpp): the row's handler, a function of its own.
- Threaded (ThreadedDispatch.cpp) and Switch (SwitchDispatch.cpp): one function holds every operation, so the
  row's code is found by the table that names each operation's entry by OperationId: the threaded dispatch's
  label table (labels[], absolute 8-byte entries) and the switch's jump table (absolute 8-byte entries, or
  relative 4-byte ones in position-independent code), each the one run of OperationCount relocations into
  the function. From the entry, the code is traced along every branch, up to the next indirect jump or return
  (TRACE_BUDGET instructions at most), and must hold a conditional select.

A handler or trace that calls the access out of line (the lane accesses do) has its select in the callee: the
interpreter's own functions it calls directly, in the same object, are searched too, to any depth. A select is
a conditional select (x86-64's cmov*, AArch64's csel/csinv/csneg/cset) or the mask's sign spread as written
(sar $0x3f, asr #63), as GCC keeps it; the loops' tables are read on x86-64 objects only.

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
# The forms and family of the rows whose handlers bounds-check memory 0.
CHECKED_FORMS = ("Load", "Store", "LoadAdded")
CHECKED_FAMILY = "Memory"
# What the mask compiles to where it survives, per instruction set: a conditional select (x86-64 cmov*, AArch64
# csel/csinv/csneg/cset), or the mask's own arithmetic, the sign spread of runtime::rangeMask() (an arithmetic
# shift right by 63: x86-64 sar $0x3f, AArch64 asr #63). Neither survives a fold into the check's branch, as
# within the branch the mask is known to be all ones.
SELECT = re.compile(r"\s(cmov[a-z]*|csel|csinv|csneg|cset[m]?)\s|\ssar[qlw]?\s+\$0x3f,|\sasr\s+[wx]\d+, [wx]\d+, #63\b")
# A direct call's relocation to one of the interpreter's own functions: its mangled name.
CALLEE = re.compile(r"R_(?:X86_64_PLT32|X86_64_PC32|AARCH64_CALL26|AARCH64_JUMP26)\s+(_ZN7isoline11interpreter\w+?)(?:[-+]0x[0-9a-f]+)?$",
                    re.MULTILINE)
ROW = re.compile(r'ISOLINE_INTERPRETER_OPERATION\((\w+), "([^"]*)", (\w+), \d+, \d+, (\w+)')


def checkedOperations(operationsText):
    """[(OperationId value, name)] of the rows whose handler masks a memory-0 access, by row order."""
    rows = [line for line in operationsText.splitlines() if line.startswith("ISOLINE_INTERPRETER_OPERATION(")]
    checked = []
    for index, line in enumerate(rows):
        match = ROW.match(line)
        if match and match.group(3) in CHECKED_FORMS and match.group(4) == CHECKED_FAMILY:
            checked.append((index, match.group(1)))
    return checked


def handlerSection(operation):
    """The section a handler<OperationId(operation)> template instance is emitted into (-ffunction-sections
    or COMDAT): its mangled name after .text."""
    return (f".text._ZN7isoline11interpreter7handlerILNS0_11OperationIdE{operation}EEENS0_4ExitEPKmPmPNS0_7"
            "ContextEPSt4bytemm")


def selects(disassembleSection, section):
    """Whether @p section, or a function of the interpreter it calls directly (to any depth), holds a
    conditional select."""
    pending = [section]
    seen = set()
    while pending:
        current = pending.pop()
        if current in seen:
            continue
        seen.add(current)
        text = disassembleSection(current)
        if SELECT.search(text):
            return True
        pending.extend(f".text.{callee}" for callee in CALLEE.findall(text))
    return False


def findings(disassembleSection, operations):
    """The handlers without a select, as messages; @p disassembleSection gives a section's disassembly with
    its relocations, or an empty string where the object has no such section."""
    problems = []
    for value, name in operations:
        section = handlerSection(value)
        if not disassembleSection(section).strip():
            problems.append(f"{name}: no handler in the object")
        elif not selects(disassembleSection, section):
            problems.append(f"{name}: no conditional select: the Spectre mask was folded into a branch")
    return problems


# The instructions a trace from an operation's entry runs through at most, along every branch.
TRACE_BUDGET = 400
INSTRUCTION = re.compile(r"^\s*([0-9a-f]+):\t(\S+)\s*(.*)$")
TRACE_RELOCATION = re.compile(r"^\s*[0-9a-f]+: (R_\w+)\s+(\S+)$")
DIRECT_TARGET = re.compile(r"^([0-9a-f]+) <")
TABLE_RELOCATION = re.compile(r"^([0-9a-f]+)\s+(R_X86_64_64|R_X86_64_PC32)\s+(\S+?)(?:\+0x([0-9a-f]+))?$")
CONDITIONAL_JUMP = re.compile(r"^j(?!mp)[a-z]+$")


def parseInstructions(text):
    """{address: (mnemonic, operands, [relocation symbols])} of a section's disassembly with relocations."""
    instructions = {}
    last = None
    for line in text.splitlines():
        relocation = TRACE_RELOCATION.match(line)
        if relocation and last is not None:
            instructions[last][2].append(relocation.group(2))
            continue
        match = INSTRUCTION.match(line)
        if match:
            last = int(match.group(1), 16)
            instructions[last] = (match.group(2), match.group(3), [])
    return instructions


def traceSelects(instructions, start, calleeSelects, budget=TRACE_BUDGET):
    """Whether the code from @p start, along every branch up to an indirect jump or a return, holds a conditional
    select, or calls a function of the interpreter whose code does (@p calleeSelects, given its symbol)."""
    addresses = sorted(instructions)
    following = {address: addresses[index + 1] for index, address in enumerate(addresses[:-1])}
    pending = [start]
    seen = set()
    while pending and len(seen) < budget:
        address = pending.pop()
        if address in seen or address not in instructions:
            continue
        seen.add(address)
        mnemonic, operands, relocations = instructions[address]
        if SELECT.search(f" {mnemonic} {operands}\n"):
            return True
        if mnemonic.startswith("call"):
            if any(symbol.startswith("_ZN7isoline11interpreter") and calleeSelects(symbol.split("-")[0].split("+")[0])
                   for symbol in relocations):
                return True
        if mnemonic.startswith("ret"):
            continue
        target = DIRECT_TARGET.match(operands)
        if mnemonic.startswith("jmp"):
            if target:
                pending.append(int(target.group(1), 16))
            continue
        if CONDITIONAL_JUMP.match(mnemonic) and target:
            pending.append(int(target.group(1), 16))
        if address in following:
            pending.append(following[address])
    return False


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


def loopFindings(dispatch, disassembleSection, relocationsOf, operations, count):
    """The rows of a loop dispatch (Threaded or Switch) whose traced code holds no select, as messages."""
    located = None
    for relocations in relocationsOf():
        located = operationEntries(relocations, count)
        if located is not None:
            break
    if located is None:
        return [f"{dispatch}: no table of {count} operation entries in the object"]
    section, targets = located
    instructions = parseInstructions(disassembleSection(section))
    def calleeSelects(symbol):
        return selects(disassembleSection, f".text.{symbol}")
    problems = []
    for value, name in operations:
        if not traceSelects(instructions, targets[value], calleeSelects):
            problems.append(f"{dispatch} {name}: no conditional select: the Spectre mask was folded into a branch")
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
    def disassembler(path):
        def disassemble(section):
            completed = subprocess.run([arguments.objdump, "-dr", "--no-show-raw-insn", "-j", section, path],
                                       capture_output=True, text=True, check=False)
            return completed.stdout if completed.returncode == 0 and "<" in completed.stdout else ""
        return disassemble
    def relocationsOf(path):
        def sections():
            headers = subprocess.run([arguments.objdump, "-h", path], capture_output=True, text=True, check=False)
            names = re.findall(r"^\s*\d+\s+(\.(?:rodata|data\.rel\.ro)\S*)", headers.stdout, re.MULTILINE)
            for name in names:
                yield subprocess.run([arguments.objdump, "-r", "-j", name, path], capture_output=True, text=True,
                                     check=False).stdout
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
        if dispatch == "tailcall":
            problems += findings(disassembler(path), operations)
            checked.append(dispatch)
            continue
        x86 = "x86-64" in subprocess.run([arguments.objdump, "-f", path], capture_output=True, text=True,
                                         check=False).stdout
        if not x86:
            print(f"check-spectre-select: {dispatch}: its table is read on x86-64 objects only, not checked")
            continue
        problems += loopFindings(dispatch, disassembler(path), relocationsOf(path), operations, count)
        checked.append(dispatch)
    for problem in problems:
        print(problem)
    if problems:
        print(f"check-spectre-select: {len(problems)} findings over {len(operations)} memory-0 rows", file=sys.stderr)
        return 1
    print(f"check-spectre-select: {len(operations)} memory-0 rows select their offset under {', '.join(checked)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
