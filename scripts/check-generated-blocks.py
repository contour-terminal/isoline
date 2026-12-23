#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Holds the generated blocks of the documentation to their registry, scripts/generated-blocks.txt.

Each row is `<block> <page> <owner> <generator>`. The page must hold the block's markers, `<!-- <block>:begin -->`
and `<!-- <block>:end -->`, once each and in that order, so that a block an owner checks cannot silently vanish from
its page. Where the generator is a command rather than `-`, it is run from the repository's root ({bin} names
--bin-dir, and --emulator, if given, is put before a {bin} program), and what it prints must be the text between the
markers; --update writes it there instead.

Usage: check-generated-blocks.py [--rows <file>] [--root <repository>] [--bin-dir <dir>] [--emulator <command>]
                                 [--update]
Exit 0: every block holds; 1: each finding is printed as <page>:<line>: <rule>: <what>; 2: a row or command is broken.
"""

import argparse
import dataclasses
import pathlib
import shlex
import subprocess
import sys

## Every finding, and what it means.
RULES = {
    "owned-block-missing": "the page has no marker of a block the registry names",
    "block-markers-broken": "a block's markers are doubled, or its end comes before its begin",
    "block-stale": "a block differs from what its generator prints",
    "page-missing": "the registry names a page that does not exist",
}

## The columns of a row, in order.
COLUMNS = ("block", "page", "owner", "generator")


@dataclasses.dataclass
class Row:
    """One generated block: its name, its page, the CTest that owns it, and its generator (None for `-`)."""

    block: str
    page: str
    owner: str
    generator: list
    line: int


class RowError(Exception):
    """A row that cannot be read: exit status 2."""


def readRows(text, name="generated-blocks.txt"):
    """The rows of the registry @p text."""
    rows = []
    for number, line in enumerate(text.splitlines(), 1):
        if not line.strip() or line.lstrip().startswith("#"):
            continue
        fields = line.split(None, len(COLUMNS) - 1)
        if len(fields) != len(COLUMNS):
            raise RowError(f"{name}:{number}: expected the columns {' '.join(COLUMNS)}, got '{line}'")
        block, page, owner, generator = fields
        rows.append(Row(block, page, owner, None if generator.strip() == "-" else shlex.split(generator), number))
    return rows


def markers(lines, block):
    """The indices of @p block's begin and end markers in @p lines: (begins, ends)."""
    begin, end = f"<!-- {block}:begin -->", f"<!-- {block}:end -->"
    return ([index for index, line in enumerate(lines) if line.strip() == begin],
            [index for index, line in enumerate(lines) if line.strip() == end])


def generate(row, binDirectory, emulator, root):
    """What @p row's generator prints."""
    command = [part.replace("{bin}", str(binDirectory or "")) for part in row.generator]
    if "{bin}" in row.generator[0]:
        # A build for Windows names the program with .exe, which an emulator need not add.
        if not pathlib.Path(command[0]).is_file() and pathlib.Path(command[0] + ".exe").is_file():
            command[0] += ".exe"
        if emulator:
            command = shlex.split(emulator) + command
    try:
        completed = subprocess.run(command, cwd=root, capture_output=True, text=True, check=False, timeout=120)
    except (OSError, subprocess.TimeoutExpired) as error:
        raise RowError(f"{row.block}: cannot run its generator: {error}") from error
    if completed.returncode != 0:
        raise RowError(f"{row.block}: its generator exited with {completed.returncode}:\n{completed.stderr}")
    return completed.stdout.splitlines()


def checkRow(row, root, binDirectory=None, emulator=None, update=False):
    """The findings of @p row in the repository @p root; with @p update, a stale block is rewritten instead."""
    page = root / row.page
    if not page.is_file():
        return [f"{row.page}:1: page-missing: the registry's block {row.block} (line {row.line}) has no page"]
    lines = page.read_text(encoding="utf-8").splitlines()
    begins, ends = markers(lines, row.block)
    if not begins or not ends:
        return [f"{row.page}:1: owned-block-missing: no <!-- {row.block}:begin/end --> (owner {row.owner})"]
    if len(begins) != 1 or len(ends) != 1 or ends[0] < begins[0]:
        return [f"{row.page}:{begins[0] + 1}: block-markers-broken: {row.block} needs one begin, then one end"]
    if row.generator is None:
        return []
    expected = generate(row, binDirectory, emulator, root)
    if lines[begins[0] + 1:ends[0]] == expected:
        return []
    if update:
        page.write_text("\n".join(lines[:begins[0] + 1] + expected + lines[ends[0]:]) + "\n", encoding="utf-8")
        return []
    return [f"{row.page}:{begins[0] + 1}: block-stale: {row.block} is not what `{shlex.join(row.generator)}` prints;"
            " run check-generated-blocks.py --update"]


def main(arguments):
    """Checks every row of the registry."""
    root = pathlib.Path(__file__).resolve().parent.parent
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--rows", type=pathlib.Path, default=root / "scripts" / "generated-blocks.txt")
    parser.add_argument("--root", type=pathlib.Path, default=root)
    parser.add_argument("--bin-dir", type=pathlib.Path)
    parser.add_argument("--emulator")
    parser.add_argument("--update", action="store_true")
    options = parser.parse_args(arguments)
    try:
        rows = readRows(options.rows.read_text(encoding="utf-8"), options.rows.name)
        findings = [item for row in rows
                    for item in checkRow(row, options.root, options.bin_dir, options.emulator, options.update)]
    except RowError as error:
        print(f"check-generated-blocks: {error}", file=sys.stderr)
        return 2
    for item in findings:
        print(item, file=sys.stderr)
    return 1 if findings else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
