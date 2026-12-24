#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Builds the debug guests (tests/debug-guests/guests.txt) and records what llvm-dwarfdump says about them.

A debug guest is a small C or C++ program with debug information. It is committed as <name>.wasm, and beside it
<name>.dwarfdump.json holds LLVM's own reading of that debug information, the oracle of isoline::dwarf's tests.
Neither a build nor a test runs this to write them. It takes the compiler, the linker and llvm-dwarfdump from the
wasi-sdk scripts/tools.lock pins, so that the same sources give the same bytes on every machine.

How a guest is made reproducible, small and free of others' debug information:
- The sources' and the SDK's directories are written as /guest and /wasi-sdk (-ffile-prefix-map), and a guest that
  holds either directory all the same is refused. The tools run with a PATH of the SDK's directory alone.
- It is linked against copies of the SDK's libraries without their debug information, named by their paths: with
  -nostdlib the driver adds no library of its own (its compiler-rt would bring units). So a guest has one unit
  for each of its sources.
- --no-wasm-opt: the driver would run the SDK's or the PATH's wasm-opt, which fails on DWARF 5.
- benchmarks/shim/cxx-runtime.c and tests/debug-guests/library-stubs.c stand in for what would import from WASI.

The record is one JSON object, a row a line:
  tool       what --version of the llvm-dwarfdump says
  units      {offset, version, addressSize, entries}; entries does not count the null ones
  lines      a line table each: {offset, version, files, rows}. files has [number, path] as the table numbers them,
             the directory joined and `.` left out. A row is [address, file, line, column, flags], in the order of
             the table's program; flags has a letter for each that is set: s is_stmt, b basic_block, p prologue_end,
             x epilogue_begin, e end_sequence. LLVM leaves out the rows of code the linker dropped
  functions  a DW_TAG_subprogram with code each: {offset, name, ranges}, ranges being [begin, end) pairs. One the
             linker dropped has "dropped": true and no ranges.
  inlined    a DW_TAG_inlined_subroutine each: {offset, name, caller, ranges, callFile, callLine, callColumn};
             caller is the offset of the entry it was inlined into
  variables  a variable or an argument each, but those of declarations and of abstract functions:
             {offset, kind, function, name, location}. kind is variable or argument. function is the offset of the
             innermost function or inlined call around it, or null. location is null where it has none; {bytes, text}
             for an expression, in hexadecimal and as LLVM writes it; a list of [begin, end, bytes, text] for a
             location list, dropped ranges left out; or {constant: text}. A guest `without operators` has no text in
             either.
Addresses count from the start of the code section's contents, as DWARF has them. llvm-dwarfdump writes an
expression as text only, so its bytes are encoded here from that text, and are then found in the guest's section
where LLVM says that they are; a mismatch fails.

Usage: python3 -I scripts/build-debug-guests.py [--check [--if-cached]] [--cache DIRECTORY] [--guests DIRECTORY]
The committed bytes are those of the SDK for x86-64 Linux; on another host the script refuses to run.
  --check      builds and records every guest and compares the bytes with the committed ones, writing nothing
  --if-cached  exits with status 77 instead of downloading the SDK, or on another host
