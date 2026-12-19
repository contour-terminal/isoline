#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Self-test of check-portable-ranges.py: fixture sources, and its verdicts on them.

Usage: python3 -I scripts/check-portable-ranges_test.py
"""

import importlib.util
import pathlib
import tempfile
import unittest

SCRIPT = pathlib.Path(__file__).resolve().parent / "check-portable-ranges.py"


def loadCheck():
    """Loads check-portable-ranges.py by path: its name is not an importable module name."""
    spec = importlib.util.spec_from_file_location("check_portable_ranges", SCRIPT)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


check = loadCheck()


def namesIn(text):
    """The adaptors check-portable-ranges finds in @p text, in order."""
    return [finding[2] for finding in check.findingsIn(text, pathlib.Path("fixture.cpp"))]


class Findings(unittest.TestCase):
    def test_eachRowIsFoundInEachSpelling(self):
        # Every row, through std::views, std::ranges::views, an alias's views:: and as a pipe or a call.
        for name, _where, _instead in check.MissingAdaptors:
            with self.subTest(name=name):
                self.assertEqual(namesIn(f"auto r = v | std::views::{name}(2);"), [name])
                self.assertEqual(namesIn(f"for (auto x: std::ranges::views::{name}(v)) {{}}"), [name])
                self.assertEqual(namesIn(f"namespace rv = std::ranges; auto r = rv::views::{name};"), [name])
                self.assertEqual(namesIn(f"std::ranges::{name}_view<V> view;"), [name])

    def test_theTwoThatBrokeMacOS(self):
        # P12's FiberSwitch.cpp (views::chunk) and #218's CanaryCrashFuzzer.cpp (chunk and enumerate).
        self.assertEqual(namesIn("for (auto const option: arguments | std::views::chunk(2))"), ["chunk"])
        self.assertEqual(namesIn("for (auto const [i, b]: std::views::enumerate(bytes))"), ["enumerate"])

    def test_whatLibcxxHasIsNoFinding(self):
        for line in ("auto r = std::views::zip(a, b);", "auto r = a | std::views::join_with(0);",
                     "auto r = std::views::repeat(1, 3);", "auto r = a | std::views::chunk_by(less);",
                     "auto r = a | std::views::as_rvalue;", "auto r = std::views::iota(0, n);",
                     "auto r = a | std::views::transform(f) | std::views::filter(p);"):
            with self.subTest(line=line):
                self.assertEqual(namesIn(line), [])

    def test_core_cpp_enumerateIsTheReplacementNotAFinding(self):
        self.assertEqual(namesIn("for (auto const [i, x]: core::views::enumerate(v)) {}"), [])

    def test_longerNamesAreNotPrefixMatches(self):
        # adjacent_transform is its own row, never adjacent's too; chunk_by is no chunk.
        self.assertEqual(namesIn("auto r = a | std::views::adjacent_transform<2>(f);"), ["adjacent_transform"])
        self.assertEqual(namesIn("auto r = a | std::views::chunk_by(p);"), [])
        self.assertEqual(namesIn("auto r = a | std::views::pairwise_transform(f);"), ["pairwise_transform"])

    def test_commentsAndStringsAreNoFinding(self):
        self.assertEqual(namesIn("// std::views::chunk would be nicer here"), [])
        self.assertEqual(namesIn("auto x = 1; /* views::stride */ auto y = 2;"), [])
        self.assertEqual(namesIn('puts("std::views::enumerate");'), [])
        self.assertEqual(namesIn("/* a block\n std::views::chunk(2)\n */ int x;"), [])
        self.assertEqual(namesIn("/* closed */ auto r = std::views::chunk(2);"), ["chunk"])

    def test_anExemptedLineNamesItsAdaptorAndAReason(self):
        self.assertEqual(namesIn("auto r = v | std::views::chunk(2); // portable-ranges: chunk behind __cpp_lib"), [])
        # An exemption without a reason, or for another adaptor, exempts nothing.
        self.assertEqual(namesIn("auto r = v | std::views::chunk(2); // portable-ranges: chunk"), ["chunk"])
        self.assertEqual(namesIn("auto r = v | std::views::chunk(2); // portable-ranges: stride ok"), ["chunk"])

    def test_aLineWithTwoAdaptorsHasTwoFindings(self):
        self.assertEqual(namesIn("auto r = std::views::enumerate(a | std::views::stride(2));"),
                         ["enumerate", "stride"])


class Tree(unittest.TestCase):
    def test_mainReportsAndFailsOnAFixtureTree(self):
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            (root / "src").mkdir()
            (root / "src" / "bad.cpp").write_text("auto r = v | std::views::chunk(2);\n")
            (root / "src" / "good.hpp").write_text("auto r = std::views::iota(0, 3);\n")
            (root / "src" / "out").mkdir()
            (root / "src" / "out" / "generated.cpp").write_text("auto r = std::views::stride(2);\n")
            (root / "src" / "notes.txt").write_text("std::views::slide\n")
            self.assertEqual(check.main(["--root", str(root)]), 1)
            (root / "src" / "bad.cpp").write_text("auto r = std::views::iota(0, 3);\n")
            self.assertEqual(check.main(["--root", str(root)]), 0)

    def test_theRepositoryIsClean(self):
        # The tree this script lives in: master holds none of the missing adaptors.
        self.assertEqual(check.main([]), 0)


if __name__ == "__main__":
    unittest.main()
