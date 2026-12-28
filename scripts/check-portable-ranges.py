#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Refuses the C++23 range adaptors and other library names a supported standard library lacks, and a find result bound
to a pointer.

Every first-party C++ file must build with each toolchain CI builds it with. GCC's libstdc++ and MSVC's STL
implement every C++23 range adaptor, so a Linux or Windows build never notices one that Apple's libc++ (the
macOS lane's AppleClang, Xcode 26) still lacks; the macOS build then fails after review. This check finds
those adaptors by name in the source, where the review sees them. Each row of MissingAdaptors names one,
where it is missing, and what to write instead; a row leaves the table when every supported library has it.

A use is `views::<name>` (std::views, std::ranges::views, or a namespace alias of either) and
`ranges::<name>_view`. A line may carry `// portable-ranges: <name> <reason>` to mark a deliberate use behind a
feature test; none exists today.

The second rule: a declaration of a pointer type (`auto const*`, `auto*`, `T const*`) initialized directly from
an iterator-returning search algorithm (std::ranges::find, find_if, min_element and the rest of FindAlgorithms,
or their std:: forms). Clang and GCC accept it over a std::array, whose iterator is a raw pointer in libc++ and
libstdc++; MSVC's is a class, and the build fails there with C3535 or C2440. It broke master's Windows build
twice (P14b's TcpStates.hpp, ImplicitBindRows.hpp and SocketOptions.hpp; P16's cli/Reference.cpp, #465). The fix
is always `auto const x = std::ranges::find(...)`. The declaration may span lines; it has no exemption.

The third rule: a library type or algorithm a supported standard library lacks (MissingNames), by its std:: name.
std::jthread is missing from the libc++ of the macos-15 runner's toolchain; it broke master's macOS build twice (#457's
DispatchRows_test.cpp, fixed in #475; P17a's c/Cache_test.cpp). The replacement is isoline::testing::JoiningThread.
std::ranges::iota, the algorithm, is missing from Apple's libc++ too (compiler/registerallocation/SpillSlots.cpp);
the adaptor std::views::iota is there, and a copy of it replaces the algorithm (clang-tidy refuses std::iota).

The fourth rule: `if constexpr (requires ...)` inside a lambda's body. MSVC 19.52 evaluated such a check false
although the type had the member (x86-64's FrameTrait::role() in the expansion interpreter's lambdas, 12-26), so
every Windows golden aborted; fix e26191b14 replaced six of them. The fix is a named concept:
`template <typename T> concept GivesRoles = requires(T const& t) { t.role(); };`, then
`if constexpr (GivesRoles<Trait>)`. A lambda's body is the braces after a lambda introducer (`[...]`, not an
attribute's `[[`, a subscript's or a structured binding's), its template parameters, parameters, specifiers and
trailing return type; the check holds anywhere in it, a nested lambda's body included.

Usage:
  check-portable-ranges.py [--root <dir>] [path...]   (default: src/, tests/, examples/, benchmarks/ under the root)
"""

import argparse
import pathlib
import re
import sys

# The adaptors a supported library lacks: (name, where, instead). Measured with Apple clang 21 / Xcode 26.5's
# libc++ on 2026-12-11 (each a -fsyntax-only probe of `#include <ranges>` and one use): zip, join_with, repeat,
# as_rvalue and chunk_by exist there and have no row.
MissingAdaptors = (
    ("chunk", "Apple libc++ (Xcode 26)", "iterate the count of chunks (std::views::iota) and take subspan()s"),
    ("enumerate", "Apple libc++ (Xcode 26)", "core::views::enumerate (core-cpp's core/Ranges.hpp), used across the tree"),
    ("stride", "Apple libc++ (Xcode 26)", "iterate std::views::iota over the count of strides"),
    ("zip_transform", "Apple libc++ (Xcode 26)", "std::views::zip, then std::views::transform"),
    ("cartesian_product", "Apple libc++ (Xcode 26)", "two nested range-based for loops"),
    ("slide", "Apple libc++ (Xcode 26)", "iterate std::views::iota over the windows and take subspan()s"),
    ("adjacent", "Apple libc++ (Xcode 26)", "iterate std::views::iota over the positions and index the range"),
    ("adjacent_transform", "Apple libc++ (Xcode 26)", "iterate std::views::iota over the positions"),
    ("pairwise", "Apple libc++ (Xcode 26)", "iterate std::views::iota over the positions and index the range"),
    ("pairwise_transform", "Apple libc++ (Xcode 26)", "iterate std::views::iota over the positions"),
    ("as_const", "Apple libc++ (Xcode 26)", "std::as_const on the range, or a const reference to it"),
)

# The library types and algorithms a supported library lacks: (name, where, instead). Each is found as std::<name>, a
# whole word.
MissingNames = (
    ("jthread", "the libc++ of the macos-15 runner's toolchain (Xcode 16)",
     "isoline::testing::JoiningThread (src/isoline/testing/JoiningThread.hpp), as the other thread tests use"),
    ("ranges::iota", "Apple libc++", "std::ranges::copy(std::views::iota(first, last), range.begin())"),
)
NamePatterns = tuple(
    (name, where, instead, re.compile(r"\bstd::" + name + r"\b")) for name, where, instead in MissingNames)

SourceSuffixes = (".cpp", ".hpp", ".h", ".cppm", ".ixx", ".inl", ".inc")
DefaultRoots = ("src", "tests", "examples", "benchmarks")
Exemption = re.compile(r"//\s*portable-ranges:\s*(\w+)\s+\S")


# The iterator-returning search algorithms whose result must not be bound to a pointer.
FindAlgorithms = ("find", "find_if", "find_if_not", "find_end", "find_first_of", "adjacent_find", "search",
                  "min_element", "max_element")

# A pointer declaration initialized from one of FindAlgorithms: a type (a word or a template-id, then an optional
# const), one or more `*`, an optional const, the name, and `=`, `{`, `= {` or `(`, then std:: or std::ranges::
# (or an alias's ranges::) and the algorithm. The word before the `*` is a type, never return or throw: an
# assignment through a dereference (`*out = std::ranges::find(...)`) has no word before its `*`.
PointerFromFind = re.compile(
    r"\b(?P<type>[A-Za-z_][\w:]*(?:<[^;{}()]*>)?)(?:\s+const)?\s*\*+\s*(?:const\s+)?(?P<name>[A-Za-z_]\w*)\s*"
    r"(?:=\s*\{?|\{|\()\s*(?:::)?(?:std::ranges::|std::|ranges::)(?P<algorithm>" + "|".join(FindAlgorithms)
    + r")\s*[(<]")
NotATypeWords = frozenset(("return", "co_return", "co_yield", "throw", "case", "else", "do", "delete"))


def patternOf(name):
    """The uses of adaptor @p name: views::name as a whole word (a call, a pipe or a reference), or the view
    type ranges::name_view; never core::views::name, core-cpp's own portable adaptor and the replacement."""
    return re.compile(r"(?<!core::)\bviews::" + name + r"\b|\branges::" + name + r"_view\b")


Patterns = tuple((name, where, instead, patternOf(name)) for name, where, instead in MissingAdaptors)


def stripComments(line, inBlock):
    """@p line without its comments and string literals' contents, so that prose naming an adaptor is no
    finding; @p inBlock says whether a /* */ comment is open at its start.
    @return (code, inBlock at its end)."""
    code = []
    index = 0
    while index < len(line):
        if inBlock:
            end = line.find("*/", index)
            if end < 0:
                return "".join(code), True
            index = end + 2
            inBlock = False
            continue
        if line.startswith("//", index):
            break
        if line.startswith("/*", index):
            inBlock = True
            index += 2
            continue
        if line[index] == '"':
            end = index + 1
            while end < len(line) and line[end] != '"':
                end += 2 if line[end] == "\\" else 1
            code.append('""')
            index = end + 1
            continue
        code.append(line[index])
        index += 1
    return "".join(code), inBlock


def findingsIn(text, path):
    """The uses in @p text of the file @p path: (path, line number, name, where, instead), each line once
    per adaptor, an exempted line aside."""
    findings = []
    inBlock = False
    for number, line in enumerate(text.splitlines(), start=1):
        code, inBlock = stripComments(line, inBlock)
        exempted = {match.group(1) for match in Exemption.finditer(line)}
        for name, where, instead, pattern in Patterns:
            if name not in exempted and pattern.search(code):
                findings.append((path, number, name, where, instead))
    return findings


def pointerFindingsIn(text, path):
    """The declarations in @p text of the file @p path that bind a FindAlgorithms result to a pointer:
    (path, line number of the declaration, algorithm, name), across lines, comments and strings aside."""
    lines = []
    inBlock = False
    for line in text.splitlines():
        code, inBlock = stripComments(line, inBlock)
        lines.append(code)
    code = "\n".join(lines)
    findings = []
    for match in PointerFromFind.finditer(code):
        if match.group("type") in NotATypeWords:
            continue
        number = code.count("\n", 0, match.start()) + 1
        findings.append((path, number, match.group("algorithm"), match.group("name")))
    return findings


def nameFindingsIn(text, path):
    """The uses in @p text of the file @p path of a MissingNames row: (path, line number, name, where, instead), each
    line once per name, comments and strings aside."""
    findings = []
    inBlock = False
    for number, line in enumerate(text.splitlines(), start=1):
        code, inBlock = stripComments(line, inBlock)
        for name, where, instead, pattern in NamePatterns:
            if pattern.search(code):
                findings.append((path, number, name, where, instead))
    return findings


# A requires-expression as the condition of an `if constexpr`.
ConstexprRequires = re.compile(r"\bif\s+constexpr\s*\(\s*!?\s*requires\b")
# What may follow a lambda introducer's `]`: its template parameters, its parameters, its body, a specifier or a
# trailing return type.
AfterIntroducer = re.compile(r"\s*(?:[<({]|->|(?:mutable|constexpr|consteval|noexcept|static)\b)")


def codeOf(text):
    """@p text with its comments removed and its string and character literals emptied (raw strings and digit
    separators understood), its newlines kept, so that braces and brackets in prose or text are no code."""
    code = []
    index = 0
    length = len(text)
    while index < length:
        char = text[index]
        if text.startswith("//", index):
            end = text.find("\n", index)
            index = length if end < 0 else end
            continue
        if text.startswith("/*", index):
            end = text.find("*/", index + 2)
            end = length if end < 0 else end + 2
            code.append("\n" * text.count("\n", index, end))
            index = end
            continue
        if char == '"' and index > 0 and text[index - 1] == "R":
            open_ = text.find("(", index)
            delimiter = text[index + 1:open_]
            end = text.find(")" + delimiter + '"', open_)
            end = length if end < 0 else end + len(delimiter) + 2
            code.append('""' + "\n" * text.count("\n", index, end))
            index = end
            continue
        if char in "\"'":
            if char == "'" and index > 0 and (text[index - 1].isalnum() or text[index - 1] == "_"):
                start = index - 1
                while start > 0 and (text[start - 1].isalnum() or text[start - 1] in "_."):
                    start -= 1
                if text[start].isdigit():
                    index += 1  # a digit separator
                    continue
            end = index + 1
            while end < length and text[end] != char and text[end] != "\n":
                end += 2 if text[end] == "\\" else 1
            code.append(char * 2)
            index = end + 1
            continue
        code.append(char)
        index += 1
    return "".join(code)


def lambdaBodiesIn(code):
    """The spans (start, end) of the lambda bodies in @p code (codeOf()), each from its `{` to its `}`."""
    closers = {}
    stack = []
    for index, char in enumerate(code):
        if char in "([{":
            stack.append(index)
        elif char in ")]}" and stack:
            closers[stack.pop()] = index
    bodies = []
    for index in (match.start() for match in re.finditer(r"\[", code)):
        if code.startswith("[[", index) or index not in closers:
            continue
        before = index - 1
        while before >= 0 and code[before].isspace():
            before -= 1
        if before >= 0 and (code[before].isalnum() or code[before] in "_)]"):
            continue  # a subscript, a declarator's bound, `delete[]`, `operator[]` or a structured binding
        position = closers[index] + 1
        if not AfterIntroducer.match(code, position):
            continue
        while position < len(code) and code[position] not in "{;":
            if code[position] in "(<[" and position in closers:
                position = closers[position]
            elif code[position] in ")]}":
                break  # the introducer was a bracket in an expression
            position += 1
        if position < len(code) and code[position] == "{" and position in closers:
            bodies.append((position, closers[position]))
    return bodies


def lambdaRequiresFindingsIn(text, path):
    """The `if constexpr (requires ...)` checks in @p text of the file @p path that lie in a lambda's body, which
    MSVC 19.52 mis-evaluates: (path, line number)."""
    if not ConstexprRequires.search(text):
        return []
    code = codeOf(text)
    bodies = lambdaBodiesIn(code)
    findings = []
    for match in ConstexprRequires.finditer(code):
        if any(start < match.start() < end for start, end in bodies):
            findings.append((path, code.count("\n", 0, match.start()) + 1))
    return findings


def sourcesUnder(root, paths):
    """The first-party C++ sources: @p paths, or src/, tests/, examples/ and benchmarks/ under @p root; never
    vendor/ or a build tree."""
    starts = [pathlib.Path(path) for path in paths] or [root / name for name in DefaultRoots if (root / name).is_dir()]
    for start in starts:
        if start.is_file():
            yield start
            continue
        for path in sorted(start.rglob("*")):
            if path.suffix in SourceSuffixes and path.is_file() and "out" not in path.relative_to(start).parts:
                yield path


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--root", default=str(pathlib.Path(__file__).resolve().parent.parent))
    parser.add_argument("paths", nargs="*")
    arguments = parser.parse_args(argv)
    root = pathlib.Path(arguments.root)
    findings = []
    pointerFindings = []
    nameFindings = []
    lambdaFindings = []
    for path in sourcesUnder(root, arguments.paths):
        text = path.read_text(encoding="utf-8", errors="replace")
        findings += findingsIn(text, path)
        pointerFindings += pointerFindingsIn(text, path)
        nameFindings += nameFindingsIn(text, path)
        lambdaFindings += lambdaRequiresFindingsIn(text, path)

    def shown(path):
        return path.relative_to(root) if path.is_relative_to(root) else path

    for path, number, name, where, instead in findings:
        print(f"{shown(path)}:{number}: views::{name} is missing in {where}: {instead}")
    for path, number, algorithm, name in pointerFindings:
        print(f"{shown(path)}:{number}: {name} binds {algorithm}'s iterator to a pointer, which MSVC refuses (its "
              f"std::array iterator is no raw pointer: C3535/C2440): write auto const {name} = ...")
    for path, number, name, where, instead in nameFindings:
        print(f"{shown(path)}:{number}: std::{name} is missing in {where}: {instead}")
    for path, number in lambdaFindings:
        print(f"{shown(path)}:{number}: if constexpr (requires ...) in a lambda's body, which MSVC 19.52 "
              f"mis-evaluates: test a named concept instead (template <typename T> concept C = requires ...; "
              f"if constexpr (C<T>))")
    count = len(findings) + len(pointerFindings) + len(nameFindings) + len(lambdaFindings)
    if count:
        print(f"check-portable-ranges: {count} finding(s)")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