"""

import argparse
import importlib.util
import json
import pathlib
import re
import subprocess
import sys
import tempfile

SCRIPTS = pathlib.Path(__file__).resolve().parent
ROOT = SCRIPTS.parent
GUESTS = ROOT / "tests" / "debug-guests"
CXX_RUNTIME = ROOT / "benchmarks" / "shim" / "cxx-runtime.c"

# What CTest takes for a skipped test (SKIP_RETURN_CODE).
SKIP_STATUS = 77
# The committed files of a kind together stay below this many bytes, by the ends of their names. Of the records,
# containers-o0-v4 alone has 1.1 MB; the rest is room for small guests, each with less than 100 KB of them.
MAX_TOTAL_BYTES = {".wasm": 2_000_000, ".dwarfdump.json": 1_600_000}

# The host whose SDK the committed guests are built with, as tools.lock names it.
BUILD_PLATFORM = "x86_64-linux"

DEFAULT_TARGET = "wasm32-wasip1"
# The driver and the flags of a source, by its extension.
LANGUAGES = {
    ".c": ("clang", ["-std=c17"]),
    ".cpp": ("clang++", ["-std=c++23", "-fno-exceptions"]),
}
WARNINGS = ["-Wall", "-Wextra", "-Werror"]

# The SDK's files every hosted guest is linked with, in the linker's order: below its sysroot's library directory
# (but for compiler-rt, whose path the driver tells). Copies without debug information are linked.
SYSROOT_LIBRARIES = ["crt1-reactor.o", "noeh/libc++.a", "noeh/libc++abi.a", "libc.a"]

# The options a row of guests.txt may have after its flags: a module without its name section, and a record with an
# expression's bytes but not its text. A guest that no test compares with LLVM's reading, such as that of an example,
# has no record.
WITHOUT_NAMES = "without names"
WITHOUT_OPERATORS = "without operators"
WITHOUT_RECORD = "without a record"
OPTIONS = {WITHOUT_NAMES, WITHOUT_OPERATORS, WITHOUT_RECORD}


class GuestError(Exception):
    """What makes a guest or its record unusable."""


class Guest:
    """A row of guests.txt."""

    def __init__(self, name, sources, flags, options=()):
        self.name = name
        self.sources = sources
        self.flags = flags
        self.options = set(options)

    @property
    def isFreestanding(self):
        """Whether the guest is linked against nothing."""
        return "-nostdlib" in self.flags


def parseGuests(text):
    """The rows of guests.txt."""
    guests = []
    for number, line in enumerate(text.splitlines(), 1):
        if not line.strip() or line.startswith("#"):
            continue
        fields = [field.strip() for field in line.split("|")]
        if len(fields) not in (3, 4) or not all(fields):
            raise GuestError(f"guests.txt:{number}: expected '<name> | <sources> | <flags> [| <options>]'")
        options = [option.strip() for option in fields[3].split(",")] if len(fields) == 4 else []
        for option in options:
            if option not in OPTIONS:
                raise GuestError(f"guests.txt:{number}: unknown option '{option}'")
        sources = fields[1].split()
        for source in sources:
            if pathlib.PurePath(source).suffix not in LANGUAGES:
                raise GuestError(f"guests.txt:{number}: no compiler for '{source}'")
        if any(guest.name == fields[0] for guest in guests):
            raise GuestError(f"guests.txt:{number}: '{fields[0]}' is there already")
        guests.append(Guest(fields[0], sources, fields[2].split(), options))
    return guests


def run(command, cwd=None):
    """The standard output of @p command, which must succeed and have nothing to say on the standard error: a warning
    may tell that llvm-dwarfdump left something out. Its PATH is its own directory alone: clang's driver runs
    helpers it finds there, a wasm-opt among them."""
    environment = {"PATH": str(pathlib.Path(command[0]).parent), "LC_ALL": "C"}
    done = subprocess.run([str(part) for part in command], cwd=cwd, env=environment, check=False,
                          capture_output=True, encoding="utf-8")
    if done.returncode != 0 or done.stderr:
        raise GuestError(f"{pathlib.Path(command[0]).name} failed ({done.returncode}):\n{done.stderr.strip()}")
    return done.stdout


# --- Building ---------------------------------------------------------------------------------------------------


class Toolchain:
    """The SDK's tools, and its libraries without debug information, in @p scratch."""

    def __init__(self, clang, guests, scratch):
        self.bin = clang.parent
        self.suffix = clang.suffix
        self.sdk = self.bin.parent
        self.guests = guests
        self.scratch = scratch
        self.libraries = None

    def tool(self, name):
        """The path of the SDK's tool @p name."""
        return self.bin / (name + self.suffix)

    def strippedLibraries(self):
        """The objects and archives a hosted guest is linked with, made at the first call."""
        if self.libraries is None:
            sysroot = self.sdk / "share" / "wasi-sysroot" / "lib" / DEFAULT_TARGET
            builtins = run([self.tool("clang"), f"--target={DEFAULT_TARGET}", "--print-libgcc-file-name"]).strip()
            libraries = []
            for library in [sysroot / name for name in SYSROOT_LIBRARIES] + [pathlib.Path(builtins)]:
                stripped = self.scratch / library.name
                run([self.tool("llvm-objcopy"), "--strip-debug", library, stripped])
                libraries.append(stripped)
            for source in (CXX_RUNTIME, GUESTS / "library-stubs.c"):
                compiled = self.scratch / (source.stem + ".o")
                run([self.tool("clang"), f"--target={DEFAULT_TARGET}", "-O2", "-std=c17", "-ffreestanding", *WARNINGS,
                     "-c", source, "-o", compiled])
                libraries.insert(1, compiled)
            self.libraries = libraries
        return self.libraries

    def build(self, guest):
        """Builds @p guest and returns its path."""
        target = [] if any(flag.startswith("--target=") for flag in guest.flags) else [f"--target={DEFAULT_TARGET}"]
        flags = target + guest.flags
        module = self.scratch / f"{guest.name}.wasm"
        compiled = []
        for source in guest.sources:
            driver, language = LANGUAGES[pathlib.PurePath(source).suffix]
            compiled.append(self.scratch / f"{guest.name}-{source}.o")
            # In the sources' directory and by its bare name, so that no path depends on where the tree lies.
            # The guest's own flags come behind the language's: one of them may turn exceptions on.
            run([self.tool(driver), *language, *flags, *WARNINGS, f"-ffile-prefix-map={self.sdk}=/wasi-sdk",
                 f"-ffile-prefix-map={self.guests}=/guest", "-c", source, "-o", compiled[-1]], cwd=self.guests)
        link = [self.tool("clang"), *flags, "--no-wasm-opt"]
        if guest.isFreestanding:
            link += ["-Wl,--no-entry", *compiled]
        else:
            crt, *libraries = self.strippedLibraries()
            link += ["-nostdlib", "-mexec-model=reactor", crt, *compiled, *libraries]
        run([*link, "-o", module])
        if WITHOUT_NAMES in guest.options:
            run([self.tool("llvm-objcopy"), "--remove-section=name", module])
        return module


