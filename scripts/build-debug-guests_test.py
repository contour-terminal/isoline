#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Self-test of build-debug-guests.py: how it reads guests.txt, modules and llvm-dwarfdump's output, on fixtures; and
that the committed guests, their records and the comments in their sources hold together. It needs no SDK."""

import importlib.util
import json
import pathlib
import re
import sys
import tempfile
import textwrap
import unittest

SCRIPT = pathlib.Path(__file__).resolve().parent / "build-debug-guests.py"


def loadBuilder():
    """Loads build-debug-guests.py by path: its name is not an importable module name."""
    sys.dont_write_bytecode = True  # leave no __pycache__ in the source tree
    spec = importlib.util.spec_from_file_location("build_debug_guests", SCRIPT)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


builder = loadBuilder()

HEADER = b"\0asm\1\0\0\0"


def customSection(name, contents):
    """A custom section."""
    body = builder.uleb(len(name)) + name.encode() + contents
    return b"\0" + builder.uleb(len(body)) + body


class GuestTable(unittest.TestCase):
    def test_rowsHaveASourceFlagsAndOptions(self):
        guests = builder.parseGuests("# text\n\na | a.c | -O0 -g\nb | b.cpp c.c | -nostdlib | without names\n")
        self.assertEqual([(guest.name, guest.sources, guest.flags) for guest in guests],
                         [("a", ["a.c"], ["-O0", "-g"]), ("b", ["b.cpp", "c.c"], ["-nostdlib"])])
        self.assertEqual([guest.isFreestanding for guest in guests], [False, True])
        self.assertEqual([guest.options for guest in guests], [set(), {builder.WITHOUT_NAMES}])

    def test_badRowsAreRefusedWithTheirLine(self):
        for text, message in [("a | a.c", "guests.txt:1: expected"), ("a | a.c | ", "guests.txt:1: expected"),
                              ("\na | a.c | -g | fast", "guests.txt:2: unknown option 'fast'"),
                              ("a | a.c a.rs | -g", "guests.txt:1: no compiler"),
                              ("a | a.c | -g\na | a.c | -g", "guests.txt:2: 'a' is there already")]:
            with self.subTest(text), self.assertRaisesRegex(builder.GuestError, message):
                builder.parseGuests(text)


class Encoding(unittest.TestCase):
    def test_numbers(self):
        for value, encoded in [(0, "00"), (127, "7f"), (128, "8001"), (624485, "e58e26")]:
            self.assertEqual(builder.uleb(value).hex(), encoded)
            self.assertEqual(builder.readUleb(b"\xff" + builder.uleb(value), 1), (value, 1 + len(encoded) // 2))
        for value, encoded in [(0, "00"), (63, "3f"), (64, "c000"), (-1, "7f"), (-64, "40"), (-65, "bf7f")]:
            self.assertEqual(builder.sleb(value).hex(), encoded)

    def test_expressions(self):
        for text, size, encoded in [("DW_OP_fbreg +12", 4, "910c"), ("DW_OP_fbreg -8", 4, "9178"),
                                    ("DW_OP_addr 0x10860", 4, "0360080100"),
                                    ("DW_OP_addr 0x10860", 8, "036008010000000000"),
                                    ("DW_OP_WASM_location 0x0 0x81, DW_OP_stack_value", 4, "ed0081019f"),
                                    ("DW_OP_WASM_location 0x3 0x1", 4, "ed0301000000"),
                                    ("DW_OP_lit7, DW_OP_mul, DW_OP_piece 0x4", 4, "371e9304"), ("", 4, "")]:
            with self.subTest(text):
                self.assertEqual(builder.encodeExpression(text, size).hex(), encoded)

    def test_unknownOperatorsFail(self):
        with self.assertRaisesRegex(builder.GuestError, "no row in OPERATORS for 'DW_OP_xderef'"):
            builder.encodeExpression("DW_OP_xderef", 4)
        with self.assertRaisesRegex(builder.GuestError, "operands"):
            builder.encodeExpression("DW_OP_dup 0x1", 4)


class Sections(unittest.TestCase):
    def test_customSectionsAreNamed(self):
        module = HEADER + b"\1\1\0" + customSection(".debug_info", b"xyz")
        self.assertEqual(builder.sectionsOf(module), {1: b"\0", ".debug_info": b"xyz"})

    def test_otherFilesAreRefused(self):
        with self.assertRaisesRegex(builder.GuestError, "not a WebAssembly module"):
            builder.sectionsOf(b"\x7fELF" + bytes(8))


# A unit with a function that has an argument and a listed variable, a dropped function, one that is only declared,
# and a constant, as llvm-dwarfdump writes them.
INFO = textwrap.dedent("""\
    guest.wasm:\tfile format WASM

    .debug_info contents:
    0x00000000: Compile Unit: length = 0x00000050, format = DWARF32, version = 0x0004, abbr_offset = 0x0000, addr_size = 0x04 (next unit at 0x00000054)

    0x00000008: DW_TAG_compile_unit
                  DW_AT_name\t("a.c")
                  DW_AT_comp_dir\t("/guest")

    0x0000000a:   DW_TAG_subprogram
                    DW_AT_low_pc\t(0x00000010)
                    DW_AT_high_pc\t(0x00000020)
                    DW_AT_specification\t(0x00000028 "_Z1fv")

    0x0000000e:     DW_TAG_formal_parameter
                      DW_AT_location\t(DW_OP_fbreg +12)
                      DW_AT_name\t("argument")
                      DW_AT_type\t(0x00000030 "char const (&)[4]")

    0x00000014:     DW_TAG_lexical_block

    0x00000015:       DW_TAG_variable
                        DW_AT_location\t(0x00000004: 
                           [0x00000010, 0x00000018): DW_OP_WASM_location 0x0 0x1, DW_OP_stack_value
                           [0xfffffffe, 0xffffffff): DW_OP_consts +0, DW_OP_stack_value)
                        DW_AT_name\t("listed")

    0x0000001a:       NULL

    0x0000001b:     NULL

    0x0000001c:   DW_TAG_subprogram
                    DW_AT_low_pc\t(dead code)
                    DW_AT_high_pc\t(0x00000004)
                    DW_AT_name\t("gone")

    0x00000028:   DW_TAG_subprogram
                    DW_AT_name\t("f")
                    DW_AT_declaration\t(true)

    0x0000002a:     DW_TAG_formal_parameter
                      DW_AT_type\t(0x00000030 "int")

    0x0000002b:     NULL

    0x0000002c:   DW_TAG_variable
                    DW_AT_name\t("constant")
                    DW_AT_const_value\t(7)

    0x00000034:   NULL
    """)

LINES = textwrap.dedent("""\
    .debug_line contents:
    debug_line[0x00000000]
    Line table prologue:
             version: 4
    include_directories[  1] = "include"
    include_directories[  2] = "/sdk/include"
    file_names[  1]:
               name: "a.c"
          dir_index: 0
    file_names[  2]:
               name: "b.h"
          dir_index: 1
    file_names[  3]:
               name: "c.h"
          dir_index: 2

    Address            Line   Column File   ISA Discriminator OpIndex Flags
    ------------------ ------ ------ ------ --- ------------- ------- -------------
    0x0000000000000010      3      5      1   0             0       0  is_stmt prologue_end
    0x0000000000000018      4      0      2   0             2       0 
    0x0000000000000020      4      0      2   0             0       0  is_stmt end_sequence
    """)


def module(argument="02910c"):
    """A module whose sections hold what INFO says: the argument's expression at 0x0e, and the list at 4."""
    info = bytes(0x0F) + bytes.fromhex(argument) + bytes(0x60)
    lists = bytes(4) + bytes(8) + bytes.fromhex("0400ed00019f") + bytes(8) + bytes.fromhex("030011009f") + bytes(8)
    return HEADER + customSection(".debug_info", info) + customSection(".debug_loc", lists)


