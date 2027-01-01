#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Writes libFuzzer's dictionaries, tests/fuzz/dictionaries/<name>.dict (docs/fuzzing.md, "Dictionaries"), from the
tables the readers under test read: the opcode table, the section and preamble tables, and the keyword tables. A row
of tests/fuzz/targets.txt names its dictionary in its dictionary column.

    make-fuzz-dictionaries.py [--directory <directory>] [--check]

Without --check it writes them; with it, it fails when one differs from the tables, is missing, or is none of
DICTIONARIES, and writes nothing (the CTest fuzz-dictionaries-current). Adding a dictionary is adding a row there."""

import argparse
import pathlib
import re
import sys
from typing import NamedTuple

ROOT = pathlib.Path(__file__).resolve().parent.parent
SOURCE = ROOT / "src" / "isoline"
DIRECTORY = ROOT / "tests" / "fuzz" / "dictionaries"

# libFuzzer drops a longer word without saying so (its Word::GetMaxSize()).
MAX_WORD_BYTES = 64


class TableError(Exception):
    """A table of the source tree that no longer reads as this script expects: the file and the table, by name."""


class Entry(NamedTuple):
    """One word of a dictionary, and the name it is written with: none for a word that says itself what it is."""

    word: bytes
    name: str = ""


def readSource(path):
    """The text of src/isoline/@p path."""
    return (SOURCE / path).read_text(encoding="utf-8")


def tableBody(text, table, path):
    """What stands between the braces of `<table> = std::to_array<...>({ ... })` in @p text, its comments dropped."""
    found = re.search(rf"\b{table} = std::to_array<[^;]*?>\(\s*\{{(.*?)\}}\);", text, re.DOTALL)
    if found is None:
        raise TableError(f"{path}: no table {table}")
    return re.sub(r"//[^\n]*", "", found[1])


def rowsOf(text, table, path, pattern):
    """The matches of @p pattern in table @p table, which must be all it holds but commas and spaces."""
    body = tableBody(text, table, path)
    rows = re.findall(pattern, body)
    rest = re.sub(pattern, "", body).replace(",", "").strip()
    if not rows or rest:
        raise TableError(f"{path}: {table} holds what is no row to this script: '{rest[:80]}'")
    return rows


def stringRows(text, table, path):
    """The strings of a table whose rows are a string each, in braces of their own or not."""
    return rowsOf(text, table, path, r'(?:\{\s*)?"([^"\\]+)"(?:\s*\})?')


def leb128(value):
    """@p value as an unsigned LEB128, as the binary format writes a prefixed instruction's sub-opcode."""
    encoded = bytearray()
    while True:
        value, low = value >> 7, value & 0x7F
        encoded.append(low | (0x80 if value else 0))
        if not value:
            return bytes(encoded)


class OpcodeEntry(NamedTuple):
    """One row of Opcodes.def: its enumerator, its bytes, and its table text."""

    name: str
    word: bytes
    text: str


def opcodes(text=None):
    """Every row of Opcodes.def, or of @p text."""
    path = "binary/Opcodes.def"
    entries = []
    for line in (text if text is not None else readSource(path)).splitlines():
        if not line.startswith("ISOLINE_OPCODE"):
            continue
        row = re.fullmatch(r'ISOLINE_OPCODE\((\w+), (0x[0-9A-F]{2}), (0x[0-9A-F]+|\d+), "([^"]+)", .*\)', line)
        if row is None:
            raise TableError(f"{path}: no row to this script: {line}")
        prefix, code = int(row[2], 16), int(row[3], 0)
        entries.append(OpcodeEntry(row[1], bytes([prefix]) + leb128(code) if prefix else bytes([code]), row[4]))
    return entries


def preambles():
    """The eight bytes a core module and a component start with (component/binary/Grammar.hpp)."""
    path = "component/binary/Grammar.hpp"
    text = readSource(path)
    byte = r"std::byte \{ 0x([0-9A-F]{2}) \}"
    magic = bytes(int(value, 16) for value in rowsOf(text, "Magic", path, byte))
    rows = rowsOf(text, "PreambleTable", path,
                  rf"\{{ \.word = \{{ {byte}, {byte}, {byte}, {byte} \}},\s*\.layer = LayerKind::(\w+) \}}")
    return [Entry(magic + bytes(int(value, 16) for value in row[:4]), f"preamble_{row[4]}") for row in rows]


