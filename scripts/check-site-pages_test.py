#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Tests check-site-pages.py: what it lets a page of the website hold, and what it refuses."""

import importlib.util
import pathlib
import tempfile
import unittest

HERE = pathlib.Path(__file__).resolve().parent
SPEC = importlib.util.spec_from_file_location("checkSitePages", HERE / "check-site-pages.py")
checkSitePages = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(checkSitePages)


class Pages(unittest.TestCase):
    """findingsOf() on one page's text."""

    def findings(self, text):
        """The findings of @p text."""
        return checkSitePages.findingsOf("page.md", text)[0]

    def test_includedCodeIsAccepted(self):
        self.assertEqual(self.findings('```cpp\n--8<-- "a.cpp:b"\n```\n'), [])

    def test_indentedBlockIsReadToo(self):
        self.assertEqual(len(self.findings("    ```cpp\n    int x;\n    ```\n")), 2)

    def test_typedCodeIsRefused(self):
        self.assertIn("page.md:3: code typed", self.findings('```cpp\n--8<-- "a.cpp"\nint x;\n```\n')[0])

    def test_emptyBlockIsRefused(self):
        self.assertIn("page.md:1: a code block that includes no", self.findings("```cpp\n```\n")[0])

    def test_exemptionNeedsAReason(self):
        self.assertEqual(self.findings("<!-- not checked: needs the network -->\n```sh\ngit clone\n```\n"), [])
        self.assertNotEqual(self.findings("<!-- not checked: -->\n```sh\ngit clone\n```\n"), [])

    def test_openBlockIsRefused(self):
        self.assertIn("never ends", self.findings('```cpp\n--8<-- "a.cpp"\n')[0])


class Repository(unittest.TestCase):
    """main() on a tree."""

    def test_regionNoPageShowsIsRefused(self):
        with tempfile.TemporaryDirectory() as scratch:
            root = pathlib.Path(scratch)
            (root / "website").mkdir()
            (root / "examples/website").mkdir(parents=True)
            (root / "examples/website/a.cpp").write_text("// --8<-- [start:used]\n", encoding="utf-8")
            page = root / "website/index.md"
            page.write_text("nothing\n", encoding="utf-8")
            self.assertEqual(checkSitePages.main([scratch]), 1)
            page.write_text('```cpp\n--8<-- "examples/website/a.cpp:used"\n```\n', encoding="utf-8")
            self.assertEqual(checkSitePages.main([scratch]), 0)

    def test_thisRepositoryHolds(self):
        self.assertEqual(checkSitePages.main([]), 0)


if __name__ == "__main__":
    unittest.main()
