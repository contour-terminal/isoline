#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Tests check-requirements-hashed.py: what a hashed lock may hold, and what it refuses."""

import importlib.util
import pathlib
import unittest

HERE = pathlib.Path(__file__).resolve().parent
SPEC = importlib.util.spec_from_file_location("checkRequirementsHashed", HERE / "check-requirements-hashed.py")
checker = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(checker)

HASH = "--hash=sha256:" + "0123456789abcdef" * 4


class Lock(unittest.TestCase):
    """findingsOf() on one file's text."""

    def findings(self, text):
        """The findings of @p text."""
        return checker.findingsOf("lock.txt", text)

    def test_clean_file(self):
        text = (f"# a comment\nmkdocs==1.6.1 \\\n    {HASH} \\\n    {HASH}\n"
                f"colorama==0.4.6 ; sys_platform == 'win32' \\\n    {HASH}\n")
        self.assertEqual(self.findings(text), [])

    def test_unpinned_line(self):
        self.assertEqual(self.findings(f"mkdocs>=1.6 \\\n    {HASH}\n"),
                         ["lock.txt:1: not pinned with ==: mkdocs>=1.6"])

    def test_pinned_without_hash(self):
        self.assertEqual(self.findings(f"mkdocs==1.6.1 \\\n    {HASH}\npygments==2.21.0\n"),
                         ["lock.txt:3: pygments has no --hash"])

    def test_short_hash(self):
        self.assertIn("not a sha256 hash", self.findings("mkdocs==1.6.1 --hash=sha256:abc\n")[0])

    def test_other_option_refused(self):
        self.assertIn("option not allowed", self.findings(f"mkdocs==1.6.1 {HASH} --index-url=http://x\n")[0])

    def test_twice_refused(self):
        self.assertIn("pinned twice", self.findings(f"mkdocs==1.6.1 {HASH}\nmkdocs==1.6.0 {HASH}\n")[0])

    def test_empty_refused(self):
        self.assertEqual(self.findings("# nothing\n"), ["lock.txt: no requirement"])

    def test_the_website_lock(self):
        lock = HERE / "site-requirements.txt"
        self.assertEqual(checker.findingsOf(lock.name, lock.read_text(encoding="utf-8")), [])


if __name__ == "__main__":
    unittest.main()