# --- Reading a module -------------------------------------------------------------------------------------------


def readUleb(data, offset):
    """The unsigned LEB128 number at @p offset of @p data, and the offset after it."""
    value = shift = 0
    while True:
        byte = data[offset]
        offset += 1
        value |= (byte & 0x7F) << shift
        shift += 7
        if byte < 0x80:
            return value, offset


IMPORT_SECTION = 2


def sectionsOf(module):
    """The contents of a module's sections: custom ones by their name, others by their number."""
    if module[:8] != b"\0asm\1\0\0\0":
        raise GuestError("not a WebAssembly module")
    sections = {}
    offset = 8
    while offset < len(module):
        number = module[offset]
        size, begin = readUleb(module, offset + 1)
        offset = begin + size
        key = number
        if number == 0:
            length, nameBegin = readUleb(module, begin)
            begin = nameBegin + length
            key = module[nameBegin:begin].decode("utf-8")
        sections[key] = module[begin:offset]
    return sections


# --- Encoding expressions ---------------------------------------------------------------------------------------


def uleb(value):
    """@p value as an unsigned LEB128 number."""
    encoded = bytearray()
    while True:
        byte = value & 0x7F
        value >>= 7
        encoded.append(byte | (0x80 if value else 0))
        if not value:
            return bytes(encoded)


# The most bytes a number of 64 bits takes.
MAX_ULEB = 10


def sleb(value):
    """@p value as a signed LEB128 number."""
    encoded = bytearray()
    while True:
        byte = value & 0x7F
        value >>= 7
        isLast = value == (-1 if byte & 0x40 else 0)
        encoded.append(byte if isLast else byte | 0x80)
        if isLast:
            return bytes(encoded)


