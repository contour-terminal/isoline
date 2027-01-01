#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Self-test of scripts/make-fuzz-dictionaries.py (docs/fuzzing.md, "Dictionaries"): what each dictionary holds, that
libFuzzer reads it, that --check names what is stale, missing or nobody's, and that a table which no longer reads as
the script expects is an error rather than a shorter dictionary."""

import contextlib
import importlib.util
import io
import pathlib
import re
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parent.parent
SCRIPT = ROOT / "scripts" / "make-fuzz-dictionaries.py"


def loadModule():
    spec = importlib.util.spec_from_file_location("make_fuzz_dictionaries", SCRIPT)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


maker = loadModule()


def wordsOf(text):
    """The words of a dictionary, read as libFuzzer's ParseOneDictionaryEntry() reads a line (FuzzerUtil.cpp)."""
    words = []
    for line in text.splitlines():
        if not line.strip() or line.startswith("#"):
            continue
        quoted = re.fullmatch(r'(?:[A-Za-z0-9_]+=)?"((?:[^"\\]|\\\\|\\"|\\x[0-9A-F]{2})+)"', line)
        if quoted is None:
            raise AssertionError(f"no dictionary entry: {line}")
        words.append(re.sub(rb'\\(x[0-9A-F]{2}|.)',
                            lambda match: bytes([int(match[1][1:], 16)]) if len(match[1]) == 3 else match[1],
                            quoted[1].encode("ascii")))
    return words


WORDS = {name: wordsOf(maker.dictionaryText(name)) for name in maker.DICTIONARIES}


class Contents(unittest.TestCase):
    def test_every_word_is_one_libfuzzer_takes(self):
        for name, words in WORDS.items():
            with self.subTest(dictionary=name):
                self.assertTrue(words)
                self.assertEqual(len(words), len(set(words)), "a word twice")
                # A longer one is dropped without a word (FuzzerDriver.cpp, Word::GetMaxSize()).
                self.assertLessEqual(max(map(len, words)), 64)

    def test_the_binary_dictionary_holds_preambles_sections_and_opcodes(self):
        words = WORDS["wasm-binary"]
        for word in (b"\0asm\x01\0\0\0", b"\0asm\x0d\0\x01\0",  # A core module, a component.
                     b"\x00", b"\x01", b"\x0c", b"\x0d",       # Section ids: custom, type, data count, tag.
                     b"\x6a",                                  # i32.add.
                     b"\xfc\x0a",                              # memory.copy.
                     b"\xfd\x80\x01",                          # i16x8.abs: sub-opcode 128, a LEB128 of two bytes.
                     b"\xfe\x00", b"\xfb\x17"):                # memory.atomic.notify, ref.cast (ref null).
            with self.subTest(word=word.hex()):
                self.assertIn(word, words)

    def test_every_opcode_row_is_a_word(self):
        rows = sum(line.startswith("ISOLINE_OPCODE(") for line in
                   (ROOT / "src/isoline/binary/Opcodes.def").read_text(encoding="utf-8").splitlines())
        opcodes = maker.opcodes()
        self.assertEqual(len(opcodes), rows)
        self.assertLessEqual({entry.word for entry in opcodes}, set(WORDS["wasm-binary"]))

    def test_the_text_dictionary_holds_what_the_text_format_spells(self):
        words = WORDS["wasm-text"]
        for word in (b"module", b"nan:canonical", b"i32.add", b"i32.atomic.rmw8.cmpxchg_u", b"select", b"ref.cast"):
            with self.subTest(word=word):
                self.assertIn(word, words)
        for internal in (b"select_t", b"ref.test_null", b"ref.cast_null"):
            with self.subTest(word=internal):
                self.assertNotIn(internal, words)
        self.assertNotIn(b"canon", words)

    def test_the_component_dictionary_adds_the_components_keywords(self):
        self.assertLess(set(WORDS["wasm-text"]), set(WORDS["component-text"]))
        for word in (b"canon", b"waitable-set.new"):
            self.assertIn(word, WORDS["component-text"])

    def test_the_wit_dictionary_holds_keywords_and_punctuation(self):
        for word in (b"world", b"error-context", b"->", b"_"):
            with self.subTest(word=word):
                self.assertIn(word, WORDS["wit"])

    def test_bytes_and_quotes_are_escaped(self):
        self.assertEqual(maker.quoted(b'a"\\\x00\xff '), '"a\\"\\\\\\x00\\xFF "')
        self.assertEqual(wordsOf(maker.quoted(b'a"\\\x00\xff ')), [b'a"\\\x00\xff '])


class Tables(unittest.TestCase):
    def test_a_renamed_table_is_an_error(self):
        with self.assertRaises(maker.TableError) as raised:
            maker.tableBody("inline constexpr auto Other = std::to_array<int>({\n});", "Keywords", "Keywords.hpp")
        self.assertIn("Keywords", str(raised.exception))

    def test_a_row_of_another_shape_is_an_error(self):
        table = 'auto Rows = std::to_array<Row>({\n    { "as" },\n    { Spelling },\n});\n'
        with self.assertRaises(maker.TableError) as raised:
            maker.stringRows(table, "Rows", "Tokens.hpp")
        self.assertIn("Spelling", str(raised.exception))

    def test_comments_in_a_table_are_no_rows(self):
        table = 'auto Rows = std::to_array<Row>({\n    "as", // not "this"\n    "async",\n});\n'
        self.assertEqual(maker.stringRows(table, "Rows", "Tokens.hpp"), ["as", "async"])

    def test_an_opcode_row_of_another_shape_is_an_error(self):
        with self.assertRaises(maker.TableError):
            maker.opcodes('ISOLINE_OPCODE(Nop, 0x00, 0x01, "nop", None, None, Mvp)\nISOLINE_OPCODE(Else, X, 1, "else")\n')


class Command(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.directory = pathlib.Path(scratch.name) / "dictionaries"

    def run_(self, *arguments):
        errors = io.StringIO()
        with contextlib.redirect_stderr(errors):
            status = maker.main(["--directory", str(self.directory), *arguments])
        return status, errors.getvalue()

    def test_what_it_writes_is_current(self):
        self.assertEqual(self.run_()[0], 0)
        self.assertEqual(self.run_("--check"), (0, ""))
        for name in maker.DICTIONARIES:
            self.assertNotIn(b"\r", (self.directory / f"{name}.dict").read_bytes())

    def test_check_names_what_is_stale_missing_or_nobodys(self):
        self.run_()
        with (self.directory / "wit.dict").open("a", encoding="utf-8") as file:
            file.write('"typed"\n')
        (self.directory / "wasm-text.dict").unlink()
        (self.directory / "stray.dict").write_text('"stray"\n', encoding="utf-8")
        status, errors = self.run_("--check")
        self.assertEqual(status, 1)
        for word in ("wit.dict", "wasm-text.dict", "stray.dict", "make-fuzz-dictionaries.py"):
            with self.subTest(word=word):
                self.assertIn(word, errors)
        self.assertNotIn("wasm-binary.dict", errors)
        self.assertFalse((self.directory / "wasm-text.dict").exists(), "--check writes nothing")


if __name__ == "__main__":
    unittest.main()
