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
        guests = builder.parseGuests("# text\n\na | a.c | -O0 -g\nb | b.cpp c.c | -nostdlib | without names, "
                                     "without a record\n")
        self.assertEqual([(guest.name, guest.sources, guest.flags) for guest in guests],
                         [("a", ["a.c"], ["-O0", "-g"]), ("b", ["b.cpp", "c.c"], ["-nostdlib"])])
        self.assertEqual([guest.isFreestanding for guest in guests], [False, True])
        self.assertEqual([guest.options for guest in guests], [set(), {builder.WITHOUT_NAMES, builder.WITHOUT_RECORD}])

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

    def test_aTypeIsNamedByItsOffsetInTheUnit(self):
        text = 'DW_OP_convert (0x0000012b) "DW_ATE_signed_64", DW_OP_lt'
        self.assertEqual(builder.encodeExpression(text, 4, 0x100).hex(), "a8ab8080002d")
        self.assertEqual(builder.encodeExpression(text, 4).hex(), "a8ab8280002d")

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
            {"offset": 14, "kind": "argument", "function": 10, "name": "argument",
             "location": {"bytes": "910c", "text": "DW_OP_fbreg +12"}},
            {"offset": 21, "kind": "variable", "function": 10, "name": "listed",
             "location": [[16, 24, "ed00019f", "DW_OP_WASM_location 0x0 0x1, DW_OP_stack_value"]]},
            {"offset": 44, "kind": "variable", "function": None, "name": "constant",
             "location": {"constant": "7"}}])

    def test_withoutOperatorsTheBytesAreLeft(self):
        record = builder.Recorder(module(), INFO, LINES, {builder.WITHOUT_OPERATORS}).record("LLVM")
        self.assertEqual([row["location"] for row in record["variables"]],
                         [{"bytes": "910c"}, [[16, 24, "ed00019f"]], {"constant": "7"}])

    def test_bytesOfALaterListAreNotTaken(self):
        far = module().replace(bytes.fromhex("0400ed00019f"), bytes(40) + bytes.fromhex("0400ed00019f"))
        size = far.index(b".debug_loc") - 2  # The section's size, one byte, grows with it.
        far = far[:size] + bytes([far[size] + 40]) + far[size + 1:]
        with self.assertRaisesRegex(builder.GuestError, r"\.debug_loc: no bytes of 'DW_OP_WASM_location"):
            builder.Recorder(far, INFO, LINES).record("LLVM")

    def test_bytesThatAreNotInTheSectionFail(self):
        with self.assertRaisesRegex(builder.GuestError, r"\.debug_info: no bytes of 'DW_OP_fbreg \+12'"):
            builder.Recorder(module("02910d"), INFO, LINES).record("LLVM")

    def test_lines(self):
        self.assertEqual(self.record["lines"], [
            {"offset": 0, "version": 4,
             "files": [[1, "/guest/a.c"], [2, "/guest/include/b.h"], [3, "/sdk/include/c.h"]],
             "rows": [[16, 1, 3, 5, "sp"], [24, 2, 4, 0, ""], [32, 2, 4, 0, "se"]]}])

    def test_theWrittenRecordReadsBackAndHasARowALine(self):
        text = builder.writeRecord(self.record)
        self.assertEqual(json.loads(text), self.record)
        self.assertIn('\n{"offset":28,"name":"gone","dropped":true}\n', text)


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
            tool.write_text("#!/bin/sh\necho careful >&2\n", encoding="utf-8")
            with self.assertRaisesRegex(builder.GuestError, "careful"):
                builder.run([tool])

    def test_eachKindOfFileHasABound(self):
        builder.checkSizes({"a.wasm": bytes(10), "a.dwarfdump.json": bytes(10)})
        for suffix, limit in builder.MAX_TOTAL_BYTES.items():
            with self.assertRaisesRegex(builder.GuestError, f"the {re.escape(suffix)} files are {limit} bytes"):
                builder.checkSizes({f"a{suffix}": bytes(limit - 1), f"b{suffix}": bytes(1)})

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
SHOWS = re.compile(r"^\s*// (shows|may show)(?: at (\S+))?: (\w+) = (.*)$")
COMMENT = re.compile(r"^\s*// (.*)$")
KEYWORD = re.compile(r"^(stop|shows|may show|calls|returns)\b.*?: ")

