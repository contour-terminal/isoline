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


def pointersIn(text):
    """The (algorithm, name) of each find result check-portable-ranges finds bound to a pointer in @p text."""
    return [(finding[2], finding[3]) for finding in check.pointerFindingsIn(text, pathlib.Path("fixture.cpp"))]


class PointerFromFind(unittest.TestCase):
    def test_theFourThatBrokeWindows(self):
        # P14b's TcpStates.hpp, ImplicitBindRows.hpp and SocketOptions.hpp, and P16's cli/Reference.cpp (#465).
        self.assertEqual(
            pointersIn("auto const* const row = std::ranges::find(TcpTransitionRows, op, &TcpTransitionRow::op);"),
            [("find", "row")])
        self.assertEqual(
            pointersIn("    auto const* const renderer = std::ranges::find(ReferenceRenderers, block,\n"
                       "                                                    &ReferenceRenderer::block);"),
            [("find", "renderer")])

    def test_eachAlgorithmInEachSpellingAndDeclaration(self):
        for algorithm in check.FindAlgorithms:
            for call in (f"std::ranges::{algorithm}(v, k)", f"std::{algorithm}(b, e, k)",
                         f"::std::{algorithm}(b, e, k)", f"ranges::{algorithm}(v, k)",
                         f"std::ranges::{algorithm}<V>(v, k)"):
                for declaration in (f"auto const* x = {call};", f"auto* const x = {call};", f"auto *x = {call};",
                                    f"Row const* const x = {call};", f"const Row* x{{{call}}};",
                                    f"ns::Row<int> const* x = {{{call}}};", f"auto const* x({call});"):
                    with self.subTest(declaration=declaration):
                        self.assertEqual(pointersIn(declaration), [(algorithm, "x")])

    def test_aDeclarationAcrossLines(self):
        self.assertEqual(pointersIn("auto const* const row =\n    std::ranges::find_if(rows, matches);"),
                         [("find_if", "row")])
        self.assertEqual(check.pointerFindingsIn("int a;\nauto* p =\n  std::ranges::max_element(v);",
                                                 pathlib.Path("f.cpp"))[0][1], 2)

    def test_whatMSVCAcceptsIsNoFinding(self):
        for line in ("auto const row = std::ranges::find(rows, key, &Row::key);",
                     "auto const it = std::ranges::find_if(rows, matches);",
                     "auto const* const data = rows.data();",
                     "auto const* const row = &*std::ranges::find(rows, key, &Row::key);",
                     "auto const* const row = std::to_address(std::ranges::find(rows, key));",
                     "auto const* definition = find(module, name);",
                     "auto* const task = tasks.find(id);",
                     "auto const* const s = std::ranges::findings(v);",
                     "*out = std::ranges::find(rows, key);",
                     "return *it = std::ranges::find(rows, key);",
                     "auto const n = a * b == std::ranges::find(rows, key) - begin;"):
            with self.subTest(line=line):
                self.assertEqual(pointersIn(line), [])

    def test_commentsAndStringsAreNoFinding(self):
        self.assertEqual(pointersIn("// auto const* const row = std::ranges::find(rows, key);"), [])
        self.assertEqual(pointersIn("/* auto* row =\n std::ranges::find(rows, key); */ int x;"), [])
        self.assertEqual(pointersIn('puts("auto const* row = std::ranges::find(rows, key);");'), [])


def namesUsedIn(text):
    return [finding[2] for finding in check.nameFindingsIn(text, pathlib.Path("fixture.cpp"))]


class MissingNames(unittest.TestCase):
    def test_theTwoThatBrokeMacOS(self):
        # #457's DispatchRows_test.cpp and P17a's c/Cache_test.cpp.
        self.assertEqual(namesUsedIn("auto threads = std::vector<std::jthread> {};"), ["jthread"])
        self.assertEqual(namesUsedIn("auto watcher = std::jthread { [&] { run(); } };"), ["jthread"])

    def test_theAlgorithmThatBrokeMacOS(self):
        # compiler/registerallocation/SpillSlots.cpp; the adaptor of the same name is in every library.
        self.assertEqual(namesUsedIn("std::ranges::iota(order, uint32_t { 0 });"), ["ranges::iota"])
        self.assertEqual(namesUsedIn("for (auto const i: std::views::iota(0, 3)) {}"), [])
        self.assertEqual(namesUsedIn("auto r = std::ranges::views::iota(0, 3);"), [])
        self.assertEqual(namesUsedIn("std::ranges::copy(std::views::iota(0, n), order.begin());"), [])

    def test_commentsAndOtherNamesAreNoFinding(self):
        self.assertEqual(namesUsedIn("// Apple's libc++ has no std::jthread."), [])
        self.assertEqual(namesUsedIn("auto t = std::thread { f };  // not a std::jthread"), [])
        self.assertEqual(namesUsedIn("auto t = isoline::testing::JoiningThread { f };"), [])
        self.assertEqual(namesUsedIn("auto t = std::jthreads;"), [])


