#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Tests quote-cmake-message.py: the message it quotes, and the files it refuses."""

import contextlib
import importlib.util
import io
import pathlib
import tempfile
import unittest

HERE = pathlib.Path(__file__).resolve().parent
SPEC = importlib.util.spec_from_file_location("quoteCMakeMessage", HERE / "quote-cmake-message.py")
quote = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(quote)

CMAKE = r'''
if(bad)
    message(FATAL_ERROR "[x] it cannot "
                        "go on (a \"reason\"): ${target} links "
                        "${other}.")
endif()
message(STATUS "[x] fine")
'''


class Messages(unittest.TestCase):
    """What it quotes."""

    def test_joins_literals_up_to_the_first_variable(self):
        self.assertEqual(quote.messagesOf(CMAKE, "[x] it cannot"), ['[x] it cannot go on (a "reason")'])

    def test_block_is_indented(self):
        self.assertEqual(quote.block("m", 2), "  ```text\n  m\n  ```")

    def test_none_and_several_refused(self):
        with tempfile.TemporaryDirectory() as scratch:
            path = pathlib.Path(scratch, "c.cmake")
            path.write_text(CMAKE, encoding="utf-8")
            with contextlib.redirect_stderr(io.StringIO()), contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(quote.main([str(path), "[y]"]), 1)
                self.assertEqual(quote.main([str(path), "[x]"]), 1)
                self.assertEqual(quote.main([str(path), "[x] it"]), 0)

    def test_the_packages_refusal(self):
        text = (HERE.parent / "cmake" / "isolineConfig.cmake.in").read_text(encoding="utf-8")
        self.assertEqual(len(quote.messagesOf(text, "[isoline] installed C++ modules need")), 1)


if __name__ == "__main__":
    unittest.main()