class Recording(unittest.TestCase):
    def setUp(self):
        self.record = builder.Recorder(module(), INFO, LINES).record("LLVM")

    def test_units(self):
        self.assertEqual(self.record["units"], [{"offset": 0, "version": 4, "addressSize": 4, "entries": 9}])

    def test_functionsHaveTheNameOfWhatTheyComplete(self):
        self.assertEqual(self.record["functions"], [{"offset": 10, "name": "f", "ranges": [[16, 32]]},
                                                    {"offset": 28, "name": "gone", "dropped": True}])

    def test_variables(self):
        self.assertEqual(self.record["variables"], [
            {"offset": 14, "kind": "formal_parameter", "function": 10, "name": "argument",
             "type": "char const (&)[4]", "location": {"bytes": "910c", "text": "DW_OP_fbreg +12"}},
            {"offset": 21, "kind": "variable", "function": 10, "name": "listed", "type": None,
             "location": [[16, 24, "ed00019f", "DW_OP_WASM_location 0x0 0x1, DW_OP_stack_value"]]},
            {"offset": 44, "kind": "variable", "function": None, "name": "constant", "type": None,
             "location": {"constant": "7"}}])

    def test_bytesThatAreNotInTheSectionFail(self):
        with self.assertRaisesRegex(builder.GuestError, r"\.debug_info: no bytes of 'DW_OP_fbreg \+12'"):
            builder.Recorder(module("02910d"), INFO, LINES).record("LLVM")

    def test_lines(self):
        self.assertEqual(self.record["lines"], [
            {"offset": 0, "version": 4,
             "files": [[1, "/guest/a.c"], [2, "/guest/include/b.h"], [3, "/sdk/include/c.h"]],
             "rows": [[16, 1, 3, 5, "is_stmt prologue_end"], [24, 2, 4, 0, ""], [32, 2, 4, 0, "is_stmt end_sequence"]]}])

    def test_theWrittenRecordReadsBackAndHasARowALine(self):
        text = builder.writeRecord(self.record)
        self.assertEqual(json.loads(text), self.record)
        self.assertIn('\n  {"offset":28,"name":"gone","dropped":true}\n', text)