# The texts guests.txt allows for a value.
CHARACTER = r"'(?:[^'\\]|\\.[0-9a-f]*)'"
NUMBER = r"-?(?:0x[0-9a-f]+|inf|\d+(?:\.\d+)?(?:e[+-]\d+)?)"
STRING = r'"(?:[^"\\]|\\.)*"'
NAME = r"[A-Za-z_]\w*"
TEXT = re.compile(rf"not available|may have expired|size \d+|&{NAME}|{NUMBER}(?: {CHARACTER})?|{STRING}|{NAME}(?: \| {NAME})*")
CHILD = re.compile(rf"\*|\[(?:\d+|{STRING})\]|\(anonymous (?:union|struct)\)|{NAME}(?:::{NAME})*")


# The head of a function: a name with arguments that no statement ends, and no statement itself.
FUNCTION = re.compile(r"^(?! *(?:if|for|while|return|//|#)\b)(?! *//)[^=;]*?(\w+)\([^;]*$")


class GrammarError(Exception):
    """A comment that is not as guests.txt says."""


class Shown:
    """A value of a `shows:` comment: its text, or None, and its children, (name, value) each."""

    def __init__(self, text, children):
        self.text = text
        self.children = children

    def hasUnavailable(self):
        """Whether it or a child is stated as `not available`."""
        return self.text == "not available" or any(child.hasUnavailable() for _, child in self.children)


class ValueParser:
    """Reads the value of a `shows:` comment by the grammar of guests.txt."""

    def __init__(self, text):
        self.text = text
        self.offset = 0

    def parse(self):
        """The value, which must be all of the text."""
        value = self.value()
        if self.offset != len(self.text):
            raise GrammarError(f"left over: '{self.text[self.offset:]}'")
        return value

    def takes(self, literal):
        """Whether @p literal comes next, which is then read."""
        found = self.text.startswith(literal, self.offset)
        self.offset += len(literal) if found else 0
        return found

    def match(self, pattern, what):
        """What @p pattern matches next."""
        if not (match := pattern.match(self.text, self.offset)):
            raise GrammarError(f"expected {what} at '{self.text[self.offset:]}'")
        self.offset = match.end()
        return match[0]

    def value(self):
        """A text, children in braces, or both."""
        if self.takes("{ "):
            return Shown(None, self.children())
        text = self.shownText()
        return Shown(text, self.children() if self.takes(" { ") else [])

    def shownText(self):
        """A text without children: a list in parentheses, an error, or one of TEXT."""
        start = self.offset
        if self.takes("("):
            while not self.takes(")"):
                self.shownText()
                if not self.takes(", ") and self.text[self.offset:self.offset + 1] != ")":
                    raise GrammarError(f"expected ', ' or ')' at '{self.text[self.offset:]}'")
        else:
            self.takes("error ")
            self.match(TEXT, "a text")
        return self.text[start:self.offset]

    def children(self):
        """The children up to the closing brace."""
        children = []
        while True:
            name = self.match(CHILD, "a child's name")
            if not self.takes(" = "):
                raise GrammarError(f"expected ' = ' at '{self.text[self.offset:]}'")
            children.append((name, self.value()))
            if self.takes(" }"):
                return children
            if not self.takes(", "):
                raise GrammarError(f"expected ', ' or ' }}' at '{self.text[self.offset:]}'")


class ShowsComment:
    """A `shows:` or `may show:` comment: whether a debugger must know the value, the stop it is for, or None, the
    variable, its value, the source's function around it, or None, and the stops below it in its block."""

    def __init__(self, isCertain, stop, name, value, function, stops):
        self.isCertain = isCertain
        self.stop = stop
        self.name = name
        self.value = ValueParser(value).parse()
        if not isCertain and self.value.hasUnavailable():
            raise GrammarError(f"`may show: {name}` states no value: a debugger may always answer `not available`")
        self.function = function
        self.stops = stops