# The operators the guests have: the code and the kinds of their operands. A new one is a row here; one without a
# row fails the recording.
OPERATORS = {
    "DW_OP_addr": (0x03, ["address"]),
    "DW_OP_deref": (0x06, []),
    "DW_OP_constu": (0x10, ["uleb"]),
    "DW_OP_consts": (0x11, ["sleb"]),
    "DW_OP_dup": (0x12, []),
    "DW_OP_and": (0x1A, []),
    "DW_OP_div": (0x1B, []),
    "DW_OP_minus": (0x1C, []),
    "DW_OP_mod": (0x1D, []),
    "DW_OP_mul": (0x1E, []),
    "DW_OP_neg": (0x1F, []),
    "DW_OP_not": (0x20, []),
    "DW_OP_or": (0x21, []),
    "DW_OP_plus": (0x22, []),
    "DW_OP_plus_uconst": (0x23, ["uleb"]),
    "DW_OP_shl": (0x24, []),
    "DW_OP_shr": (0x25, []),
    "DW_OP_shra": (0x26, []),
    "DW_OP_xor": (0x27, []),
    "DW_OP_eq": (0x29, []),
    "DW_OP_ge": (0x2A, []),
    "DW_OP_gt": (0x2B, []),
    "DW_OP_le": (0x2C, []),
    "DW_OP_lt": (0x2D, []),
    "DW_OP_ne": (0x2E, []),
    **{f"DW_OP_lit{value}": (0x30 + value, []) for value in range(32)},
    "DW_OP_fbreg": (0x91, ["sleb"]),
    "DW_OP_piece": (0x93, ["uleb"]),
    "DW_OP_stack_value": (0x9F, []),
    "DW_OP_addrx": (0xA1, ["uleb"]),
    "DW_OP_convert": (0xA8, ["type"]),
    "DW_OP_WASM_location": (0xED, ["wasm-kind", "wasm-index"]),
}
# DW_OP_WASM_location's kind whose index is four bytes: a global the linker may renumber.
WASM_GLOBAL_U32 = 3
# The bytes of an entry's offset in an operator that names a type: LLVM pads the number, as it knows it late.
TYPE_REFERENCE_BYTES = 4


def paddedUleb(value, size):
    """@p value as an unsigned LEB128 number of @p size bytes."""
    return bytes((value >> (7 * index)) & 0x7F | (0x80 if index + 1 < size else 0) for index in range(size))


def encodeExpression(text, addressSize, unitOffset=0):
    """The bytes of an expression as llvm-dwarfdump writes it: `DW_OP_fbreg +12, DW_OP_deref`. A type is written by its
    entry's offset in the section and its name, `DW_OP_convert (0x0000002b) "DW_ATE_unsigned_64"`, and encoded by its
    offset in the unit at @p unitOffset."""
    encoded = bytearray()
    for operation in text.split(", ") if text else []:
        name, *operands = operation.split(" ")
        if name not in OPERATORS:
            raise GuestError(f"no row in OPERATORS for '{name}'")
        code, kinds = OPERATORS[name]
        if kinds == ["type"]:
            operands = [operand.strip("()") for operand in operands[:1]]
        if len(kinds) != len(operands):
            raise GuestError(f"'{operation}' has not the operands its row in OPERATORS says")
        encoded.append(code)
        kind = None
        for form, operand in zip(kinds, operands):
            value = int(operand, 0)
            if form == "address":
                encoded += value.to_bytes(addressSize, "little")
            elif form == "sleb":
                encoded += sleb(value)
            elif form == "type":
                encoded += paddedUleb(value - unitOffset, TYPE_REFERENCE_BYTES)
            elif form == "wasm-kind":
                kind = value
                encoded.append(value)
            elif form == "wasm-index" and kind == WASM_GLOBAL_U32:
                encoded += value.to_bytes(4, "little")
            else:
                encoded += uleb(value)
    return bytes(encoded)


# --- Reading llvm-dwarfdump's output ----------------------------------------------------------------------------

UNIT_LINE = re.compile(r"^0x([0-9a-f]+): Compile Unit: .*?version = 0x([0-9a-f]+),.* addr_size = 0x([0-9a-f]+)")
ENTRY_LINE = re.compile(r"^0x([0-9a-f]+):( +)(DW_TAG_\w+|NULL)")
ATTRIBUTE_LINE = re.compile(r"^ +(DW_AT_\w+)\t\((.*)$")
RANGE = re.compile(r"\[0x([0-9a-f]+), 0x([0-9a-f]+)\)")
LOCATION_RANGE = re.compile(r"\[0x([0-9a-f]+), 0x([0-9a-f]+)\): ([^\n]*)")
LIST_OFFSET = re.compile(r"(?:^|loclist = )0x([0-9a-f]+): *\n")
REFERENCE = re.compile(r"^0x([0-9a-f]+)(?: \"(.*)\")?$", re.DOTALL)
DEAD_CODE = "dead code"