class Promises(unittest.TestCase):
    def test_pathsOfAMachineAreFound(self):
        self.assertIsNone(builder.foreignPath(b"/guest/a.c /wasi-sdk/bin", ["/opt/sdk"]))
        self.assertEqual(builder.foreignPath(b"\0/opt/sdk/bin", ["/opt/sdk"]), "/opt/sdk")
        self.assertEqual(builder.foreignPath(b"\0/home/a/b.c"), "/home/")

    @unittest.skipIf(sys.platform == "win32", "the stand-in for a tool is a shell script")
    def test_toolsRunWithAPathOfTheirOwn(self):
        with tempfile.TemporaryDirectory() as name:
            tool = pathlib.Path(name) / "tool"
            tool.write_text('#!/bin/sh\necho "$PATH"\n', encoding="utf-8")
            tool.chmod(0o755)
            self.assertEqual(builder.run([tool]), f"{name}\n")

    def test_aHostWithoutANameIsNotTheBuildPlatform(self):
        class Host:
            def __init__(self, name):
                self.name = name

            def hostPlatform(self):
                if self.name is None:
                    raise SystemExit("no platform name")
                return self.name

        self.assertEqual([builder.isBuildPlatform(Host(name)) for name in ("x86_64-linux", "aarch64-linux", None)],
                         [True, False, False])


class Differences(unittest.TestCase):
    def test_eachKindIsNamed(self):
        with tempfile.TemporaryDirectory() as name:
            directory = pathlib.Path(name)
            for file, data in [("same.wasm", b"1"), ("other.wasm", b"2"), ("left.dwarfdump.json", b"{}")]:
                (directory / file).write_bytes(data)
            found = builder.differences(directory, {"same.wasm": b"1", "other.wasm": b"3", "new.wasm": b"4"})
        self.assertEqual([line.split(" (")[0] for line in found],
                         ["left.dwarfdump.json: no row of guests.txt builds it",
                          "other.wasm: not what its source builds", "new.wasm: not committed"])


STOP = re.compile(r"// stop: (\S+)$")
SHOWS = re.compile(r"// shows(?: at (\S+))?: (\w+) = (.*)$")


