#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Holds #528's two lists of selection rows to scripts/lowering-data-lists.txt, which may only shrink.

Lowering as data (#528, docs/design/528-lowering-as-data.md) converts every row of both targets' Selection.def to
the step form, and gives every row a meaning. Two lists say how far that has come:

  [emitter]  rows that still name an emitter written in C++: anything but steps(), nothing() and the step data a
             target already had (x86-64's vectorSequence, vexSequence, evexSequence and vectorChoice; arm64's
             sequence).
  [meaning]  rows whose root operation has no row in intermediate/OperationMeanings.def.

The lists file must name exactly the rows the tables compute, so that a converted row is taken off it in the same
change, and a row that joins a list (a new special(), a new operation without a meaning) is refused. With --base,
the file is also compared with an older copy of itself (CI's master's): a line it has that the base has not is
refused, so the lists only shrink.

Usage:
  check-lowering-data.py [--root <dir>] [--base <older lists file>]
  check-lowering-data.py [--root <dir>] --write      (writes the lists the tables compute; for its first version)
"""

import argparse
import pathlib
import re
import sys

LISTS = pathlib.Path("scripts/lowering-data-lists.txt")
MEANINGS = pathlib.Path("src/isoline/compiler/intermediate/OperationMeanings.def")

# Per target: its table, the macro of a row, and the emitters that are data already.
TARGETS = {
    "x86_64": (pathlib.Path("src/isoline/compiler/x86_64/Selection.def"), "ISOLINE_SELECTION",
               {"steps", "nothing", "vectorSequence", "vexSequence", "evexSequence", "vectorChoice"}),
    "arm64": (pathlib.Path("src/isoline/compiler/arm64/Selection.def"), "ISOLINE_ARM64_SELECTION",
              {"steps", "nothing", "sequence"}),
}

SECTIONS = ("emitter", "meaning")

HEADER = """\
# #528's two lists (scripts/check-lowering-data.py): the selection rows that still name an emitter written in C++,
# and the rows whose operation has no meaning. Each line is <target>:<row>. A row leaves a list in the change that
# converts it, and no row joins one: the lists only shrink, and #528 is done when both are empty.
"""


def splitArguments(text):
    """The top-level comma-separated arguments of a macro call's text (without its outer parentheses)."""
    arguments, depth, current = [], 0, []
    for character in text:
        if character == "," and depth == 0:
            arguments.append("".join(current).strip())
            current = []
            continue
        depth += {"(": 1, ")": -1}.get(character, 0)
        current.append(character)
    arguments.append("".join(current).strip())
    return arguments


def rowsOf(text, macro):
    """Each row of a Selection.def text: (name, root operation, emitter builder)."""
    rows = []
    prefix = macro + "("
    for line in text.splitlines():
        stripped = line.strip()
        if not stripped.startswith(prefix):
            continue
        inner = stripped[len(prefix):stripped.rindex(")")]
        arguments = splitArguments(inner)
        if len(arguments) != 6:
            raise SystemExit(f"{macro}: expected 6 arguments, got {len(arguments)}: {stripped}")
        emitter = re.match(r"([A-Za-z_][A-Za-z0-9_]*)", arguments[5])
        rows.append((arguments[0], arguments[1], emitter.group(1) if emitter else arguments[5]))
    return rows


def meaningsOf(text):
    """The operations OperationMeanings.def gives a meaning: every row macro, ISOLINE_[<KIND>_]OPERATION_MEANING, names
    its operation first."""
    return set(re.findall(r"^\s*ISOLINE_(?:[A-Z]+_)*OPERATION_MEANING\(\s*([A-Za-z0-9_]+)", text, re.MULTILINE))


def computeLists(root):
    """The two lists the tables under @p root compute: {section: set of '<target>:<row>'}."""
    meanings = meaningsOf((root / MEANINGS).read_text(encoding="utf-8")) if (root / MEANINGS).exists() else set()
    lists = {section: set() for section in SECTIONS}
    for target, (table, macro, data) in TARGETS.items():
        for name, operation, emitter in rowsOf((root / table).read_text(encoding="utf-8"), macro):
            if emitter not in data:
                lists["emitter"].add(f"{target}:{name}")
            if operation not in meanings:
                lists["meaning"].add(f"{target}:{name}")
    return lists


def readLists(text):
    """The sections of a lists file: {section: set of lines}."""
    lists = {section: set() for section in SECTIONS}
    section = None
    for number, line in enumerate(text.splitlines(), start=1):
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        heading = re.fullmatch(r"\[([a-z]+)\]", line)
        if heading:
            if heading.group(1) not in lists:
                raise SystemExit(f"{LISTS}:{number}: unknown section [{heading.group(1)}]")
            section = heading.group(1)
            continue
        if section is None:
            raise SystemExit(f"{LISTS}:{number}: '{line}' before any section")
        lists[section].add(line)
    return lists


def textOf(lists):
    """A lists file holding @p lists."""
    parts = [HEADER]
    for section in SECTIONS:
        parts.append(f"\n[{section}]\n")
        parts.extend(f"{entry}\n" for entry in sorted(lists[section]))
    return "".join(parts)


def problemsOf(computed, recorded, base=None):
    """What is wrong with @p recorded against @p computed (and, given, against the older @p base)."""
    problems = []
    for section in SECTIONS:
        for entry in sorted(computed[section] - recorded[section]):
            problems.append(f"[{section}] {entry} joins the list: convert it, or give its operation a meaning; "
                            "the lists only shrink")
        for entry in sorted(recorded[section] - computed[section]):
            problems.append(f"[{section}] {entry} has left the list: remove its line from {LISTS}")
        if base is not None:
            for entry in sorted(recorded[section] - base[section]):
                problems.append(f"[{section}] {entry} is new against the base: the lists only shrink")
    return problems


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--root", default=".", help="the source tree")
    parser.add_argument("--base", help="an older lists file the lists may not grow past")
    parser.add_argument("--write", action="store_true", help="write the lists the tables compute")
    arguments = parser.parse_args(argv)
    root = pathlib.Path(arguments.root)
    computed = computeLists(root)
    if arguments.write:
        (root / LISTS).parent.mkdir(parents=True, exist_ok=True)
        (root / LISTS).write_text(textOf(computed), encoding="utf-8")
        return 0
    recorded = readLists((root / LISTS).read_text(encoding="utf-8"))
    base = readLists(pathlib.Path(arguments.base).read_text(encoding="utf-8")) if arguments.base else None
    problems = problemsOf(computed, recorded, base)
    for problem in problems:
        print(problem, file=sys.stderr)
    if problems:
        return 1
    print(f"lowering data: {len(recorded['emitter'])} rows name a C++ emitter, "
          f"{len(recorded['meaning'])} rows have no meaning")
    return 0


if __name__ == "__main__":
    sys.exit(main())