class Entry:
    """A debugging information entry: its attributes are llvm-dwarfdump's texts."""

    def __init__(self, offset, tag, parent):
        self.offset = offset
        self.tag = tag
        self.parent = parent
        self.attributes = {}

    def text(self, name):
        """The attribute @p name without its quotes, or None."""
        value = self.attributes.get(name)
        return value[1:-1] if value is not None and value.startswith('"') else value


class Unit:
    """A unit and its entries, in their order."""

    def __init__(self, offset, version, addressSize):
        self.offset = offset
        self.version = version
        self.addressSize = addressSize
        self.entries = []

    def isDead(self, address):
        """Whether the linker wrote @p address for code it dropped."""
        return address >= (1 << (8 * self.addressSize)) - 2


def parseInfo(text):
    """The units of `llvm-dwarfdump --debug-info`, and the offset at which each entry ends, by its offset."""
    units = []
    ends = {}
    path = []  # The open entries, from the root.
    entry = previous = attribute = None
    for line in text.splitlines():
        if match := UNIT_LINE.match(line):
            units.append(Unit(int(match[1], 16), int(match[2], 16), int(match[3], 16)))
            path = []
            entry = attribute = None
        elif match := ENTRY_LINE.match(line):
            offset, depth = int(match[1], 16), (len(match[2]) - 1) // 2
            if previous is not None:
                ends[previous] = offset
            previous = offset
            entry = attribute = None
            if match[3] != "NULL":
                path = path[:depth]
                entry = Entry(offset, match[3], path[-1] if path else None)
                path.append(entry)
                units[-1].entries.append(entry)
        elif entry is not None and (match := ATTRIBUTE_LINE.match(line)):
            attribute = match[1]
            entry.attributes[attribute] = match[2]
        elif attribute is not None and line.strip():
            entry.attributes[attribute] += "\n" + line.strip()
    for unit in units:
        for each in unit.entries:
            each.attributes = {name: value.removesuffix(")") for name, value in each.attributes.items()}
    return units, ends


# What a record calls the entries it has among its variables.
VARIABLE_KINDS = {"DW_TAG_variable": "variable", "DW_TAG_formal_parameter": "argument"}
ORIGINS = ("DW_AT_abstract_origin", "DW_AT_specification")