class CommittedGuests(unittest.TestCase):
    """What the tests that read the guests rely on."""

    @classmethod
    def setUpClass(cls):
        cls.guests = builder.parseGuests((builder.GUESTS / "guests.txt").read_text(encoding="utf-8"))
        cls.modules = {guest.name: (builder.GUESTS / f"{guest.name}.wasm").read_bytes() for guest in cls.guests}
        cls.records = {guest.name: json.loads((builder.GUESTS / f"{guest.name}.dwarfdump.json").read_text("utf-8"))
                       for guest in cls.guests}

    @staticmethod
    def linesOf(guest):
        """The lines of a guest's sources and of the headers beside them: (the file's name, the number, the line)."""
        names = list(guest.sources)
        for name in names:
            text = (builder.GUESTS / name).read_text(encoding="utf-8")
            names += [header for header in re.findall(r'^#include "(.*)"$', text, re.MULTILINE) if header not in names]
            for number, line in enumerate(text.splitlines(), 1):
                yield name, number, line

    def stopsOf(self, guest):
        """The stops of a guest's sources with the addresses at which their lines begin a statement."""
        for name, number, line in self.linesOf(guest):
            if match := STOP.search(line):
                yield match[1], [address for table in self.records[guest.name]["lines"]
                                 for address, file, row, _, flags in table["rows"]
                                 if row == number and [file, f"/guest/{name}"] in table["files"]
                                 and "is_stmt" in flags.split() and "end_sequence" not in flags]

    def test_theFilesAreThoseOfTheRows(self):
        self.assertEqual(builder.generatedNames(builder.GUESTS),
                         {guest.name + suffix for guest in self.guests for suffix in (".wasm", ".dwarfdump.json")})

    def test_theyAreSmall(self):
        self.assertLess(sum(map(len, self.modules.values())), builder.MAX_TOTAL_BYTES)

    def test_eachImportsNothingAndHasAUnitASource(self):
        for guest in self.guests:
            name, data = guest.name, self.modules[guest.name]
            with self.subTest(name):
                self.assertNotIn(builder.IMPORT_SECTION, builder.sectionsOf(data))
                self.assertEqual(len(self.records[name]["units"]), len(guest.sources))

    def test_noPathOfTheBuildingMachineIsInThem(self):
        for name, data in self.modules.items():
            with self.subTest(name):
                self.assertIsNone(builder.foreignPath(data))
                for table in self.records[name]["lines"]:
                    for _, path in table["files"]:
                        self.assertRegex(path, "^(/guest|/wasi-sdk)/")

    def test_everyStopHasCodeAndANameOfItsOwn(self):
        for guest in self.guests:
            stops = list(self.stopsOf(guest))
            self.assertTrue(stops)
            self.assertEqual(len({name for name, _ in stops}), len(stops))
            for name, addresses in stops:
                with self.subTest(guest.name, stop=name):
                    self.assertTrue(addresses)

    def test_everyShownVariableIsInTheRecord(self):
        for guest in self.guests:
            names = {row["name"] for row in self.records[guest.name]["variables"]}
            stops = {name for name, _ in self.stopsOf(guest)}
            shown = [match for _, _, line in self.linesOf(guest) if (match := SHOWS.search(line))]
            self.assertTrue(shown)
            for stop, name, _ in (match.groups() for match in shown):
                with self.subTest(guest.name, variable=name):
                    self.assertIn(name, names)
                    self.assertTrue(stop is None or stop in stops)

    def test_theOptimisedGuestSaysWhatHasNoPlace(self):
        """Of the values stated for one stop of inlined.cpp, exactly those `not available` have no location there."""
        guest = next(guest for guest in self.guests if guest.sources == ["inlined.cpp"])
        record = self.records[guest.name]
        first = {name: min(addresses) for name, addresses in self.stopsOf(guest)}
        scopes = {row["offset"]: row.get("ranges", []) for row in record["functions"] + record["inlined"]}
        checked = 0
        for _, _, line in self.linesOf(guest):
            if not (match := SHOWS.search(line)) or match[1] is None:
                continue
            stop, name, value = match.groups()
            address = first[stop]
            places = [row["location"] for row in record["variables"] if row["name"] == name
                      and any(begin <= address < end for begin, end in scopes.get(row["function"], []))]
            hasPlace = [isinstance(place, dict) or any(row[0] <= address < row[1] for row in place or [])
                        for place in places]
            with self.subTest(stop, variable=name):
                self.assertIn(value != "not available", hasPlace)
            checked += 1
        self.assertGreater(checked, 0)


if __name__ == "__main__":
    unittest.main()
