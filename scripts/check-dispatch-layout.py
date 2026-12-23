#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Checks that the switch dispatch is laid out so that its speed does not depend on where the linker puts it.

The loop's dispatch (load the header word, look up the case, jump) runs once per operation, and an x86-64 front end
fetches it by 64-byte lines. Clang used to merge the ends the cases share, a store and an advance of pc, into one block
that ran into the dispatch: at one function address in four the two lay in one line, at the others in two, and the
shootout guests took up to a third more cycles with not one instruction changed. In the objects of LOOPS this script
holds each loop to what makes it independent of its address (src/isoline/interpreter/CMakeLists.txt sets it):

- its function starts on a line: its section is aligned to one, and it lies at a multiple of one in it;
- the dispatch, from the loop's head to its indirect jump, lies within one line;
- no case's end runs into it: the instruction before the dispatch, padding aside, does not advance pc.

Clang ends every case in a dispatch of its own where that is short enough (position-dependent code at -O3): then no
block is shared (REPLICATED), and only the function's start is checked.

Usage: check-dispatch-layout.py --object OBJECT... [--objdump objdump] [--skip REASON]
The objects may be a library's whole list ($<TARGET_OBJECTS:...>). Only x86-64 objects are read; for another ISA the
run says so and exits with SKIP_STATUS, as it does with --skip, which a build whose compiler lacks the options that
make the layout gives with its reason. A loop that is not found is a finding, never a pass.
"""

import argparse
import collections
import pathlib
import re
import struct
import subprocess
import sys

SKIP_STATUS = 77
LINE = 64
# The dispatches in one loop from which on every case has its own: a shared dispatch has a few beside it at most.
REPLICATED = 100
# The loops: the source file whose object holds each, and its function's mangled name.
LOOPS = (("SwitchDispatch.cpp", "_ZN7isoline11interpreter9runSwitchERKNS0_5StateE"),
         ("SwitchDebugDispatch.cpp", "_ZN7isoline11interpreter14runSwitchDebugERKNS0_5StateE"))
INSTRUCTION = re.compile(r"^\s*([0-9a-f]+):[ \t]+(.*?)\s*$")
FUNCTION = re.compile(r"^([0-9a-f]+) <([^>]+)>:$")
SECTION = re.compile(r"^Disassembly of section (\S+):$")
# An ELF object's machine number for x86-64, and the parts of its headers read here: e_machine; e_shoff; e_shentsize,
# e_shnum and e_shstrndx; and of a section header, sh_name, sh_offset, sh_size and sh_addralign.
X86_64 = 62
DIRECT_JUMP = re.compile(r"^j[a-z]+\s+(?:0x)?([0-9a-f]+)\b")
INDIRECT_JUMP = re.compile(r"^(?:notrack\s+)?jmpq?\s+\*")
PADDING = re.compile(r"^(?:data16\s+|cs\s+)*(?:nop[wl]?\b|xchg\s+%ax,%ax|int3)")
# The dispatch's load of the header word through pc, and the advance of pc that ends a case.
HEADER_LOAD = re.compile(r"^movzwl\s+(?:0x0)?\((%\w+)\),")
ADVANCE = r"^(?:addq?\s+\$0x[0-9a-f]+,{0}$|leaq?\s+0x[0-9a-f]+\({0}\),{0}$)"


def sectionAlignments(data):
    """{section: alignment in bytes} of the x86-64 ELF object @p data, or None of another machine's or format's. Read
    here, since llvm-objdump prints no alignment."""
    if data[:6] != b"\x7fELF\x02\x01" or struct.unpack_from("<H", data, 18)[0] != X86_64:
        return None
    table = struct.unpack_from("<Q", data, 40)[0]
    size, count, names = struct.unpack_from("<3H", data, 58)
    headers = [struct.unpack_from("<I20xQQ8xQ", data, table + index * size) for index in range(count)]
    strings = headers[names][1]
    return {data[strings + name:data.index(b"\0", strings + name)].decode(): alignment
            for name, _, _, alignment in headers}


def functionOf(disassembly, symbol):
    """(section, address, [(address, instruction)]) of @p symbol in objdump's @p disassembly, or None."""
    section = None
    found = None
    for line in disassembly.splitlines():
        if match := SECTION.match(line):
            section = match.group(1)
        elif match := FUNCTION.match(line):
            if found:
                break
            if match.group(2) == symbol:
                found = (section, int(match.group(1), 16), [])
        elif found and (match := INSTRUCTION.match(line)):
            # One spelling of GNU objdump's and llvm-objdump's: single blanks, none after a comma.
            text = " ".join(match.group(2).split("#")[0].split())
            found[2].append((int(match.group(1), 16), re.sub(r",\s+", ",", text)))
    return found