def sectionIds():
    """The core sections' ids, the custom section's first. A component's are among their bytes."""
    path = "binary/Encodings.hpp"
    text = readSource(path)
    custom = re.search(r"CustomSectionId = uint8_t \{ (\d+) \};", text)
    if custom is None:
        raise TableError(f"{path}: no CustomSectionId")
    rows = rowsOf(text, "SectionEncodings", path,
                  r"\{ \.id = (\d+), \.anchor = SectionAnchor::(\w+), \.required = [\w:]+ \}")
    return [Entry(bytes([int(number)]), f"section_{name}") for number, name in [(custom[1], "Custom"), *rows]]


def binaryWords():
    """The binary format's words. A section's id is also an opcode: one word."""
    return [*preambles(), *sectionIds(), *(Entry(opcode.word, opcode.name) for opcode in opcodes())]


def textWords():
    """The core text format's keywords and instructions, but the table texts it does not spell (InternalTextNames)."""
    path = "text/Instructions.hpp"
    internal = {name for name, _ in rowsOf(readSource(path), "InternalTextNames", path,
                                           r'\{ \.opcode = binary::Opcode::(\w+), \.text = "([^"]+)" \}')}
    path = "text/Keywords.hpp"
    keywords = stringRows(readSource(path), "Keywords", path)
    return [Entry(text.encode()) for text in
            [*keywords, *(opcode.text for opcode in opcodes() if opcode.name not in internal)]]


def componentTextWords():
    """The text format's words with the component model's."""
    path = "text/Keywords.cpp"
    return [*textWords(), *(Entry(text.encode()) for text in stringRows(readSource(path), "ComponentKeywords", path))]


def witWords():
    """WIT's keywords and punctuation."""
    path = "wit/Tokens.hpp"
    text = readSource(path)
    return [Entry(word.encode()) for table in ("KeywordRows", "PunctuationRows")
            for word in stringRows(text, table, path)]


# Every dictionary: its name, and what lists its words.
DICTIONARIES = {
    "wasm-binary": binaryWords,
    "wasm-text": textWords,
    "component-text": componentTextWords,
    "wit": witWords,
}


def quoted(word):
    """@p word as a dictionary spells it."""
    characters = (chr(byte) if 0x20 <= byte < 0x7F else f"\\x{byte:02X}" for byte in word)
    return '"' + "".join({'"': '\\"', "\\": "\\\\"}.get(character, character) for character in characters) + '"'


def dictionaryText(name):
    """The file of dictionary @p name: each word once, under its first name."""
    entries = {}
    for entry in DICTIONARIES[name]():
        if len(entry.word) > MAX_WORD_BYTES:
            raise TableError(f"{name}: {quoted(entry.word)} is over libFuzzer's {MAX_WORD_BYTES} bytes a word")
        entries.setdefault(entry.word, entry.name)
    lines = ["# SPDX-License-Identifier: Apache-2.0",
             "# Written by scripts/make-fuzz-dictionaries.py from the tables under src/isoline/: do not edit."]
    lines += [f"{label}={quoted(word)}" if label else quoted(word) for word, label in entries.items()]
    return "\n".join(lines) + "\n"


def findings(directory):
    """What is not current in @p directory, a line each."""
    found = []
    for name in DICTIONARIES:
        path = directory / f"{name}.dict"
        if not path.is_file():
            found.append(f"{path.name}: missing")
        elif path.read_bytes() != dictionaryText(name).encode():
            found.append(f"{path.name}: not what the tables say")
    return found + [f"{path.name}: no dictionary of this script" for path in sorted(directory.glob("*"))
                    if path.stem not in DICTIONARIES or path.suffix != ".dict"]


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--directory", type=pathlib.Path, default=DIRECTORY, help="where the dictionaries are")
    parser.add_argument("--check", action="store_true", help="fail when one is not current, and write nothing")
    arguments = parser.parse_args(argv)
    try:
        if not arguments.check:
            arguments.directory.mkdir(parents=True, exist_ok=True)
            for name in DICTIONARIES:
                (arguments.directory / f"{name}.dict").write_bytes(dictionaryText(name).encode())
            return 0
        found = findings(arguments.directory)
    except TableError as error:
        print(f"make-fuzz-dictionaries.py: {error}", file=sys.stderr)
        return 2
    for finding in found:
        print(f"make-fuzz-dictionaries.py: {finding}", file=sys.stderr)
    if found:
        print("Run scripts/make-fuzz-dictionaries.py, and commit what it writes.", file=sys.stderr)
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
