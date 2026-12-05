#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Checks that the functions guarding D11's trust boundary (P8) are called only from the callers that decide
what crosses it, one row of Guards each:

- cache::detail::parseObject, which reads an object's envelope without its MAC: only from verifyObject, after
  the MAC verifies, and acceptFromTrustedChannel, for bytes the embedder's verified channel delivered.
  parseObject's own overloads forward to each other, which is no new root.
- cache::detail::sealObject, which seals under a build given rather than this one's: only from the public
  sealObject overloads and the test helper testing::sealObjectWithBuild.
- cache::detail::verifyObject, which verifies with a custom identity decoder: only from the public
  verifyObject.
- cache::acceptFromTrustedChannel, public by design (D11; P9's verified channel calls it), which accepts an
  object without a MAC: only from the in-tree callers that are such a channel, each named with its reason.

A finding is a call whose innermost enclosing function is none of the guard's allowed callers, each a pair of
a file and a function, in a file none of its allowed files names. Comments, string and character literals are
blanked first, so that prose naming the function is no call. A function is recognised by the name before the
parameter list that precedes its body's opening brace. The detail seams are matched qualified
(detail::sealObject), so that the public overloads of the same name are no call of them.

Usage:
  check-parse-object-roots.py <source directory>...
Exit status: 0 clean, 1 findings (listed on stderr), 2 a usage error.
"""

import pathlib
import re
import sys

# Where the roots live.
EnvelopeFile = re.compile(r"(^|/)cache/Envelope\.cpp$")

# The files whose calls are no root for any guard, and why: tests and the engine-free link probe, which no
# shipped binary links.
TestFiles = (
    (re.compile(r"_test\.cpp$"), "tests exercise the seams directly"),
    (re.compile(r"(^|/)cache/testing/LinkProbe\.cpp$"), "the link probe references every cache symbol"),
)

# One row per guarded function: its name, the call it is recognised by, the functions that may call it, each
# in the file that holds it and with why, and the files whose calls are no root.
Guards = (
    {
        "name": "parseObject",
        "call": re.compile(r"\bparseObject\s*\("),
        "callers": (
            (EnvelopeFile, "verifyObject", "parses only after the MAC over the bytes verifies (D7)"),
            (EnvelopeFile, "acceptFromTrustedChannel",
             "the embedder's verified channel delivered the bytes (spec 14 rule 7, D11)"),
            (EnvelopeFile, "parseObject", "its own overloads forward to each other"),
        ),
        "files": TestFiles,
    },
    {
        "name": "detail::sealObject",
        "call": re.compile(r"\bdetail\s*::\s*sealObject\s*\("),
        "callers": (
            (EnvelopeFile, "sealObject", "the public overloads seal under this build's identity"),
            (re.compile(r"(^|/)cache/testing/SealWithBuild\.cpp$"), "sealObjectWithBuild",
             "the test helper seals another build's object, for tests only (isoline_cache_testing)"),
        ),
        "files": TestFiles,
    },
    {
        "name": "detail::verifyObject",
        "call": re.compile(r"\bdetail\s*::\s*verifyObject\s*\("),
        "callers": (
            (EnvelopeFile, "verifyObject", "the public verifyObject decodes with decodeIdentity()"),
        ),
        "files": TestFiles,
    },
    {
        "name": "acceptFromTrustedChannel",
        "call": re.compile(r"\bacceptFromTrustedChannel\s*\("),
        "callers": (
            (re.compile(r"(^|/)tests/spec/SpecRunner\.cpp$"), "loadAccepted",
             "the spec runner's trusted-channel mode, over objects its own process sealed"),
            (re.compile(r"(^|/)tests/fuzz/ObjectFuzzTargets\.cpp$"), "loadSpliced",
             "the object fuzzer, D11's adversary: hostile bytes into the structure checks, then a re-seal"),
            (re.compile(r"(^|/)tests/fuzz/ObjectFuzzTargets\.cpp$"), "mutateObjectInput",
             "the object fuzzer's mutator: only an input the structure checks accept is spliced"),
        ),
        "files": TestFiles,
    },
)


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


def callers(text, call):
    """@return (line, enclosing function or None) for every match of @p call in @p text, already blanked."""
    stack = []
    found = []
    events = sorted([(m.start(), "call") for m in call.finditer(text)]
                    + [(i, c) for i, c in enumerate(text) if c in "{}"])
    for position, kind in events:
        if kind == "{":
            stack.append(functionNameBefore(text, position))
        elif kind == "}":
            if stack:
                stack.pop()
        else:
            # A declaration or definition of the function itself is no call: a type, not an operand, precedes it.
            if isDeclaration(text, position):
                continue
            line = text.count("\n", 0, position) + 1
            names = [name for name in stack if name is not None]
            enclosing = names[-1] if names else None
            found.append((line, enclosing))
    return found


def guardFindings(guard, path, blanked):
    """@return The findings of @p guard in the file at @p path, whose text @p blanked is already blanked."""
    if any(pattern.search(path) for pattern, _ in guard["files"]):
        return []
    allowed = {name for pattern, name, _ in guard["callers"] if pattern.search(path)}
    names = ", ".join(sorted({name for _, name, _ in guard["callers"]}))
    return [f"{path}:{line}: {guard['name']} called from {enclosing or 'outside any function'}; only {names} "
            + "in the files Guards names may call it"
            for line, enclosing in callers(blanked, guard["call"]) if enclosing not in allowed]


def findings(path, source):
    """@return The findings of the file at @p path holding @p source, as messages."""
    guards = [guard for guard in Guards if guard["name"].split("::")[-1] in source]
    if not guards:
        return []
    blanked = blank(source)
    return [message for guard in guards for message in guardFindings(guard, path, blanked)]


def main(arguments):
    if not arguments:
        print(__doc__, file=sys.stderr)
        return 2
    roots = [pathlib.Path(argument) for argument in arguments]
    for root in roots:
        if not root.is_dir():
            print(f"error: {root} is no directory", file=sys.stderr)
            return 2
    messages = []
    for root in roots:
        # Paths are relative to the root's parent, so that each names its directory (src/..., tests/...).
        base = root.resolve().parent
        for path in sorted(root.rglob("*")):
            if path.suffix in {".cpp", ".hpp", ".h", ".cppm", ".ixx"} and path.is_file():
                relative = path.resolve().relative_to(base).as_posix()
                messages += findings(relative, path.read_text(encoding="utf-8", errors="replace"))
    for message in messages:
        print(message, file=sys.stderr)
    return 1 if messages else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