def showsOf(lines):
    """The `shows:` and `may show:` comments of a source's @p lines."""
    shown = []
    code = [re.sub(r"//.*|/\*.*?\*/|\"(?:[^\"\\]|\\.)*\"|'(?:[^'\\]|\\.)*'", "", line) for line in lines]
    for number, line in enumerate(lines):
        if not (match := SHOWS.match(line)):
            if re.search(r"// (shows|may show)\b", line) and "`" not in line:
                raise GrammarError(f"not a comment of its own, or no NAME = VALUE: '{line.strip()}'")
            continue
        value = match[4]
        for following in lines[number + 1:]:
            if not (comment := COMMENT.match(following)) or KEYWORD.match(comment[1]):
                break
            value += " " + comment[1]
        depth, stops = 0, []
        for below, text in zip(lines[number:], code[number:]):
            if found := STOP.search(below):
                stops.append(found[1])
            depth += text.count("{") - text.count("}")
            if depth < 0:
                break
        # The function: the nearest line above that is the head of one, without its attributes.
        heads = (re.sub(r"__attribute__\(\(.*?\)\)\)?|\[\[.*?\]\]", "", above) for above in reversed(lines[:number]))
        function = next((found[1] for head in heads if (found := FUNCTION.match(head))), None)
        isGlobal = not line.startswith(" ")
        shown.append(ShowsComment(match[1] == "shows", match[2], match[3], value, None if isGlobal else function,
                                  stops))
    return shown


class Grammar(unittest.TestCase):
    def test_valuesHaveATextAndChildren(self):
        text = 'size 2 { ["a b"] = &x { * = 7 }, [1] = { n::Base = { c = 65 \'A\' }, y = "q\\"}" } }'
        value = ValueParser(text).parse()
        self.assertEqual(value.text, "size 2")
        self.assertEqual([name for name, _ in value.children], ['["a b"]', "[1]"])
        self.assertEqual(value.children[0][1].children[0][1].text, "7")
        self.assertEqual([name for name, _ in value.children[1][1].children], ["n::Base", "y"])

    def test_everyKindOfTextIsRead(self):
        for text in ["-5 '\\xfb'", "10 '\\n'", "39 '\\''", "0 '\\0'", "8364 '€'", "0xfffffff0", "1e+100", "-0", "inf",
                     "-2.25", "Read | Execute", "null", "not available", "may have expired", 'error "bad"', "()", '(1, 2.5, "z")', '""']:
            with self.subTest(text):
                self.assertEqual(ValueParser(text).parse().text, text)

    def test_whatDoesNotFitIsRefused(self):
        for text in ["", "1, b = 2", "{ first = 16 } At the second stop", "not available here", "{ a = 1", "{ a = 1, }",
                     "{ a 1 }", "{ }", "(1", "(1 2)", '"open', "{ a = 1 } }", "4000 (wasm64: 8000)"]:
            with self.subTest(text), self.assertRaises(GrammarError):
                ValueParser(text).parse()

    def test_commentsGoOnAndKnowTheirBlock(self):
        lines = textwrap.dedent("""\
            // shows: global = 1
            int global = 1;
            int f(int a)
            {
                // shows: a = { x = 1,
                // y = 2 }
                // shows at two: b = 3
                int b = 3; // stop: one
                {
                    // shows: c = 4
                    int c = 4; // stop: two
                }
                g("}"); // stop: three
            }
            // stop: four
            """).splitlines()
        shown = showsOf(lines)
        self.assertEqual([(each.stop, each.name, each.function, each.stops) for each in shown],
                         [(None, "global", None, ["one", "two", "three", "four"]),
                          (None, "a", "f", ["one", "two", "three"]), ("two", "b", "f", ["one", "two", "three"]),
                          (None, "c", "f", ["two"])])
        self.assertEqual([name for name, _ in shown[1].value.children], ["x", "y"])

    def test_aValueMayBeUncertain(self):
        shown = showsOf(["// may show: a = 1", "// shows: b = 2", "// may show at x: c = 3"])
        self.assertEqual([(each.isCertain, each.stop, each.name, each.value.text) for each in shown],
                         [(False, None, "a", "1"), (True, None, "b", "2"), (False, "x", "c", "3")])

    def test_anUncertainValueIsAValue(self):
        for value in ["not available", "{ a = 1, b = not available }"]:
            showsOf([f"// shows: x = {value}"])
            with self.subTest(value), self.assertRaisesRegex(GrammarError, "states no value"):
                showsOf([f"// may show: x = {value}"])

    def test_theCheckedValuesAreReadFromTheCalls(self):
        lines = ["    EXPECT(f(0x10U) == -5);", "    EXPECT(!g(-1));", "    EXPECT(h(7));", "    EXPECT(a == 3);"]
        self.assertEqual(checkedCalls(lines), {"f": ("16", "-5"), "g": ("-1", "false"), "h": ("7", "true")})

    def test_proseAfterAValueAndCommentsBehindCodeAreRefused(self):
        for text in ["    // shows: a = 1\n    // Prose.\n", "int a = 1; // shows: a = 1\n", "// shows: a\n"]:
            with self.subTest(text), self.assertRaises(GrammarError):
                showsOf(text.splitlines())


