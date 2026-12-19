#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Self-test of cache_invariants.py's helpers: the parts that decide what a case proves."""

import struct
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import cache_invariants as ci  # noqa: E402


def leb(value):
    out = bytearray()
    while True:
        byte = value & 0x7F
        value >>= 7
        out.append(byte | 0x80 if value else byte)
        if not value:
            return bytes(out)


def synthetic_entry(identity, module, sections):
    """An envelope with the given lengths and a payload of (id, contents) sections."""
    entry = bytearray(152)
    struct.pack_into("<I", entry, 128, identity)
    struct.pack_into("<Q", entry, 136, module)
    entry += bytes(identity + module)
    entry += leb(len(sections))
    for identifier, contents in sections:
        entry += bytes([identifier]) + leb(len(contents)) + contents
    return entry


class CodeSectionOffset(unittest.TestCase):
    def test_payload_follows_header_identity_module(self):
        entry = bytearray(400)
        struct.pack_into("<I", entry, 128, 10)
        struct.pack_into("<Q", entry, 136, 25)
        self.assertEqual(ci.payload_offset(entry), 152 + 10 + 25)

    def test_first_byte_of_the_code_contents(self):
        entry = synthetic_entry(10, 25, [(1, bytes(32)), (2, b"\xAA\xBB\xCC"), (3, b"\x01")])
        offset = ci.code_section_offset(entry)
        self.assertEqual(entry[offset:offset + 3], b"\xAA\xBB\xCC")
        self.assertEqual(offset, 152 + 10 + 25 + 1 + (1 + 1 + 32) + 1 + 1)

    def test_multi_byte_lengths_and_counts(self):
        entry = synthetic_entry(0, 0, [(1, bytes(300)), (2, b"\x5A" * 200)])
        offset = ci.code_section_offset(entry)
        self.assertEqual(entry[offset], 0x5A)
        self.assertEqual(offset, 152 + 1 + (1 + 2 + 300) + 1 + 2)

    def test_no_code_section_fails(self):
        with self.assertRaises(ci.Failure):
            ci.code_section_offset(synthetic_entry(0, 0, [(1, bytes(32))]))

    def test_empty_code_section_fails(self):
        with self.assertRaises(ci.Failure):
            ci.code_section_offset(synthetic_entry(0, 0, [(2, b"")]))


class WindowsPaths(unittest.TestCase):
    def test_drive_z_and_backslashes(self):
        self.assertEqual(ci.windows_path("/home/a b/x.wasm"), "Z:\\home\\a b\\x.wasm")

    def test_tool_maps_environment_and_path_arguments_only_when_asked(self):
        import tempfile
        with tempfile.TemporaryDirectory() as scratch:
            home = Path(scratch) / "h"
            windows = ci.Tool(["tool"], home, windows_paths=True)
            for name in ("LOCALAPPDATA", "USERPROFILE", "APPDATA", "HOME"):
                self.assertTrue(windows.environment[name].startswith("Z:\\"), name)
                self.assertNotIn("/", windows.environment[name])
            self.assertEqual(windows.native(home / "x"), ci.windows_path(home / "x"))
            self.assertEqual(windows.native(5), "5")
            native = ci.Tool(["tool"], home / "n")
            self.assertEqual(native.native(home / "x"), str(home / "x"))
            self.assertEqual(native.environment["LOCALAPPDATA"], str(home / "n" / "local"))


class CaseList(unittest.TestCase):
    def test_list_cases_prints_every_case_once(self):
        import contextlib
        import io
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            self.assertEqual(ci.main(["--list-cases"]), 0)
        self.assertEqual(out.getvalue().split(), list(ci.CASES))


class MakeWasm(unittest.TestCase):
    def test_distinct_and_framed(self):
        a, b = ci.make_wasm(1), ci.make_wasm(300)
        self.assertNotEqual(a, b)
        self.assertEqual(a[:8], b"\0asm\x01\0\0\0")
        self.assertIn(bytes([0x41, 0xAC, 0x02, 0x0B]), b)  # i32.const 300 (signed LEB128), end

    def test_negative_free_small_constants(self):
        self.assertIn(bytes([0x41, 0x3F, 0x0B]), ci.make_wasm(63))
        self.assertIn(bytes([0x41, 0xC0, 0x00, 0x0B]), ci.make_wasm(64))

    def test_padding_grows_the_module_by_three_bytes_a_pair(self):
        self.assertEqual(len(ci.make_wasm(5, 100)) - len(ci.make_wasm(5)), 300 + 2)  # plus the two enclosing lengths, one LEB128 byte each


class Expect(unittest.TestCase):
    def test_status_and_streams(self):
        result = ci.Result(0, "5\n", "")
        ci.expect(result, 0, stdout="5\n", stderr="")
        with self.assertRaises(ci.Failure):
            ci.expect(result, 1)
        with self.assertRaises(ci.Failure):
            ci.expect(result, 0, stdout="6\n")
        with self.assertRaises(ci.Failure):
            ci.expect(result, 0, stderr_contains="warning")

    def test_warning_lines_ignore_blank(self):
        self.assertEqual(ci.warning_lines(ci.Result(0, "", "a\n\nb\n")), ["a", "b"])


if __name__ == "__main__":
    unittest.main()
