#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Holds the website's pages (website/*.md) to having no code of their own.

Every fenced block includes its text from a file that is built or run (a `--8<--` line), and holds nothing else, so
that what a reader copies cannot drift from what works. A block that can't be checked says why on the line above it:
`<!-- not checked: <reason> -->`. Every region and transcript of examples/website/ is shown by some page, too: one
no page shows is a leftover.

Usage: check-site-pages.py [<repository>]
Exit 0: the pages hold; 1: each finding is printed as <file>:<line>: <what>.
"""

import pathlib
import re
import sys

FENCE = re.compile(r"^\s*(`{3,}|~{3,})(.*)$")
INCLUDE = re.compile(r'^\s*--8<-- "([^"]+)"\s*$')
EXEMPT = re.compile(r"^\s*<!-- not checked: \S.* -->\s*$")
REGION = re.compile(r"--8<-- \[start:([\w-]+)\]")
EXAMPLES = "examples/website"


def findingsOf(name, text):
    """The findings of the page @p text, called @p name, and what it includes."""
    findings, included = [], set()
    fence, exempt, includes, previous = None, False, 0, ""
    for number, line in enumerate(text.splitlines(), 1):
        match = FENCE.match(line)
        if fence is None:
            if match:
                fence, opened, includes = match.group(1), number, 0
                exempt = bool(EXEMPT.match(previous))
        elif match and match.group(1).startswith(fence) and not match.group(2).strip():
            if not exempt and includes == 0:
                findings.append(f"{name}:{opened}: a code block that includes no checked file")
            fence = None
        elif include := INCLUDE.match(line):
            includes += 1
            included.add(include.group(1))
        elif not exempt:
            findings.append(f"{name}:{number}: code typed into the page; include it from {EXAMPLES}/ instead")
        previous = line
    if fence is not None:
        findings.append(f"{name}:{opened}: a code block that never ends")
    return findings, included


def shownBy(root):
    """Every region, transcript and expected output of the examples, as a page includes it."""
    names = set()
    for path in sorted((root / EXAMPLES).rglob("*")):
        if not path.is_file() or "fixtures" in path.parts:
            continue
        name = path.relative_to(root).as_posix()
        if path.suffix == ".console":
            names.add(name)
        names |= {f"{name}:{region}" for region in REGION.findall(path.read_text(encoding="utf-8"))}
    return names


def main(arguments):
    """Checks the repository named, else the one this script is in."""
    root = pathlib.Path(arguments[0]) if arguments else pathlib.Path(__file__).resolve().parent.parent
    pages = sorted((root / "website").rglob("*.md"))
    findings, included = [], set()
    for page in pages:
        found, uses = findingsOf(page.relative_to(root).as_posix(), page.read_text(encoding="utf-8"))
        findings += found
        included |= uses
    findings += [f"{name.partition(':')[0]}: no page shows {name}" for name in sorted(shownBy(root) - included)]
    if not pages:
        findings.append("website/: no page to check")
    for finding in findings:
        print(finding, file=sys.stderr)
    return 1 if findings else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