class Recorder:
    """Makes the record of a module out of what llvm-dwarfdump says about it."""

    def __init__(self, module, info, lines, options=()):
        self.withOperators = WITHOUT_OPERATORS not in options
        self.sections = sectionsOf(module)
        self.units, self.ends = parseInfo(info)
        self.lines = lines
        self.byOffset = {entry.offset: entry for unit in self.units for entry in unit.entries}

    def inherited(self, entry, name):
        """The attribute @p name of @p entry, or of the entry it completes."""
        while entry is not None:
            if name in entry.attributes:
                return entry.text(name)
            origin = next((entry.attributes[key] for key in ORIGINS if key in entry.attributes), None)
            entry = self.byOffset[int(REFERENCE.match(origin)[1], 16)] if origin else None
        return None

    def rangesOf(self, unit, entry):
        """The ranges of @p entry's code, without those the linker dropped; None where it has no attribute."""
        if "DW_AT_ranges" in entry.attributes:
            ranges = [(int(match[1], 16), int(match[2], 16))
                      for match in RANGE.finditer(entry.attributes["DW_AT_ranges"])]
        elif "DW_AT_low_pc" in entry.attributes:
            low = entry.attributes["DW_AT_low_pc"]
            if DEAD_CODE in low:
                return []
            ranges = [(int(low, 16), int(entry.attributes["DW_AT_high_pc"], 16))]
        else:
            return None
        return [[begin, end] for begin, end in ranges if not unit.isDead(begin) and begin != end]

    def expression(self, unit, text, section, begin, end, prefix):
        """The bytes of the expression @p text, found behind @p prefix(length), beginning between @p begin and
        @p end of @p section, and the offset after them."""
        encoded = encodeExpression(text, unit.addressSize, unit.offset)
        whole = prefix(len(encoded)) + encoded
        found = self.sections[section].find(whole, begin, end + len(whole))
        if found < 0:
            raise GuestError(f"{section}: no bytes of '{text}' from 0x{begin:x} on")
        return encoded.hex(), found + len(whole)

    def locationOf(self, unit, entry):
        """What the record says of @p entry's place."""
        text = entry.attributes.get("DW_AT_location")
        if text is None:
            constant = self.inherited(entry, "DW_AT_const_value")
            return None if constant is None else {"constant": constant}
        if "\n" not in text:
            encoded, _ = self.expression(unit, text, ".debug_info", entry.offset, self.ends[entry.offset], uleb)
            return {"bytes": encoded, **({"text": text} if self.withOperators else {})}
        if unit.version >= 5:
            section, prefix = ".debug_loclists", uleb
            # A base address entry (its kind and an address or an index) and the kind and two numbers of the next.
            header = (1 + MAX_ULEB) + (1 + 2 * MAX_ULEB)
        else:
            section, prefix = ".debug_loc", lambda length: length.to_bytes(2, "little")
            # A base address entry and the two addresses of the next.
            header = 4 * unit.addressSize
        offset = int(LIST_OFFSET.search(text)[1], 16)
        rows = []
        for match in LOCATION_RANGE.finditer(text):
            begin, end = int(match[1], 16), int(match[2], 16)
            encoded, offset = self.expression(unit, match[3], section, offset, offset + header, prefix)
            if not unit.isDead(begin):
                rows.append([begin, end, encoded, *([match[3]] if self.withOperators else [])])
        return rows

    @staticmethod
    def functionAround(entry):
        """The innermost function or inlined call around @p entry, or None."""
        parent = entry.parent
        while parent is not None and parent.tag not in ("DW_TAG_subprogram", "DW_TAG_inlined_subroutine"):
            parent = parent.parent
        return parent

    def functions(self, unit):
        """The rows of `functions`."""
        for entry in unit.entries:
            if entry.tag != "DW_TAG_subprogram" or (ranges := self.rangesOf(unit, entry)) is None:
                continue
            code = {"ranges": ranges} if ranges else {"dropped": True}
            yield {"offset": entry.offset, "name": self.inherited(entry, "DW_AT_name"), **code}

    def inlined(self, unit):
        """The rows of `inlined`."""
        for entry in unit.entries:
            if entry.tag != "DW_TAG_inlined_subroutine":
                continue
            yield {"offset": entry.offset, "name": self.inherited(entry, "DW_AT_name"),
                   "caller": self.functionAround(entry).offset, "ranges": self.rangesOf(unit, entry) or [],
                   "callFile": entry.text("DW_AT_call_file"), "callLine": int(entry.text("DW_AT_call_line")),
                   "callColumn": int(entry.text("DW_AT_call_column") or 0)}

    def variables(self, unit):
        """The rows of `variables`."""
        for entry in unit.entries:
            if entry.tag not in VARIABLE_KINDS:
                continue
            if entry.parent.tag == "DW_TAG_subroutine_type" or "DW_AT_declaration" in entry.attributes:
                continue
            function = self.functionAround(entry)
            if function is not None and self.rangesOf(unit, function) is None:
                continue
            yield {"offset": entry.offset, "kind": VARIABLE_KINDS[entry.tag],
                   "function": function.offset if function else None, "name": self.inherited(entry, "DW_AT_name"),
                   "location": self.locationOf(unit, entry)}

    def record(self, tool):
        """The whole record."""
        directories = [unit.entries[0].text("DW_AT_comp_dir") or "" for unit in self.units]
        return {
            "tool": tool,
            "units": [{"offset": unit.offset, "version": unit.version, "addressSize": unit.addressSize,
                       "entries": len(unit.entries)} for unit in self.units],
            "lines": parseLines(self.lines, directories),
            **{key: [row for unit in self.units for row in rows(unit)]
               for key, rows in (("functions", self.functions), ("inlined", self.inlined),
                                 ("variables", self.variables))},
        }


# The letter a record has for each of the words llvm-dwarfdump writes for a row's flags.
LINE_FLAGS = {"is_stmt": "s", "basic_block": "b", "prologue_end": "p", "epilogue_begin": "x", "end_sequence": "e"}

