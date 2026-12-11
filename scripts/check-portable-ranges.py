#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Refuses the C++23 range adaptors that a supported standard library lacks.

Every first-party C++ file must build with each toolchain CI builds it with. GCC's libstdc++ and MSVC's STL
implement every C++23 range adaptor, so a Linux or Windows build never notices one that Apple's libc++ (the
macOS lane's AppleClang, Xcode 26) still lacks; the macOS build then fails after review. This check finds
those adaptors by name in the source, where the review sees them. Each row of MissingAdaptors names one,
where it is missing, and what to write instead; a row leaves the table when every supported library has it.

A use is `views::<name>` (std::views, std::ranges::views, or a namespace alias of either) and
`ranges::<name>_view`. A line may carry `// portable-ranges: <name> <reason>` to mark a deliberate use behind a
feature test; none exists today.

Usage:
  check-portable-ranges.py [--root <dir>] [path...]   (default: src/, tests/, benchmarks/ under the root)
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
    ("enumerate", "Apple libc++ (Xcode 26)", "core::views::enumerate (vendor/core-cpp), used across the tree"),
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

SourceSuffixes = (".cpp", ".hpp", ".h", ".cppm", ".ixx", ".inl")
DefaultRoots = ("src", "tests", "benchmarks")
Exemption = re.compile(r"//\s*portable-ranges:\s*(\w+)\s+\S")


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


def sourcesUnder(root, paths):
    """The first-party C++ sources: @p paths, or src/, tests/ and benchmarks/ under @p root; never vendor/ or
    a build tree."""
    starts = [pathlib.Path(path) for path in paths] or [root / name for name in DefaultRoots]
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
    for path in sourcesUnder(root, arguments.paths):
        findings += findingsIn(path.read_text(encoding="utf-8", errors="replace"), path)
    for path, number, name, where, instead in findings:
        shown = path.relative_to(root) if path.is_relative_to(root) else path
        print(f"{shown}:{number}: views::{name} is missing in {where}: {instead}")
    if findings:
        print(f"check-portable-ranges: {len(findings)} finding(s)")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
