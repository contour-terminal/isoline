#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Decides whether a change affects Windows, and so must pass the local Windows gate (scripts/windows-gate.sh)
before it merges (CONTRIBUTING.md, "Merge flow"). Windows MSVC is no required check since 2026-12-10: CI runs it
only through the `windows` job group (docs/ci.md), so this is the check that a change touching Windows was built
and tested with Microsoft's compiler before it landed.

A change is affected when any rule below matches, and the script names every rule that did:
  paths     a changed file's path: the windows group's path rules (scripts/ci-plan.py, one truth for both), and
            PATH_RULES, the files every build reads (the CMake build, the presets, vendor/core-cpp's Windows
            backends, the C API's headers and export lists).
  content   an added or removed line of a C, C++ or CMake file (CONTENT_RULES): the Windows and MSVC macros, Windows
            headers, MSVC's keywords, pragmas and flags; GCC and Clang extensions and POSIX interfaces that MSVC
            and Windows lack; and the constructs this repository's history shows MSVC alone refusing.
  workflow  a hunk of a workflow or action (WORKFLOW_PATHS) whose lines, context included, name Windows or MSVC. The
            gate builds the tree and runs no workflow, so a change of that alone asks for the `ci:windows` label
            instead (LABEL_ONLY), which runs the Windows jobs of the change itself.
  broad     a change of BROAD_CHANGE_LINES or more added and removed lines of C++ outside the tests: past it, a
            change is assumed to hold a break no rule names (shadowing, an iterator taken for a pointer).
Each rule's comment gives the evidence for it: the commits that fixed what MSVC or Windows alone found.

Usage: python3 -I scripts/windows-affected.py [<base>..<head> | <base>...<head>]
       the change from the merge base of <base> and <head> to <head> (both forms mean that); default
       origin/master...HEAD. Exit 0: Windows is affected, run the gate; 1: it is not (or only a workflow is, which
       asks for the ci:windows label); 2: the change could not be read. Prints the matching rules, one line each.
"""

import fnmatch
import importlib.util
import pathlib
import re
import subprocess
import sys
from typing import NamedTuple

SCRIPTS = pathlib.Path(__file__).resolve().parent

AFFECTED, NOT_AFFECTED, UNREADABLE = 0, 1, 2
# The verdict of a change whose only match is a workflow's: not the gate's to check (its exit status is
# NOT_AFFECTED), but the ci:windows label's.
LABEL_ONLY = "label"
WINDOWS_LABEL = "ci:windows"
DEFAULT_RANGE = "origin/master...HEAD"


def windowsGroupPaths():
    """The windows job group's path rules, from scripts/ci-plan.py: a file CI's path rules send to Windows is one
    the local gate checks too."""
    spec = importlib.util.spec_from_file_location("ci_plan", SCRIPTS / "ci-plan.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return next(group.paths for group in module.GROUPS if group.name == "windows")


class PathRule(NamedTuple):
    """A changed file matching `pattern` (fnmatch, `*` matching `/` too, as ci-plan.py's) affects Windows."""

    pattern: str
    reason: str


PATH_RULES = (
    *(PathRule(pattern, "a Windows or MSVC file (the windows CI group's path rule)") for pattern in windowsGroupPaths()),
    # The build every platform reads: 0c33cab67 (top-level CMakeLists.txt, cmake/) broke MSVC's build identity,
    # fixed in 995a3d132, and 6f660d545 a Windows test through cmake/ alone. A module's CMakeLists.txt is no rule:
    # 47 of the 79 pull requests merged 2026-11-20 to 2026-12-10 changed one, and of the 30 commits that introduced
    # an MSVC-only break none was flagged by it alone; its MSVC lines are the content rules' (docs/windows-gate.md).
    PathRule("CMakeLists.txt", "the top-level CMake build"),
    PathRule("cmake/*", "the CMake build's modules and toolchains"),
    PathRule("CMakePresets.json", "the presets, msvc-debug and msvc-wine-debug among them"),
    # core-cpp carries Windows backends (fs/windows, http/windows, WindowsRandom.cpp, ValueBarrierMsvc.cpp, an I/O
    # completion port loop) beside its POSIX ones: a re-vendoring changes both at once.
    PathRule("vendor/core-cpp/*", "vendor/core-cpp, which carries Windows backends"),
    # The C API: its headers compile under cl /W4 too (cmake/IsolinePedantic.cmake), and Windows exports through
    # __declspec where ELF and Mach-O read the version script (isoline_c.map) and the symbol list.
    PathRule("src/isoline/c/*.h", "a C API header, which compiles under cl /W4 and exports through __declspec"),
    PathRule("src/isoline/c/isoline_c.map", "the C API's export list"),
    PathRule("src/isoline/c/exported-symbols.txt", "the C API's export list"),
    PathRule("cmake/IsolineCExports.cmake", "the C API's export rules"),
)

# The files whose lines the content rules read: C, C++, assembly and CMake.
CONTENT_SUFFIXES = (".c", ".cc", ".cpp", ".cxx", ".h", ".hpp", ".hxx", ".inl", ".ipp", ".cppm", ".ixx", ".def",
                    ".asm", ".S", ".cmake", ".in")
CONTENT_NAMES = ("CMakeLists.txt",)


class ContentRule(NamedTuple):
    """An added or removed line of a content file matching `pattern` affects Windows."""

    name: str
    pattern: re.Pattern
    reason: str


def rule(name, pattern, reason, flags=0):
    return ContentRule(name, re.compile(pattern, flags), reason)


CONTENT_RULES = (
    # The platform itself.
    rule("windows-macro", r"\b(_WIN32|_WIN64|WIN32|__MINGW\w*|__CYGWIN__)\b", "a Windows platform macro"),
    rule("msvc-macro", r"\b(_MSC_VER|_MSC_FULL_VER|_MSVC_LANG|_MSVC_STL_\w+|_ITERATOR_DEBUG_LEVEL|_CRT_\w+|MSVC\w*)\b",
         "an MSVC macro or CMake's MSVC variable"),
    rule("msvc-architecture", r"\b_M_(X64|AMD64|ARM64|ARM64EC|IX86|ARM)\b", "an MSVC architecture macro"),
    rule("windows-header",
         r"#\s*include\s*[<\"](windows|winternl|winnt|winbase|winsock2|ws2tcpip|intrin|ntstatus|processthreadsapi|"
         r"memoryapi|psapi|dbghelp|bcrypt|shlobj|io|direct|malloc|excpt)\.h[>\"]",
         "a Windows or MSVC header", re.I),
    rule("windows-defines", r"\b(NOMINMAX|WIN32_LEAN_AND_MEAN)\b", "a Windows header's switch"),
    # The x86 SIMD kernels: MSVC compiles them without GCC's and Clang's target attributes, and the EVEX bodies have
    # MASM twins only the Windows build assembles (93b56616f).
    rule("x86-intrinsics", r"#\s*include\s*<\w*intrin\.h>|\b_mm(256|512)?_\w+\s*\(",
         "x86 intrinsics, which MSVC compiles without target attributes"),
    rule("msvc-keyword", r"\b(__declspec|__cdecl|__stdcall|__vectorcall|__fastcall|__forceinline|__assume|__restrict|"
         r"__int64|__ptr64|__pragma)\b", "an MSVC keyword"),
    rule("msvc-pragma", r"#\s*pragma\s+(warning|comment|section|intrinsic|function|optimize|pack|push_macro|"
         r"pop_macro|detect_mismatch|code_seg|data_seg|init_seg|runtime_checks)\b", "an MSVC pragma"),
    rule("seh", r"\b(__try|__except|__finally|__leave)\b|EXCEPTION_\w+|RtlAddFunctionTable|AddVectoredExceptionHandler",
         "structured exception handling"),
    rule("msvc-flag", r"(^|[\s\"'(;])/(W[0-4]|WX-?|w[0-9]{5}|wd[0-9]{4}|EH[asc]+|GS-?|guard:[\w,]+|CETCOMPAT|Z[7il]|"
         r"O[12bdgistxy][\d-]*|M[DT]d?|permissive-?|Zc:[\w-]+|std:[\w+]+|bigobj|utf-8|arch:\w+|"
         r"experimental:[\w-]+|fp:\w+|clang:\S+)(?=$|[\s\"');,])",
         "an MSVC or clang-cl command-line flag"),
    rule("windows-toolchain", r"\b(clang-cl|cl\.exe|link\.exe|lib\.exe|ml64|armasm64|CLANG_CL|MASM|msvc-wine|wine)\b",
         "a Windows toolchain or its runner"),
    # What GCC and Clang accept and MSVC does not: each needs a Windows twin, or breaks cl.
    rule("gnu-extension", r"\b(__attribute__|__builtin_\w+|__int128|__uint128_t|__asm__|__extension__|__has_builtin|"
         r"__typeof__|alloca)\b|\basm\s*(volatile\s*)?\(|#\s*pragma\s+(GCC|clang)\b",
         "a GCC or Clang extension MSVC lacks"),
    # POSIX interfaces: Windows has none of them, so a line using one has, or needs, a Windows counterpart.
    rule("posix-interface", r"#\s*include\s*<(unistd|pthread|dlfcn|signal|fcntl|ucontext|execinfo|poll|termios|"
         r"sched|semaphore|spawn|sys/\w+)\.h>|\b(mmap|munmap|mprotect|madvise|sigaction|sigaltstack|pthread_\w+|"
         r"sysconf|getpagesize|dlopen|dlsym|fork|execv\w*|posix_\w+|ucontext_t|clock_gettime)\s*\(",
         "a POSIX interface Windows lacks"),
    # The constructs MSVC alone refused in this repository (cl /W4 /WX), each a fix commit's evidence.
    # 9c61540f3, 7372f0566: C7595, an immediate function called from a lambda (MSVC lacks P2564).
    rule("consteval", r"\bconsteval\b", "consteval, which MSVC refuses from a lambda (C7595: 9c61540f3, 7372f0566)"),
    # 37e5a0e03, fd45e8e39: C4324, a structure padded by an alignment specifier, an error under /WX.
    rule("alignas", r"\balignas\s*\(", "alignas, whose padding MSVC warns of (C4324: 37e5a0e03, fd45e8e39)"),
    # c60cd4535: C2672, a visitor that lost an alternative; MSVC is the lane that reports it through modules.
    rule("variant-visit", r"\bstd::(visit|variant\s*<)", "a variant or its visitor (C2672: c60cd4535)"),
    # 268cd9f3d: C3889, a deduced operator<=> that MSVC deduces anew in every importer.
    rule("deduced-spaceship", r"\bauto\b[^;{]*\boperator\s*<=>", "a deduced operator<=> (C3889: 268cd9f3d)"),
    # 080ab4831: C4129, a raw string with a backslash as a Catch2 macro's argument.
    rule("raw-string-in-macro", r"\b(CHECK|REQUIRE|CHECK_THAT|REQUIRE_THAT|STATIC_CHECK|STATIC_REQUIRE)\w*\s*\(.*\bR\"",
         "a raw string inside a Catch2 macro (C4129: 080ab4831)"),
    # dc32e4e53: C4127, a constant condition of a plain if.
    rule("constant-condition", r"\bif\s*\(\s*!?\s*(sizeof\b|alignof\b|std::is_\w+|std::numeric_limits\b|std::has_\w+)",
         "a plain if on a constant expression (C4127: dc32e4e53)"),
)

# The workflows and actions, whose Windows jobs and steps are told apart by their text alone.
WORKFLOW_PATHS = (".github/workflows/*", ".github/actions/*")
WORKFLOW_WORDS = re.compile(r"windows|msvc|win32|\bcl\b|\bwine\b", re.I)

# The threshold of a broad change: added and removed lines of C++ (BROAD_SUFFIXES) outside the tests
# (BROAD_EXCLUDED). Insurance, measured to cost little and to have caught nothing the other rules missed
# (docs/windows-gate.md, "Choosing the rules"): over the 79 pull requests merged 2026-11-20 to 2026-12-10, 1'000
# lines flags one the other rules leave, 400 three, 200 four; and of the 30 commits that introduced an MSVC-only
# break, every one this rule flags at any of those thresholds another rule flags too.
BROAD_CHANGE_LINES = 1000
BROAD_SUFFIXES = (".cpp", ".hpp", ".h", ".inl", ".cppm", ".ixx")
BROAD_EXCLUDED = ("*_test.cpp", "*/testing/*", "tests/*", "benchmarks/*", "examples/*", "scripts/*")


class FileChange(NamedTuple):
    """One changed file of a diff: its path, its added and removed lines, and its hunks' lines with context."""

    path: str
    added: tuple = ()
    removed: tuple = ()
    hunks: tuple = ()


def matchesAny(path, patterns):
    return any(fnmatch.fnmatchcase(path, pattern) for pattern in patterns)


def isContentFile(path):
    name = path.rsplit("/", 1)[-1]
    return name in CONTENT_NAMES or name.endswith(CONTENT_SUFFIXES)


def reasons(changes):
    """The reasons @p changes, FileChanges, affect Windows: one line each, `<rule>: <path>: <why>`, the first
    match of each rule and file; empty when none does."""
    found = []
    broadLines = 0
    for change in changes:
        for pathRule in PATH_RULES:
            if fnmatch.fnmatchcase(change.path, pathRule.pattern):
                found.append(f"path {pathRule.pattern}: {change.path}: {pathRule.reason}")
                break
        if isContentFile(change.path):
            lines = change.added + change.removed
            for contentRule in CONTENT_RULES:
                line = next((line for line in lines if contentRule.pattern.search(line)), None)
                if line is not None:
                    found.append(f"content {contentRule.name}: {change.path}: {contentRule.reason}: "
                                 f"{line.strip()[:100]}")
        if matchesAny(change.path, WORKFLOW_PATHS) and any(WORKFLOW_WORDS.search(line) for line in change.hunks):
            found.append(f"workflow: {change.path}: a changed hunk names Windows or MSVC")
        if change.path.endswith(BROAD_SUFFIXES) and not matchesAny(change.path, BROAD_EXCLUDED):
            broadLines += len(change.added) + len(change.removed)
    if broadLines >= BROAD_CHANGE_LINES:
        found.append(f"broad: {broadLines} changed lines of C++ outside the tests, at least {BROAD_CHANGE_LINES}: "
                     "the size past which a break no rule names is assumed")
    return found


def verdict(changes):
    """(AFFECTED, reasons) when @p changes need the gate; (LABEL_ONLY, reasons) when only a workflow names Windows;
    (NOT_AFFECTED, [])."""
    found = reasons(changes)
    if not found:
        return NOT_AFFECTED, []
    return (LABEL_ONLY if all(reason.startswith("workflow") for reason in found) else AFFECTED), found


DIFF_FILE = re.compile(r"^diff --git a/(.*) b/(.*)$")


def parseDiff(text):
    """The FileChanges of @p text, a `git diff --no-renames` unified diff."""
    changes, current = [], None

    def flush():
        if current is not None:
            changes.append(FileChange(current["path"], tuple(current["added"]), tuple(current["removed"]),
                                      tuple(current["hunks"])))

    inHunk = False
    for line in text.splitlines():
        header = DIFF_FILE.match(line)
        if header:
            flush()
            current, inHunk = {"path": header.group(2), "added": [], "removed": [], "hunks": []}, False
        elif current is None:
            continue
        elif line.startswith("@@"):
            inHunk = True
        elif not inHunk:
            continue  # The file's header lines: index, mode, ---, +++, Binary files ... differ.
        elif line.startswith("+"):
            current["added"].append(line[1:])
            current["hunks"].append(line[1:])
        elif line.startswith("-"):
            current["removed"].append(line[1:])
            current["hunks"].append(line[1:])
        elif line.startswith(" "):
            current["hunks"].append(line[1:])
    flush()
    return changes


def splitRange(text):
    """The base and head of @p text, `<base>..<head>` or `<base>...<head>`."""
    base, separator, head = text.partition("...") if "..." in text else text.partition("..")
    if not separator or not base or not head:
        raise ValueError(f"expected <base>..<head>, got {text!r}")
    return base, head


def gitDiff(base, head, run=subprocess.run):
    """The unified diff from the merge base of @p base and @p head to @p head."""
    def git(*arguments):
        return run(["git", *arguments], check=True, capture_output=True, text=True, errors="replace").stdout

    mergeBase = git("merge-base", base, head).strip()
    return git("diff", "--no-color", "--no-renames", "--no-ext-diff", "-U3", mergeBase, head)


def main(arguments):
    if len(arguments) > 1 or (arguments and arguments[0] in ("-h", "--help")):
        print(__doc__.split("Usage: ", 1)[1].strip(), file=sys.stderr)
        return UNREADABLE
    text = arguments[0] if arguments else DEFAULT_RANGE
    try:
        result, found = verdict(parseDiff(gitDiff(*splitRange(text))))
    except (ValueError, subprocess.CalledProcessError) as error:
        detail = getattr(error, "stderr", "") or ""
        print(f"windows-affected: {text}: cannot read the change: {error} {detail.strip()}", file=sys.stderr)
        return UNREADABLE
    if result == NOT_AFFECTED:
        print(f"windows-affected: {text}: Windows is not affected (no rule matched): the local Windows gate is "
              "skipped")
        return NOT_AFFECTED
    if result == LABEL_ONLY:
        print(f"windows-affected: {text}: only a workflow's Windows jobs change, which the local gate does not "
              f"run: label the pull request {WINDOWS_LABEL} instead")
    else:
        print(f"windows-affected: {text}: Windows is affected; run scripts/windows-gate.sh before merging:")
    for reason in found:
        print(f"  {reason}")
    return NOT_AFFECTED if result == LABEL_ONLY else AFFECTED


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