LINE_ROW = re.compile(r"^0x([0-9a-f]+) +(\d+) +(\d+) +(\d+) +\d+ +\d+ +\d+ *(.*?) *$")


def parseLines(text, directories):
    """The rows of `lines`, of `llvm-dwarfdump --debug-line`; @p directories has each table's compilation one."""
    tables = []
    includes = {}
    for line in text.splitlines():
        if match := re.match(r"^debug_line\[0x([0-9a-f]+)\]", line):
            tables.append({"offset": int(match[1], 16), "version": 0, "files": [], "rows": []})
            includes = {0: directories[len(tables) - 1]}
        elif match := re.match(r"^ +version: (\d+)", line):
            tables[-1]["version"] = int(match[1])
        elif match := re.match(r'^include_directories\[ *(\d+)\] = "(.*)"', line):
            includes[int(match[1])] = match[2]
        elif match := re.match(r"^file_names\[ *(\d+)\]:", line):
            tables[-1]["files"].append([int(match[1]), ""])
        elif match := re.match(r'^ +name: "(.*)"', line):
            tables[-1]["files"][-1][1] = match[1]
        elif match := re.match(r"^ +dir_index: (\d+)", line):
            path = tables[-1]["files"][-1]
            path[1] = joined(includes[0], includes[int(match[1])], path[1])
        elif match := LINE_ROW.match(line):
            flags = "".join(LINE_FLAGS[word] for word in match[5].split())
            tables[-1]["rows"].append([int(match[1], 16), int(match[4]), int(match[2]), int(match[3]), flags])
    return tables


def joined(*parts):
    """The path of @p parts, of which an absolute one drops those before it."""
    return str(pathlib.PurePosixPath(*parts))


def writeRecord(record):
    """@p record as JSON with a row a line, so that a change of a guest can be read as a change of its rows."""
    def rowOf(value):
        return json.dumps(value, ensure_ascii=False, separators=(",", ":"))

    def listOf(rows):
        return "[\n" + ",\n".join(rows) + "\n]" if rows else "[]"

    fields = []
    for key, value in record.items():
        if key == "lines":
            tables = []
            for table in value:
                inner = ",".join(f'"{name}":' + (listOf([rowOf(row) for row in part])
                                                 if isinstance(part, list) else rowOf(part))
                                 for name, part in table.items())
                tables.append("{" + inner + "}")
            fields.append(f'"{key}":{listOf(tables)}')
        elif isinstance(value, list):
            fields.append(f'"{key}":{listOf([rowOf(row) for row in value])}')
        else:
            fields.append(f'"{key}":{rowOf(value)}')
    return "{\n" + ",\n".join(fields) + "\n}\n"


def foreignPath(data, paths=()):
    """The first of @p paths, or of what a path of a person's machine begins with, that @p data holds, or None."""
    return next((path for path in (*paths, "/home/", "/Users/", "/tmp/") if path.encode() in data), None)


def recordOf(toolchain, guest, module):
    """The record of the guest at @p module, checked for what every guest promises."""
    dwarfdump = toolchain.tool("llvm-dwarfdump")
    version = re.search(r"LLVM version \S+", run([dwarfdump, "--version"]))[0]
    recorder = Recorder(module.read_bytes(), run([dwarfdump, "--debug-info", module]),
                        run([dwarfdump, "--debug-line", module]), guest.options)
    if IMPORT_SECTION in recorder.sections:
        raise GuestError(f"{module.name} imports something; a guest imports nothing")
    if len(recorder.units) != len(guest.sources):
        raise GuestError(f"{module.name} has {len(recorder.units)} units, not one for each of its "
                         f"{len(guest.sources)} sources: a library brought debug information")
    if found := foreignPath(module.read_bytes(), [str(toolchain.sdk), str(toolchain.guests)]):
        raise GuestError(f"{module.name} holds the path {found}")
    return writeRecord(recorder.record(version))


# --- The command ------------------------------------------------------------------------------------------------


