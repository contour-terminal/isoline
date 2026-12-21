#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Prints, as a `text` code block, the message a CMake file gives: the generator of a generated block that quotes it
(scripts/generated-blocks.txt), so that a page shows a refusal in the words the code prints, and cannot drift from them.

The message is the one message() call whose first string literal starts with PREFIX: its adjacent string literals
joined, up to the first variable reference (`${`), which a page cannot know, without the separator before it.

Usage: quote-cmake-message.py [--indent <n>] <file> <prefix>
Exit 0: printed; 1: no such message, or more than one.
"""

import argparse
import pathlib
import re
import sys

## A message() call: what lies between its parentheses, string literals and all, up to the closing one.
MESSAGE = re.compile(r"\bmessage\s*\((?P<arguments>(?:\"(?:[^\"\\]|\\.)*\"|[^()\"])*)\)", re.DOTALL)

## A quoted argument of CMake.
LITERAL = re.compile(r"\"((?:[^\"\\]|\\.)*)\"")


def messagesOf(text, prefix):
    """The texts of the message() calls of the CMake @p text whose first literal starts with @p prefix."""
    found = []
    for call in MESSAGE.finditer(text):
        literals = [re.sub(r"\\(.)", r"\1", literal) for literal in LITERAL.findall(call.group("arguments"))]
        if literals and literals[0].startswith(prefix):
            joined = "".join(literals).split("${", 1)[0]
            found.append(joined.rstrip(": "))
    return found


def block(message, indent):
    """The `text` code block of @p message, each line indented by @p indent spaces."""
    margin = " " * indent
    return "\n".join([f"{margin}```text", f"{margin}{message}", f"{margin}```"])


def main(arguments):
    """Prints the block, or says why there is none."""
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--indent", type=int, default=0)
    parser.add_argument("file", type=pathlib.Path)
    parser.add_argument("prefix")
    options = parser.parse_args(arguments)
    found = messagesOf(options.file.read_text(encoding="utf-8"), options.prefix)
    if len(found) != 1:
        print(f"quote-cmake-message: {options.file} has {len(found)} messages starting '{options.prefix}', not one",
              file=sys.stderr)
        return 1
    print(block(found[0], options.indent))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
