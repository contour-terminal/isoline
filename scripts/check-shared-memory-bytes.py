#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Lists every caller of a memory's bytes as a span, and how each keeps clear of a shared memory (plan D5).

A shared memory's bytes are no span: other agents write them meanwhile, so a span would invite a data race.
`MemoryInstance::bytes()` therefore requires an unshared memory, and `HostContext::callerMemory()` refuses a
shared one; `MemoryInstance::unsharedBytes()` leaves that check to its caller. None is a type the checker can
see, so it counts every `.bytes()`, `->bytes()`, `.unsharedBytes()`, `->unsharedBytes()` and `callerMemory(` in the code (comments and literals left out) of src/isoline's sources, tests and `testing/`
directories left out, and matches each file's count against scripts/shared-memory-bytes-rows.txt:
    file (under src/isoline/) | count | how its calls keep clear of a shared memory
A file whose count differs from its row's, or that has calls and no row, fails, naming the file; so does a
row whose file has none. A new call is thus listed, with its reason, before it lands.

Usage: python3 -I scripts/check-shared-memory-bytes.py [--root <repository>]
"""

import argparse
import pathlib
import re
import sys

SOURCES = pathlib.PurePosixPath("src/isoline")
ROWS = pathlib.PurePosixPath("scripts/shared-memory-bytes-rows.txt")
SUFFIXES = (".cpp", ".hpp", ".inc", ".def")
CALL = re.compile(r"(?:\.|->)(?:unsharedB|b)ytes\(\)|\bcallerMemory\(")
COMMENT_OR_LITERAL = re.compile(
    r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'', re.DOTALL
)


def code_of(text: str) -> str:
    """The text with comments and literals blanked."""
    return COMMENT_OR_LITERAL.sub(" ", text)


def counts(root: pathlib.Path) -> dict[str, int]:
    """Each source file's calls, by its path under src/isoline/."""
    found: dict[str, int] = {}
    base = root / SOURCES
    for path in sorted(base.rglob("*")):
        relative = path.relative_to(base).as_posix()
        if path.suffix not in SUFFIXES or path.name.endswith("_test.cpp") or "/testing/" in "/" + relative:
            continue
        count = len(CALL.findall(code_of(path.read_text(encoding="utf-8"))))
        if count:
            found[relative] = count
    return found


def read_rows(root: pathlib.Path) -> tuple[dict[str, int], list[str]]:
    """The rows by file, and the problems reading them."""
    rows: dict[str, int] = {}
    problems: list[str] = []
    for number, line in enumerate((root / ROWS).read_text(encoding="utf-8").splitlines(), start=1):
        if not line.strip() or line.startswith("#"):
            continue
        fields = [field.strip() for field in line.split("|")]
        if len(fields) != 3 or not fields[1].isdigit() or not fields[2]:
            problems.append(f"{ROWS}:{number}: not a row: `file | count | reason`")
            continue
        if fields[0] in rows:
            problems.append(f"{ROWS}:{number}: a second row for {fields[0]}")
            continue
        rows[fields[0]] = int(fields[1])
    return rows, problems


def check(root: pathlib.Path) -> list[str]:
    """Every finding of the tree at @p root."""
    rows, problems = read_rows(root)
    found = counts(root)
    for file in sorted(set(rows) | set(found)):
        listed = rows.get(file, 0)
        actual = found.get(file, 0)
        if listed != actual:
            problems.append(
                f"{SOURCES}/{file}: {actual} calls of a memory's bytes, {listed} listed in {ROWS}: list each "
                "with how it keeps clear of a shared memory (MemoryInstance::shared(), plan D5)"
            )
    return problems


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--root", type=pathlib.Path, default=pathlib.Path(__file__).resolve().parent.parent)
    arguments = parser.parse_args()
    if not (arguments.root / ROWS).is_file():
        print(f"error: {ROWS} is missing", file=sys.stderr)
        return 2
    problems = check(arguments.root)
    for problem in problems:
        print(problem)
    if problems:
        return 1
    print(f"shared-memory-bytes: {sum(counts(arguments.root).values())} calls listed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