def loadFetchTools():
    """Loads fetch-tools.py by path: its name is not an importable module name."""
    sys.dont_write_bytecode = True  # leave no __pycache__ in the source tree
    spec = importlib.util.spec_from_file_location("fetch_tools", SCRIPTS / "fetch-tools.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def isBuildPlatform(fetchTools):
    """Whether this host's SDK is the one the committed guests are built with."""
    try:
        return fetchTools.hostPlatform() == BUILD_PLATFORM
    except SystemExit:  # A host tools.lock has no name for.
        return False


def buildAll(clang, directory, scratch):
    """The contents of every generated file of @p directory, by name."""
    toolchain = Toolchain(clang, directory, scratch)
    files = {}
    for guest in parseGuests((directory / "guests.txt").read_text(encoding="utf-8")):
        try:
            module = toolchain.build(guest)
            files[f"{guest.name}.wasm"] = module.read_bytes()
            if WITHOUT_RECORD not in guest.options:
                files[f"{guest.name}.dwarfdump.json"] = recordOf(toolchain, guest, module).encode("utf-8")
        except GuestError as error:
            raise GuestError(f"{guest.name}: {error}") from error
    checkSizes(files)
    return files


def totalOf(files, suffix):
    """The bytes of all files of @p files whose names end in @p suffix."""
    return sum(len(data) for name, data in files.items() if name.endswith(suffix))


def checkSizes(files):
    """Refuses @p files that are too large to commit."""
    for suffix, limit in MAX_TOTAL_BYTES.items():
        if (total := totalOf(files, suffix)) >= limit:
            raise GuestError(f"the {suffix} files are {total} bytes, and must stay below {limit}")


def generatedNames(directory):
    """The names of the generated files that @p directory has."""
    return {path.name for pattern in ("*.wasm", "*.dwarfdump.json") for path in directory.glob(pattern)}


def differences(directory, files):
    """What differs between @p files and what @p directory has, a line each."""
    lines = [f"{name}: no row of guests.txt builds it" for name in sorted(generatedNames(directory) - files.keys())]
    for name, data in files.items():
        path = directory / name
        if not path.exists():
            lines.append(f"{name}: not committed")
        elif path.read_bytes() != data:
            lines.append(f"{name}: not what its source builds ({path.stat().st_size} bytes, built: {len(data)})")
    return lines


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--check", action="store_true", help="compare with the committed files, writing nothing")
    parser.add_argument("--if-cached", action="store_true",
                        help=f"exit with status {SKIP_STATUS} where the SDK is not fetched yet")
    parser.add_argument("--cache", type=pathlib.Path, help="fetch-tools.py's cache directory")
    parser.add_argument("--guests", type=pathlib.Path, default=GUESTS, help="the directory of guests.txt")
    arguments = parser.parse_args()

    fetchTools = loadFetchTools()
    if not isBuildPlatform(fetchTools):
        print(f"the debug guests are built with the wasi-sdk for {BUILD_PLATFORM} only", file=sys.stderr)
        return SKIP_STATUS if arguments.if_cached else 1
    cache = arguments.cache or fetchTools.DEFAULT_CACHE
    if arguments.if_cached and fetchTools.cachedTool("wasi-sdk", cache=cache) is None:
        print("skipped: the pinned wasi-sdk is not fetched (python3 -I scripts/fetch-tools.py --tool wasi-sdk)")
        return SKIP_STATUS
    clang = pathlib.Path(fetchTools.ensureTool("wasi-sdk", cache=cache))
    directory = arguments.guests.resolve()
    try:
        with tempfile.TemporaryDirectory(prefix="isoline-debug-guests-") as scratch:
            files = buildAll(clang, directory, pathlib.Path(scratch))
    except GuestError as error:
        print(f"error: {error}", file=sys.stderr)
        return 1
    if arguments.check:
        found = differences(directory, files)
        for line in found:
            print(f"error: {line}", file=sys.stderr)
        if found:
            print("run python3 -I scripts/build-debug-guests.py and commit what it writes", file=sys.stderr)
            return 1
    else:
        for name in generatedNames(directory) - files.keys():
            (directory / name).unlink()
        for name, data in files.items():
            (directory / name).write_bytes(data)
    print(f"{len([name for name in files if name.endswith('.wasm')])} guests, {totalOf(files, '.wasm')} bytes of modules, "
          f"{totalOf(files, '.dwarfdump.json')} of records")
    return 0


if __name__ == "__main__":
    sys.exit(main())