class CommittedGuests(unittest.TestCase):
    """What the tests that read the guests rely on."""

    @classmethod
    def setUpClass(cls):
        cls.guests = builder.parseGuests((builder.GUESTS / "guests.txt").read_text(encoding="utf-8"))
        cls.modules = {guest.name: (builder.GUESTS / f"{guest.name}.wasm").read_bytes() for guest in cls.guests}
        cls.records = {guest.name: json.loads((builder.GUESTS / f"{guest.name}.dwarfdump.json").read_text("utf-8"))
                       for guest in cls.guests}

    @staticmethod
    def filesOf(guest):
        """The sources of a guest and the headers beside them: (the file's name, its lines)."""
        names = list(guest.sources)
        for name in names:
            text = (builder.GUESTS / name).read_text(encoding="utf-8")
            names += [header for header in re.findall(r'^#include "(.*)"$', text, re.MULTILINE) if header not in names]
            yield name, text.splitlines()

    def stopsOf(self, guest):
        """The stops of a guest's sources with the addresses at which their lines begin a statement."""
        for name, lines in self.filesOf(guest):
            for number, line in enumerate(lines, 1):
                if match := STOP.search(line):
                    yield match[1], [address for table in self.records[guest.name]["lines"]
                                     for address, file, row, _, flags in table["rows"]
                                     if row == number and [file, f"/guest/{name}"] in table["files"]
                                     and "s" in flags and "e" not in flags]

    def test_theFilesAreThoseOfTheRows(self):
        self.assertEqual(builder.generatedNames(builder.GUESTS),
                         {guest.name + suffix for guest in self.guests for suffix in (".wasm", ".dwarfdump.json")})

    def test_theyAreSmall(self):
        builder.checkSizes({path.name: path.read_bytes() for path in builder.GUESTS.iterdir() if path.is_file()})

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

    def scopesOf(self, record):
        """The name and the ranges of each function and inlined call of a record, by its offset."""
        return {row["offset"]: (row["name"], row.get("ranges", [])) for row in record["functions"] + record["inlined"]}

    def test_everyShownVariableIsInTheRecordOfItsFunction(self):
        for guest in self.guests:
            record = self.records[guest.name]
            scopes = self.scopesOf(record)
            known = {(re.sub("<.*", "", scopes[row["function"]][0] or "") if row["function"] else None, row["name"])
                     for row in record["variables"]}
            for name, lines in self.filesOf(guest):
                for shown in showsOf(lines):
                    with self.subTest(guest.name, file=name, variable=shown.name, function=shown.function):
                        self.assertIn((shown.function, shown.name), known)
                        self.assertTrue(shown.stops)
                        if shown.stop is not None:
                            self.assertIn(shown.stop, {stop for stop, _ in self.stopsOf(guest)})

    # The variables of inlined.cpp whose place has another value at a stop, which the record does not tell.
    OVERWRITTEN = {("pieces-changed", "left"), ("pieces-changed", "right")}

    def test_theOptimisedGuestSaysWhatHasNoPlace(self):
        """In inlined.cpp a value is `not available` exactly where the record has no place for it, a member too,
        or where that has another value by then."""
        guest = next(guest for guest in self.guests if guest.name == "inlined-o2-v5")
        record = self.records[guest.name]
        scopes = self.scopesOf(record)
        first = {name: min(addresses) for name, addresses in self.stopsOf(guest)}
        checked = 0
        for shown in showsOf(dict(self.filesOf(guest))["inlined.cpp"]):
            if shown.function is None:
                continue
            for stop in [shown.stop] if shown.stop else shown.stops:
                places = [placeAt(row["location"], first[stop]) for row in record["variables"]
                          if row["name"] == shown.name and row["function"] in scopes
                          and re.sub("<.*", "", scopes[row["function"]][0]) == shown.function
                          and any(begin <= first[stop] < end for begin, end in scopes[row["function"]][1])]
                with self.subTest(stop, variable=shown.name):
                    # One copy of the function is at the address, so there is one such variable.
                    self.assertEqual(len(places), 1)
                    hasNone = places[0] is None or (stop, shown.name) in self.OVERWRITTEN
                    self.assertEqual(shown.value.text == "not available", hasNone)
                    if places[0] is not None and "DW_OP_piece" in places[0]:
                        available = [name for name, value in shown.value.children if value.text != "not available"]
                        self.assertEqual(places[0].count("DW_OP_piece"), len(available))
                checked += 1
        self.assertGreater(checked, 20)


    def test_theComputedGuestsValuesAreThoseThatRunChecks(self):
        """What computed.c states of `argument` and `value` is what run() passes and compares. A reader that answers
        `not available` would never notice a wrong `may show:`."""
        guest = next(guest for guest in self.guests if guest.sources == ["computed.c"])
        lines = dict(self.filesOf(guest))["computed.c"]
        shown = showsOf(lines)
        stated = {name: {each.function: each.value.text for each in shown if each.name == name}
                  for name in ("argument", "value")}
        calls = checkedCalls(lines)
        self.assertEqual(len(shown), 2 * len(calls))
        self.assertEqual(stated["argument"], {function: argument for function, (argument, _) in calls.items()})
        self.assertEqual(stated["value"], {function: value for function, (_, value) in calls.items()})

    def test_theComputedGuestsVariablesAreExpressions(self):
        """In computed.c each `value` has, at its stop, a place that computes it."""
        guests = [guest for guest in self.guests if guest.sources == ["computed.c"]]
        self.assertEqual({self.records[guest.name]["units"][0]["version"] for guest in guests}, {4, 5})
        for guest in guests:
            record = self.records[guest.name]
            functions = {row["offset"]: row["name"] for row in record["functions"]}
            first = {name: min(addresses) for name, addresses in self.stopsOf(guest)}
            places = {functions[row["function"]]: row["location"] for row in record["variables"]
                      if row["name"] == "value"}
            shown = [each for each in showsOf(dict(self.filesOf(guest))["computed.c"]) if each.name == "value"]
            self.assertEqual({each.function for each in shown}, places.keys())
            self.assertEqual({each.isCertain for each in shown}, {True, False})
            for each in shown:
                with self.subTest(guest.name, function=each.function):
                    place = placeAt(places[each.function], first[each.stops[0]])
                    self.assertIsNotNone(place)
                    operators = set(re.findall(r"DW_OP_\w+", place))
                    self.assertTrue(operators - {"DW_OP_WASM_location", "DW_OP_stack_value"})


# A line of run() that checks what a function returns for a constant: EXPECT(f(1U) == 2), EXPECT(f(1)), EXPECT(!f(1)).
CHECKED_CALL = re.compile(r"^\s*EXPECT\((!?)(\w+)\((-?\w+)\)(?: == (-?\w+))?\);$")


def checkedCalls(lines):
    """The argument and the result of each call that @p lines check, by the function's name, as `shows:` writes them."""
    def decimal(literal):
        return str(int(literal.rstrip("U"), 0))

    calls = {}
    for line in lines:
        if match := CHECKED_CALL.match(line):
            negated, function, argument, result = match.groups()
            calls[function] = (decimal(argument), decimal(result) if result else "false" if negated else "true")
    return calls


def placeAt(location, address):
    """The text of a record's @p location at @p address, or None where there is none."""
    if isinstance(location, dict):
        return location.get("text", "constant")
    return next((text for begin, end, _, text in location or [] if begin <= address < end), None)


if __name__ == "__main__":
    unittest.main()
