#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Checks that nothing thread-affine is live across a fiber switch (P12 D7, AGENT.md).

A fiber may resume on another OS thread, and the compiler may cache a thread-local address across any call,
an opaque one included (it treats the thread pointer as invariant within a function). So:

- THREAD_LOCAL: no `thread_local` in the library's sources (src/isoline/), whose code a fiber may reach. Tests
  (`*_test.cpp`) and test helpers (any `testing/` directory) are exempt.
- The switch sites. A switch is a call of one of SWITCH_CALLS: the assembly's entries, swapcontext, setcontext and
  SwitchToFiber, IFiberSwitcher's members,
  and Fiber's suspend() and resume(), so that code which suspends or resumes a fiber (the tasks of P12) is held to
  the same rules as the fiber's own sites. A coroutine handle's resume() is caught too, rightly: a coroutine may
  continue on another thread as well. Each lies in the body of a function whose
  definition carries ISOLINE_FIBER_SWITCH_SITE (the front end's noinline attribute, src/isoline/fiber/
  CMakeLists.txt), so that no caller's thread-affine state is live across it; and every such function is a row
  of SWITCH_SITES, so that the set stays small and reviewed. In such a body, no `errno` is read after the first
  switch (glibc declares __errno_location const, so the compiler may reuse the thread's errno address), and no
  JitWriteScope is alive at all (macOS's per-thread MAP_JIT toggle).

Comments, string and character literals (raw strings included) are never code. Every finding prints as
`<path>:<line>: <rule>: <message>` and fails the check (exit status 1).

Usage: python3 -I scripts/check-thread-local.py [--root <repository>]
"""

import argparse
import dataclasses
import pathlib
import re
import sys

SOURCES = pathlib.PurePosixPath("src/isoline")
SUFFIXES = (".cpp", ".hpp", ".h", ".ipp", ".inc", ".cppm", ".in")
EXEMPT = (re.compile(r"_test\.cpp$"), re.compile(r"(^|/)testing/"))

# The calls that switch a fiber: the assembly's entries, the C library's and the OS's switches the UContext and
# WindowsFiber backends call, IFiberSwitcher's members, and Fiber's suspend() and resume().
SWITCH_CALLS = re.compile(
    r"(?:->|\.)\s*(?:switchIn|switchOut|suspend|resume)\s*\("
    r"|\b(?:isolineFiberSwitch|isolineFiberStart|swapcontext|setcontext|SwitchToFiber)\s*\(")

# The attribute that marks a switch site's definition.
SWITCH_SITE_MARK = "ISOLINE_FIBER_SWITCH_SITE"

# The switch sites, by file under src/isoline/: the functions whose definitions carry the mark. A new one is a
# row here, which review sees.
SWITCH_SITES = {
    "api/Store.cpp": {"resumeFiber"},
    "c/detail/SynchronousDrive.cpp": {"runOne", "startTask"},
    "c/Wasi.cpp": {"runParked"},
    "wasi/BlockingExecutor.cpp": {"runInline"},
    "component/runtime/AsyncBuiltins.cpp": {"threadSwitch"},
    "component/runtime/Calls.cpp": {"liftCall", "requestCancellation"},
    "component/runtime/Scheduler.cpp": {"resumeWith"},
    "component/runtime/Threads.cpp": {"block"},
    "fiber/Fiber.cpp": {"switchIntoFiber", "switchOutOfFiber", "switchOutForGood"},
    "fiber/SwitchFiber.cpp": {"switchIn", "switchOut", "isolineFiberMain"},
    "fiber/FiberUContext.cpp": {"switchIn", "switchOut"},
    "fiber/FiberWindows.cpp": {"switchIn", "switchOut", "fiberProc"},
}

# What a switch site's body must not hold: (rule, pattern, where, message); where is "after" (after the first
# switch) or "anywhere".
BODY_RULES = (
    ("errno-after-switch", re.compile(r"\berrno\b"), "after",
     "errno is read after a fiber switch: the thread's errno address may be the one before it"),
    ("jit-write-scope-across-switch", re.compile(r"\bJitWriteScope\b"), "anywhere",
     "a JitWriteScope in a switch site: macOS's MAP_JIT toggle is the thread's, not the fiber's"),
    ("thread-local-in-switch-site", re.compile(r"\bthread_local\b"), "anywhere",
     "thread_local in a switch site"),
)

THREAD_LOCAL = re.compile(r"\bthread_local\b")

# A comment, or a string or character literal (raw strings first); matched together so that a `//` inside a
# literal is not taken for a comment.
LEXEMES = re.compile(
    r'R"(?P<delimiter>[^()\\\s"]{0,16})\((?:.|\n)*?\)(?P=delimiter)"'
    r"|//[^\n]*"
    r"|/\*(?:.|\n)*?\*/"
    r'|"(?:\\.|[^"\\\n])*"'
    r"|'(?:\\.|[^'\\\n])*'")


@dataclasses.dataclass(frozen=True)
class Finding:
    """One finding: where, which rule, and why."""

    path: str
    line: int
    rule: str
    message: str

    def __str__(self):
        return f"{self.path}:{self.line}: {self.rule}: {self.message}"


def blankNonCode(text):
    """@p text with its comments and literals' contents replaced by spaces, its line breaks kept."""

    def blank(match):
        return re.sub(r"[^\n]", " ", match.group(0))

    return LEXEMES.sub(blank, text)


def lineOf(text, offset):
    """The 1-based line of @p offset in @p text."""
    return text.count("\n", 0, offset) + 1


def matchingBrace(code, opening):
    """The offset of the brace closing the one at @p opening, or len(code) when there is none."""
    depth = 0
    for index in range(opening, len(code)):
        if code[index] == "{":
            depth += 1
        elif code[index] == "}":
            depth -= 1
            if depth == 0:
                return index
    return len(code)


def isDeclaration(code, offset):
    """Whether the name at @p offset is declared there rather than called: a return type stands before it."""
    return re.search(r"\bvoid\s*$", code[max(0, offset - 64):offset]) is not None


@dataclasses.dataclass(frozen=True)
class SwitchSite:
    """A function marked as a switch site: its name, where its definition starts, and its body's span."""

    name: str
    start: int
    bodyBegin: int
    bodyEnd: int


SITE_DEFINITION = re.compile(
    re.escape(SWITCH_SITE_MARK) + r"\b[^;{(]*?\b(?:\w+::)*(?P<name>\w+)\s*\([^;{]*?\{")


def switchSitesOf(code):
    """The functions of @p code whose definitions carry the switch-site mark."""
    sites = []
    for match in SITE_DEFINITION.finditer(code):
        opening = match.end() - 1
        sites.append(SwitchSite(match.group("name"), match.start(), opening, matchingBrace(code, opening)))
    return sites


def checkFile(relative, text):
    """The findings of one source file, @p relative its path under src/isoline/."""
    findings = []
    path = f"{SOURCES}/{relative}"
    code = blankNonCode(text)
    if any(pattern.search(relative) for pattern in EXEMPT):
        return findings
    for match in THREAD_LOCAL.finditer(code):
        findings.append(Finding(path, lineOf(code, match.start()), "thread-local",
                                "thread_local in code a fiber may reach: a fiber may resume on another thread"))
    sites = switchSitesOf(code)
    allowed = SWITCH_SITES.get(relative, set())
    for site in sites:
        if site.name not in allowed:
            findings.append(Finding(path, lineOf(code, site.start), "unlisted-switch-site",
                                    f"{site.name} is marked {SWITCH_SITE_MARK} but is no row of SWITCH_SITES"))
    for name in sorted(allowed - {site.name for site in sites}):
        findings.append(Finding(path, 1, "missing-switch-site",
                                f"SWITCH_SITES lists {name}, which the file does not define with {SWITCH_SITE_MARK}"))
    for match in SWITCH_CALLS.finditer(code):
        if isDeclaration(code, match.start()):
            continue
        if not any(site.bodyBegin < match.start() < site.bodyEnd for site in sites):
            findings.append(Finding(path, lineOf(code, match.start()), "unmarked-switch",
                                    f"a fiber switch outside a function marked {SWITCH_SITE_MARK}"))
    for site in sites:
        body = code[site.bodyBegin:site.bodyEnd]
        firstSwitch = SWITCH_CALLS.search(body)
        for rule, pattern, where, message in BODY_RULES:
            begin = 0
            if where == "after":
                if firstSwitch is None:
                    continue
                begin = firstSwitch.end()
            for hit in pattern.finditer(body, begin):
                findings.append(Finding(path, lineOf(code, site.bodyBegin + hit.start()), rule, message))
    return findings


def check(root):
    """Every finding under @p root's src/isoline/."""
    findings = []
    sources = pathlib.Path(root) / SOURCES
    for file in sorted(sources.rglob("*")):
        if not file.is_file() or not file.name.endswith(SUFFIXES):
            continue
        relative = file.relative_to(sources).as_posix()
        findings.extend(checkFile(relative, file.read_text(encoding="utf-8", errors="replace")))
    for relative in sorted(SWITCH_SITES):
        if not (sources / relative).is_file():
            findings.append(Finding(f"{SOURCES}/{relative}", 1, "missing-switch-site",
                                    "SWITCH_SITES names a file that does not exist"))
    return findings


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--root", default=pathlib.Path(__file__).resolve().parent.parent,
                        help="the repository (default: this script's)")
    arguments = parser.parse_args(argv)
    findings = check(arguments.root)
    for finding in findings:
        print(finding)
    if findings:
        return 1
    print(f"check-thread-local: no thread_local in {SOURCES}, "
          f"{sum(len(names) for names in SWITCH_SITES.values())} switch sites clean")
    return 0


if __name__ == "__main__":
    sys.exit(main())
