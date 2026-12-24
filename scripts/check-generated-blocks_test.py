#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Tests check-generated-blocks.py: a registered block must stay on its page, and match its generator."""

import dataclasses
import importlib.util
import pathlib
import shlex
import sys
import tempfile
import unittest

HERE = pathlib.Path(__file__).resolve().parent
SPEC = importlib.util.spec_from_file_location("checkGeneratedBlocks", HERE / "check-generated-blocks.py")
checker = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(checker)

PAGE = "# Page\n\n<!-- table:begin -->\n| a |\n<!-- table:end -->\n"


class Blocks(unittest.TestCase):
    """checkRow() on a page in a scratch repository."""

    def setUp(self):
        self.scratch = tempfile.TemporaryDirectory()
        self.root = pathlib.Path(self.scratch.name)
        (self.root / "page.md").write_text(PAGE, encoding="utf-8")

    def tearDown(self):
        self.scratch.cleanup()

    def findings(self, rowText, update=False):
        """The findings of the registry @p rowText."""
        return [item for row in checker.readRows(rowText)
                for item in checker.checkRow(row, self.root, update=update)]

    def printer(self, text):
        """A generator row's command that prints @p text. The interpreter's path is quoted: the registry splits a
        command as a POSIX shell would, which drops the backslashes of a Windows path (C:\\...\\python.exe)."""
        return f'{shlex.quote(sys.executable)} -I -c "print({text!r})"'

    def test_clean(self):
        self.assertEqual(self.findings("table page.md owner -\n"), [])

    def test_owned_block_missing(self):
        (self.root / "page.md").write_text("# Page\n", encoding="utf-8")
        self.assertIn("owned-block-missing", self.findings("table page.md owner -\n")[0])

    def test_markers_doubled(self):
        (self.root / "page.md").write_text(PAGE + PAGE, encoding="utf-8")
        self.assertIn("block-markers-broken", self.findings("table page.md owner -\n")[0])

    def test_page_missing(self):
        self.assertIn("page-missing", self.findings("table other.md owner -\n")[0])

    def test_generator_matching(self):
        self.assertEqual(self.findings(f"table page.md owner {self.printer('| a |')}\n"), [])

    def test_generator_stale(self):
        self.assertIn("block-stale", self.findings(f"table page.md owner {self.printer('| b |')}\n")[0])

    def test_update_rewrites(self):
        self.assertEqual(self.findings(f"table page.md owner {self.printer('| b |')}\n", update=True), [])
        self.assertIn("| b |", (self.root / "page.md").read_text(encoding="utf-8"))

    def test_cross_built_generator(self):
        """A build for Windows names its program {bin}/tool.exe, and --emulator runs it (a script stands for both)."""
        (self.root / "tool.exe").write_text("print('| a |')\n", encoding="utf-8")
        rows = checker.readRows("table page.md owner {bin}/tool\n")
        emulator = f"{shlex.quote(sys.executable)} -I"
        self.assertEqual(checker.checkRow(rows[0], self.root, binDirectory=self.root, emulator=emulator), [])

    def test_broken_row(self):
        with self.assertRaises(checker.RowError):
            checker.readRows("table page.md\n")

    def test_this_repository(self):
        """Every block of this repository's registry has its markers on its page. Running the generators, some of
        which are programs of a build tree, is generated-blocks-current's part."""
        root = pathlib.Path(checker.__file__).resolve().parent.parent
        rows = checker.readRows((root / "scripts" / "generated-blocks.txt").read_text(encoding="utf-8"))
        self.assertEqual([item for row in rows for item in checker.checkRow(dataclasses.replace(row, generator=None),
                                                                              root)], [])


if __name__ == "__main__":
    unittest.main()
