#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Checks that cache::detail::parseObject, which reads an object's envelope without its MAC, is called only
from the two roots that decide what may be parsed (P8 D11): verifyObject, after the MAC verifies, and
acceptFromTrustedChannel, for bytes the embedder's verified channel delivered. parseObject's own overloads
forward to each other, which is no new root. No other function may hand unverified bytes to the loader.

A finding is a call of parseObject whose innermost enclosing function is none of AllowedCallers, each a pair
of a function and the file that holds it (cache/Envelope.cpp), in a file no AllowedFiles row names. Comments,
string and character literals are blanked first, so that prose naming the function is no call. A function is recognised by the name before the parameter list that precedes its
body's opening brace.

Usage:
  check-parse-object-roots.py <source directory>
Exit status: 0 clean, 1 findings (listed on stderr), 2 a usage error.
"""

import pathlib
import re
import sys

# Where the roots live: the only file that may call parseObject outside tests.
EnvelopeFile = re.compile(r"(^|/)cache/Envelope\.cpp$")

# The functions that may call parseObject, each in the file that holds it, and why.
AllowedCallers = (
    (EnvelopeFile, "verifyObject", "parses only after the MAC over the bytes verifies (D7)"),
    (EnvelopeFile, "acceptFromTrustedChannel",
     "the embedder's verified channel delivered the bytes (spec 14 rule 7, D11)"),
    (EnvelopeFile, "parseObject", "its own overloads forward to each other"),
)

# The files whose calls are no root, and why: tests and the engine-free link probe, which no shipped
# binary links.
AllowedFiles = (
    (re.compile(r"_test\.cpp$"), "tests exercise the parser directly"),
    (re.compile(r"(^|/)cache/testing/LinkProbe\.cpp$"), "the link probe references every cache symbol"),
)

Call = re.compile(r"\bparseObject\s*\(")


def blank(text):
    """@return @p text with comments, string and character literals replaced by spaces, newlines kept."""
    out = []
    index = 0
    length = len(text)
    while index < length:
        char = text[index]
        pair = text[index:index + 2]
        if pair == "//":
            end = text.find("\n", index)
            end = length if end < 0 else end
            out.append(" " * (end - index))
            index = end
        elif pair == "/*":
            end = text.find("*/", index + 2)
            end = length if end < 0 else end + 2
            out.append(re.sub(r"[^\n]", " ", text[index:end]))
            index = end
        elif char in "\"'":
            end = index + 1
            while end < length and text[end] != char:
                end += 2 if text[end] == "\\" else 1
            end = min(end + 1, length)
            out.append(re.sub(r"[^\n]", " ", text[index:end]))
            index = end
        else:
            out.append(char)
            index += 1
    return "".join(out)


# What may stand between a function's parameter list and its body: qualifiers and a trailing return type.
Tail = re.compile(r"(?:\s|const\b|noexcept\b|override\b|final\b|mutable\b|&|->[^;{}()]*)*")
Keywords = {"if", "for", "while", "switch", "catch", "return", "sizeof", "alignof", "decltype", "requires",
            "noexcept"}


def functionNameBefore(text, brace):
    """@return The name of the function whose body opens at @p brace, or None where the brace opens a lambda,
    a statement's block or anything else: the identifier before the parenthesised list that ends, past
    qualifiers and a trailing return type, right before the brace."""
    head = text[:brace]
    close = head.rfind(")")
    if close < 0 or not Tail.fullmatch(head, close + 1):
        return None
    depth = 0
    for index in range(close, -1, -1):
        depth += {")": 1, "(": -1}.get(head[index], 0)
        if depth == 0:
            name = re.search(r"([A-Za-z_]\w*)\s*$", head[:index])
            return None if name is None or name.group(1) in Keywords else name.group(1)
    return None


# The qualifiers before a name (cache::detail::), skipped to find what precedes it.
Qualifiers = re.compile(r"(?:[A-Za-z_]\w*\s*::\s*)*$")


def isDeclaration(text, position):
    """@return Whether the parseObject at @p position is declared there rather than called: a type, whose last
    character is a letter, a digit, '_', '>', '*' or '&', precedes its qualified name, and no 'return' is it."""
    prefix = text[:position]
    prefix = prefix[:Qualifiers.search(prefix).start()].rstrip()
    if not prefix or re.search(r"\breturn$", prefix):
        return False
    return prefix[-1].isalnum() or prefix[-1] in "_>*&"


def callers(text):
    """@return (line, enclosing function or None) for every parseObject call in @p text, already blanked."""
    stack = []
    found = []
    events = sorted([(m.start(), "call") for m in Call.finditer(text)]
                    + [(i, c) for i, c in enumerate(text) if c in "{}"])
    for position, kind in events:
        if kind == "{":
            stack.append(functionNameBefore(text, position))
        elif kind == "}":
            if stack:
                stack.pop()
        else:
            # A declaration or definition of parseObject itself is no call: a type, not an operand, precedes it.
            if isDeclaration(text, position):
                continue
            line = text.count("\n", 0, position) + 1
            names = [name for name in stack if name is not None]
            enclosing = names[-1] if names else None
            found.append((line, enclosing))
    return found


def findings(path, source):
    """@return The findings of the file at @p path holding @p source, as messages."""
    if "parseObject" not in source or any(pattern.search(path) for pattern, _ in AllowedFiles):
        return []
    allowed = {name for pattern, name, _ in AllowedCallers if pattern.search(path)}
    return [f"{path}:{line}: parseObject called from {enclosing or 'outside any function'}; only "
            + " and ".join(name for _, name, _ in AllowedCallers[:2]) + " in cache/Envelope.cpp may parse an object"
            for line, enclosing in callers(blank(source)) if enclosing not in allowed]


def main(arguments):
    if len(arguments) != 1:
        print(__doc__, file=sys.stderr)
        return 2
    root = pathlib.Path(arguments[0])
    if not root.is_dir():
        print(f"error: {root} is no directory", file=sys.stderr)
        return 2
    messages = []
    for path in sorted(root.rglob("*")):
        if path.suffix in {".cpp", ".hpp", ".h", ".cppm", ".ixx"} and path.is_file():
            relative = path.relative_to(root).as_posix()
            messages += findings(relative, path.read_text(encoding="utf-8", errors="replace"))
    for message in messages:
        print(message, file=sys.stderr)
    return 1 if messages else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