def lambdaLinesIn(text):
    """The lines check-portable-ranges finds `if constexpr (requires ...)` in a lambda's body on, in order."""
    return [finding[1] for finding in check.lambdaRequiresFindingsIn(text, pathlib.Path("fixture.cpp"))]


class LambdaRequires(unittest.TestCase):
    def test_theFormThatBrokeWindows(self):
        # e26191b14's: a generic lambda's check of its trait's member, which MSVC 19.52 evaluated false.
        self.assertEqual(lambdaLinesIn("auto const roleOf = [&](auto role) {\n"
                                       "    if constexpr (requires { trait.role(role); })\n"
                                       "        return trait.role(role);\n"
                                       "};\n"), [2])

    def test_eachLambdaShape(self):
        for introducer in ("[]", "[&]", "[=, this]", "[]()", "[](auto const& x) -> int", "[]<typename T>(T x)",
                           "[x = 1]() mutable", "[]() noexcept", "[]() constexpr", "[](auto x) -> std::pair<int, int>"):
            with self.subTest(introducer=introducer):
                for check_ in ("requires", "!requires"):
                    text = f"auto f = {introducer} {{ if constexpr ({check_} {{ x.a; }}) {{}} }};"
                    self.assertEqual(lambdaLinesIn(text), [1])

    def test_aNestedBlockOrLambdaIsStillTheLambdasBody(self):
        self.assertEqual(lambdaLinesIn("std::visit([](auto const& v) {\n    if (ok) {\n"
                                       "        if constexpr (requires { v.bits; }) {}\n    }\n}, value);"), [3])
        self.assertEqual(lambdaLinesIn("auto f = [] { return [](auto v) { if constexpr (requires { v.a; }) {} }; };"),
                         [1])

    def test_outsideALambdaIsNoFinding(self):
        for text in ("template <typename T> void f(T const& t) { if constexpr (requires { t.a; }) {} }",
                     "struct S { void f() { if constexpr (requires { x.a; }) {} } };",
                     "void f() { int a[3] { 1, 2, 3 }; if constexpr (requires { x.a; }) {} }",
                     "void f() { auto const& [a, b] = Pair { 1, 2 }; if constexpr (requires { x.a; }) {} }",
                     "void f() { for (auto const& [k, v]: map) { if constexpr (requires { v.a; }) {} } }",
                     "[[nodiscard]] int f() { if constexpr (requires { x.a; }) {} return 0; }",
                     "void f() { if (v[0]) { if constexpr (requires { x.a; }) {} } }",
                     "void f() { delete[] p; if constexpr (requires { x.a; }) {} }"):
            with self.subTest(text=text):
                self.assertEqual(lambdaLinesIn(text), [])

    def test_aNamedConceptInALambdaIsNoFinding(self):
        self.assertEqual(lambdaLinesIn("auto f = [](auto v) { if constexpr (HasBits<decltype(v)>) {} };"), [])
        self.assertEqual(lambdaLinesIn("auto f = [](auto v) { if constexpr (std::is_integral_v<decltype(v)>) {} };"),
                         [])

    def test_commentsStringsAndSeparatorsAreNoCode(self):
        self.assertEqual(lambdaLinesIn("auto f = [] { /* if constexpr (requires { x.a; }) */ };"), [])
        self.assertEqual(lambdaLinesIn("auto f = [] { // if constexpr (requires { x.a; })\n};"), [])
        self.assertEqual(lambdaLinesIn('auto f = [] { puts("if constexpr (requires { x.a; })"); };'), [])
        # A brace in a raw string, a character literal or after a digit separator does not end the body.
        self.assertEqual(lambdaLinesIn('auto f = [] { auto t = R"x(})x"; auto c = \'}\'; auto n = 0x8000\'0000;\n'
                                       "    if constexpr (requires { x.a; }) {}\n};"), [2])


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
            (root / "examples").mkdir()
            (root / "examples" / "row.cpp").write_text("auto const* const row = std::ranges::find(rows, key);\n")
            self.assertEqual(check.main(["--root", str(root)]), 1)
            (root / "examples" / "row.cpp").write_text("auto const row = std::ranges::find(rows, key);\n")
            self.assertEqual(check.main(["--root", str(root)]), 0)
            (root / "src" / "function.inc").write_text("auto r = v | std::views::chunk(2);\n")
            self.assertEqual(check.main(["--root", str(root)]), 1)
            (root / "src" / "function.inc").write_text("auto f = [](auto v) { if constexpr (requires { v.a; }) {} };\n")
            self.assertEqual(check.main(["--root", str(root)]), 1)
            (root / "src" / "function.inc").write_text("auto f = [](auto v) { if constexpr (A<decltype(v)>) {} };\n")
            self.assertEqual(check.main(["--root", str(root)]), 0)

    def test_theRepositoryIsClean(self):
        # The tree this script lives in: master holds none of the missing adaptors, no find result bound to a
        # pointer and no `if constexpr (requires ...)` in a lambda's body.
        self.assertEqual(check.main([]), 0)


if __name__ == "__main__":
    unittest.main()