def dispatchesOf(code):
    """[(direct jumps to it, index of its first instruction, index of its indirect jump, pc's register)] of the
    dispatches in @p code: the blocks that load a header word and end in an indirect jump."""
    jumps = collections.Counter(int(match.group(1), 16) for _, text in code if (match := DIRECT_JUMP.match(text)))
    candidates = []
    for first, (address, text) in enumerate(code):
        load = HEADER_LOAD.match(text)
        if not load:
            continue
        for last, (_, following) in enumerate(code[first:], first):
            if INDIRECT_JUMP.match(following):
                candidates.append((jumps[address], first, last, load.group(1)))
                break
            if re.match(r"^(?:jmp|ret)", following):
                break
    return candidates


def findings(name, function, alignments):
    """What is wrong with the loop @p name: @p function as functionOf() gives it, and its object's section
    @p alignments ({section: bytes})."""
    if function is None:
        return [f"{name}: the function is not in the object"]
    section, start, code = function
    found = []
    if alignments.get(section, 1) < LINE or start % LINE:
        found.append(f"{name}: starts at {start:#x} of a section aligned to {alignments.get(section, 1)} bytes, not on "
                     f"a {LINE}-byte line")
    dispatches = dispatchesOf(code)
    if not dispatches:
        return [*found, f"{name}: no dispatch found: no block loads a header word and jumps by it"]
    if len(dispatches) >= REPLICATED:
        return found
    _, first, last, counter = max(dispatches)
    begin, jump = code[first][0], code[last][0]
    # The jump's last byte: the next instruction's address, or, at the function's end, the jump alone.
    end = code[last + 1][0] - 1 if last + 1 < len(code) else jump
    if begin // LINE != end // LINE:
        found.append(f"{name}: the dispatch at {begin:#x} to {end:#x} crosses a {LINE}-byte line")
    before = next((text for _, text in reversed(code[:first]) if not PADDING.match(text)), "")
    if re.match(ADVANCE.format(re.escape(counter)), before):
        found.append(f"{name}: a case's end runs into the dispatch at {begin:#x} ({before}): the compiler merged the "
                     "cases' ends")
    return found


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--object", required=True, action="append", help="an object, or a ;-separated list of them")
    parser.add_argument("--objdump", default="objdump")
    parser.add_argument("--skip", metavar="REASON", default="", help="check nothing, for this reason")
    arguments = parser.parse_args()
    if arguments.skip:
        print(f"check-dispatch-layout: {arguments.skip}, nothing checked")
        return SKIP_STATUS
    objects = [pathlib.Path(path) for group in arguments.object for path in group.split(";") if path]
    problems = []
    for source, symbol in LOOPS:
        paths = [path for path in objects if path.name in (f"{source}.o", f"{source}.obj")]
        if len(paths) != 1:
            problems.append(f"{source}: {len(paths)} objects of it among the {len(objects)} given")
            continue
        alignments = sectionAlignments(paths[0].read_bytes())
        if alignments is None:
            print(f"check-dispatch-layout: {source}: no x86-64 ELF object, nothing checked")
            return SKIP_STATUS
        disassembly = subprocess.run([arguments.objdump, "-d", "--no-show-raw-insn", paths[0]], capture_output=True,
                                     text=True, check=True).stdout
        problems += findings(source, functionOf(disassembly, symbol), alignments)
    for problem in problems:
        print(f"check-dispatch-layout: {problem}", file=sys.stderr)
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
