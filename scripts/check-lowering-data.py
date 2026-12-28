#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Holds #528's five lists to scripts/lowering-data-lists.txt, which may only shrink.

Lowering as data (#528, docs/design/528-lowering-as-data.md) converts every row of both targets' Selection.def to
the step form, and gives every row a meaning; stage 7 (#541) makes every pseudo-instruction's expansion and every
routine generated outside a function body steps too. Five lists say how far that has come:

  [emitter]   rows that still name an emitter written in C++: anything but steps(), nothing(), stubCall() (a stub
              call by its StubRows.def row, #528's E6) and the step data a target already had (x86-64's
              vectorSequence, vexSequence, evexSequence and vectorChoice, and shufflePattern, ShufflePatterns.def's
              rows by ShuffleShapeTable: a sequence template or a step row; arm64's sequence, and shufflePattern,
              its ShufflePatterns.def's rows by its ShuffleShapeTable: a step row each).
  [meaning]   rows whose root operation has no row in intermediate/OperationMeanings.def or the per-stage files it
              includes (OperationMeaningsSimd.def, …Float.def, …Atomic.def, …Memory.def, …Control.def); any row
              macro counts, a relaxed operation's ISOLINE_RELAXED_OPERATION_MEANING (one per choice) among them, and
              a contract meaning's ISOLINE_CONTRACT_OPERATION_MEANING (#541's E19: an operation whose effect is a
              call, its result the call of the stub its contract names), whose contract must name its stub, or a
              call's callee kind (contractOf(CalleeKind::Function, ...), #541's L4).
  [provider]  the providers of Derive steps that emit code (each target's StepProviders.def rows marked
              EmitsCode): C++ a step calls, which is no data yet.
  [expansion] each target's pseudo-instructions (its Instructions.hpp's Pseudo enum) whose expansion after
              register allocation is still a C++ case: every one its ExpansionRows.def has no row for (#541's E23;
              a missing file has none).
  [routine]   each target's routines generated outside a function body (its Target.hpp's RoutineKind enum: the
              entry trampoline, the trap exit, the entry adapter, the typed entry, the host adapter) still emitted
              by C++: every one its Routines.def has no row for (a missing file has none).

The lists file must name exactly the rows the tables compute, so that a converted row is taken off it in the same
change. It is also compared with an older copy of itself, the base: a line it has that the base has not is refused,
so the lists only shrink, and a row that joins a list (a new special(), a new operation without a meaning) is
refused even when its line was added to the file. The base is --base's file; without --base, it is the file as it
was where HEAD left origin/master (`git merge-base HEAD origin/master`), when --root is a git checkout that has that
ref and the file existed there. Where git, the ref or the file is missing (an offline tarball, a first version of
the file), there is no base, and only the match with the tables is checked, unless --require-base refuses a missing
git, ref or merge base (a first version of the file still has none): CI's shallow checkouts have no merge base,
so the job that holds the lists to it (build.yml's vendor-check, which fetches the history) passes --require-base,
and a check that found no base fails there rather than passing unchecked. A section the base has no heading for is
new, and the base does not hold it.

Usage:
  check-lowering-data.py [--root <dir>] [--base <older lists file> | --no-git-base | --require-base]
  check-lowering-data.py [--root <dir>] --write      (writes the lists the tables compute; for its first version)
"""

import argparse
import pathlib
import re
import subprocess
import sys

LISTS = pathlib.Path("scripts/lowering-data-lists.txt")
MEANINGS = pathlib.Path("src/isoline/compiler/intermediate/OperationMeanings.def")

# The ref whose merge base with HEAD is the base the lists may not grow past, by default.
BASE_REF = "origin/master"

# Per target: its table, the macro of a row, and the emitters that are data already.
TARGETS = {
    "x86_64": (pathlib.Path("src/isoline/compiler/x86_64/Selection.def"), "ISOLINE_SELECTION",
               {"steps", "nothing", "stubCall", "vectorSequence", "vexSequence", "evexSequence", "vectorChoice",
                "shufflePattern"}),
    "arm64": (pathlib.Path("src/isoline/compiler/arm64/Selection.def"), "ISOLINE_ARM64_SELECTION",
              {"steps", "nothing", "stubCall", "sequence", "shufflePattern"}),
}

# Per target: its table of Derive step providers, and the macro of a row (Name, Effect, "meaning").
PROVIDERS = {
    "x86_64": (pathlib.Path("src/isoline/compiler/x86_64/StepProviders.def"), "ISOLINE_X86_64_STEP_PROVIDER"),
    "arm64": (pathlib.Path("src/isoline/compiler/arm64/StepProviders.def"), "ISOLINE_ARM64_STEP_PROVIDER"),
}

# A provider row's effects (machine::ProviderEffect).
EFFECTS = ("EmitsNothing", "EmitsCode")

# Per target: the header of its Pseudo enum, and its table of expansion rows with the macro of a row, whose first
# argument names the pseudo. The table may not exist yet: then no pseudo has rows.
EXPANSIONS = {
    "x86_64": (pathlib.Path("src/isoline/compiler/x86_64/Instructions.hpp"),
               pathlib.Path("src/isoline/compiler/x86_64/ExpansionRows.def"), "ISOLINE_X86_64_EXPANSION_ROW"),
    "arm64": (pathlib.Path("src/isoline/compiler/arm64/Instructions.hpp"),
              pathlib.Path("src/isoline/compiler/arm64/ExpansionRows.def"), "ISOLINE_ARM64_EXPANSION_ROW"),
}

# Per target: the header of its RoutineKind enum, and its table of routine rows with the macro of a row, whose first
# argument names the routine. The table may not exist yet: then no routine has rows.
ROUTINES = {
    "x86_64": (pathlib.Path("src/isoline/compiler/x86_64/Target.hpp"),
               pathlib.Path("src/isoline/compiler/x86_64/Routines.def"), "ISOLINE_X86_64_ROUTINE"),
    "arm64": (pathlib.Path("src/isoline/compiler/arm64/Target.hpp"),
              pathlib.Path("src/isoline/compiler/arm64/Routines.def"), "ISOLINE_ARM64_ROUTINE"),
}

SECTIONS = ("emitter", "meaning", "provider", "expansion", "routine")

# What converts an entry of each section, for the message that refuses one joining it.
CONVERSIONS = {
    "emitter": "convert its row to steps",
    "meaning": "give its operation a meaning",
    "provider": "make its provider steps",
    "expansion": "give the pseudo expansion rows",
    "routine": "give the routine rows",
}

HEADER = """\
# #528's five lists (scripts/check-lowering-data.py): the selection rows that still name an emitter written in
# C++, the rows whose operation has no meaning, the Derive step providers that emit code, the pseudo-instructions
# whose expansion is still C++, and the routines generated outside a function body still emitted by C++ (#541).
# Each line is <target>:<name>. A name leaves a list in the change that converts it, and none joins one: the lists
# only shrink, and #528 is done when they are empty.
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


# A contract meaning's row macro (#541's E19): (Name, Contract, Nodes, Build), its contract contractOf(stub, ...), or
# for a call, whose callee its operands name, contractOf(CalleeKind::<kind>, ...) (#541's L4).
CONTRACT_MEANING = "ISOLINE_CONTRACT_OPERATION_MEANING"

# The callee kinds a contract may name instead of a stub (intermediate::CalleeKind but Stub, which names its stub).
CALLEE_KINDS = {"StubFromImmediate", "Function", "Import", "Table", "Reference"}


def macroCallsOf(text, macro):
    """The argument text of each call of @p macro in @p text, its parentheses balanced, over lines."""
    calls = []
    for match in re.finditer(r"^\s*" + macro + r"\(", text, re.MULTILINE):
        depth, start = 1, match.end()
        for index in range(start, len(text)):
            depth += {"(": 1, ")": -1}.get(text[index], 0)
            if depth == 0:
                calls.append(text[start:index])
                break
        else:
            raise SystemExit(f"{macro}: unbalanced parentheses: {text[match.start():match.start() + 80]}")
    return calls


def contractMeaningsOf(text):
    """The operations a contract meaning gives a meaning, each with the stub its contract calls, or CalleeKind::<kind>
    for a call whose callee its operands name: {operation: callee}; refuses a row of other than four arguments, or
    whose contract names neither a stub (contractOf(RuntimeStub::Stub, ...)) nor one of CALLEE_KINDS."""
    contracts = {}
    for inner in macroCallsOf(text, CONTRACT_MEANING):
        arguments = splitArguments(" ".join(inner.split()))
        if len(arguments) != 4:
            raise SystemExit(f"{CONTRACT_MEANING}: expected 4 arguments (Name, Contract, Nodes, Build), got "
                             f"{len(arguments)}: {arguments[0]}")
        callee = re.match(r"contractOf\(\s*(RuntimeStub|CalleeKind)::([A-Za-z0-9_]+)\s*,", arguments[1])
        if callee is None or (callee.group(1) == "CalleeKind" and callee.group(2) not in CALLEE_KINDS):
            raise SystemExit(f"{CONTRACT_MEANING}({arguments[0]}): its contract names no stub "
                             f"(contractOf(RuntimeStub::<stub>, ...)) and no callee kind of its operands "
                             f"(contractOf(CalleeKind::<{'|'.join(sorted(CALLEE_KINDS))}>, ...)): {arguments[1]}")
        contracts[arguments[0]] = callee.group(2) if callee.group(1) == "RuntimeStub" else f"CalleeKind::{callee.group(2)}"
    return contracts


def providersOf(text, macro):
    """Each provider of a StepProviders.def text: {name: effect}."""
    providers = {}
    for name, effect in re.findall(r"^\s*" + macro + r"\(\s*([A-Za-z0-9_]+)\s*,\s*([A-Za-z]+)\s*,", text,
                                   re.MULTILINE):
        if effect not in EFFECTS:
            raise SystemExit(f"{macro}({name}): unknown effect {effect}, not one of {', '.join(EFFECTS)}")
        providers[name] = effect
    return providers


def enumeratorsOf(text, name):
    """The enumerators of the enum class @p name in a header's text, in order (comments dropped, an initializer
    ignored)."""
    match = re.search(r"\benum\s+class\s+" + name + r"\b[^{;]*\{(.*?)\}\s*;", text, re.DOTALL)
    if match is None:
        return None
    body = re.sub(r"/\*.*?\*/", "", match.group(1), flags=re.DOTALL)
    body = re.sub(r"//[^\n]*", "", body)
    names = []
    for part in body.split(","):
        enumerator = re.match(r"\s*([A-Za-z_][A-Za-z0-9_]*)", part)
        if enumerator:
            names.append(enumerator.group(1))
    return names


def rowNamesOf(text, macro):
    """The first argument of each row of an X-macro table's text: the name each row is for."""
    return re.findall(r"^\s*" + macro + r"\(\s*([A-Za-z0-9_]+)\s*[,)]", text, re.MULTILINE)


def uncoveredOf(root, target, header, enumName, table, macro):
    """The enumerators of @p enumName in @p header under @p root that @p table's rows (by @p macro) do not name, as
    '<target>:<name>'; refuses an enum that is missing, or a row that names no enumerator of it."""
    names = enumeratorsOf((root / header).read_text(encoding="utf-8"), enumName)
    if names is None:
        raise SystemExit(f"{header}: no enum class {enumName}")
    covered = set()
    if (root / table).exists():
        covered = set(rowNamesOf((root / table).read_text(encoding="utf-8"), macro))
    unknown = sorted(covered - set(names))
    if unknown:
        raise SystemExit(f"{table}: {', '.join(unknown)} is no {enumName} of {header}")
    return {f"{target}:{name}" for name in names if name not in covered}


# An include of another meanings file, by its path under src/.
INCLUDE = re.compile(r'^\s*#\s*include\s*<(isoline/compiler/intermediate/OperationMeanings[A-Za-z]*\.def)>', re.MULTILINE)


def meaningsTextOf(root):
    """OperationMeanings.def's text under @p root and that of every meanings file it includes, in order; empty
    where it does not exist."""
    path = root / MEANINGS
    if not path.exists():
        return ""
    text = path.read_text(encoding="utf-8")
    parts = [text]
    for included in INCLUDE.findall(text):
        includedPath = root / "src" / included
        if not includedPath.exists():
            raise SystemExit(f"{MEANINGS}: includes {included}, which does not exist")
        parts.append(includedPath.read_text(encoding="utf-8"))
    return "\n".join(parts)


def computeLists(root):
    """The lists the tables under @p root compute: {section: set of '<target>:<name>'}."""
    meaningsText = meaningsTextOf(root)
    meanings = meaningsOf(meaningsText)
    contractMeaningsOf(meaningsText)
    lists = {section: set() for section in SECTIONS}
    for target, (table, macro, data) in TARGETS.items():
        for name, operation, emitter in rowsOf((root / table).read_text(encoding="utf-8"), macro):
            if emitter not in data:
                lists["emitter"].add(f"{target}:{name}")
            if operation not in meanings:
                lists["meaning"].add(f"{target}:{name}")
    for target, (table, macro) in PROVIDERS.items():
        for name, effect in providersOf((root / table).read_text(encoding="utf-8"), macro).items():
            if effect == "EmitsCode":
                lists["provider"].add(f"{target}:{name}")
    for target, (header, table, macro) in EXPANSIONS.items():
        lists["expansion"] |= uncoveredOf(root, target, header, "Pseudo", table, macro)
    for target, (header, table, macro) in ROUTINES.items():
        lists["routine"] |= uncoveredOf(root, target, header, "RoutineKind", table, macro)
    return lists


def readLists(text, present=None):
    """The sections of a lists file: {section: set of lines}. Adds to @p present, given, each section it has a
    heading for."""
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
            if present is not None:
                present.add(section)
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


def problemsOf(computed, recorded, base=None, baseSections=SECTIONS):
    """What is wrong with @p recorded against @p computed (and, given, against the older @p base, of whose sections
    @p baseSections had a heading)."""
    problems = []
    for section in SECTIONS:
        for entry in sorted(computed[section] - recorded[section]):
            problems.append(f"[{section}] {entry} joins the list: {CONVERSIONS[section]}; the lists only shrink")
        for entry in sorted(recorded[section] - computed[section]):
            problems.append(f"[{section}] {entry} has left the list: remove its line from {LISTS}")
        if base is not None and section in baseSections:
            for entry in sorted(recorded[section] - base[section]):
                problems.append(f"[{section}] {entry} is new against the base: the lists only shrink")
    return problems


# What gitBaseText() gives where the merge base exists but has no lists file: the file's first version, which no
# base holds, rather than a checkout that cannot say (which --require-base refuses).
FIRST_VERSION = object()


def gitBaseText(root, ref=BASE_REF):
    """The lists file as it was at the merge base of HEAD and @p ref in the git checkout @p root (its top level, not
    a directory inside another checkout); FIRST_VERSION where the merge base has no such file; or None where git,
    the checkout, the ref or the merge base is missing."""
    def git(*arguments):
        try:
            completed = subprocess.run(["git", "-C", str(root), *arguments], capture_output=True, text=True,
                                       check=False, timeout=60)
        except (OSError, subprocess.SubprocessError):
            return None
        return completed.stdout if completed.returncode == 0 else None

    topLevel = git("rev-parse", "--show-toplevel")
    if topLevel is None or pathlib.Path(topLevel.strip()).resolve() != pathlib.Path(root).resolve():
        return None
    mergeBase = git("merge-base", "HEAD", ref)
    if mergeBase is None or not mergeBase.strip():
        return None
    text = git("show", f"{mergeBase.strip()}:{LISTS.as_posix()}")
    return FIRST_VERSION if text is None else text


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--root", default=".", help="the source tree")
    parser.add_argument("--base", help="an older lists file the lists may not grow past (default: the file at "
                                       f"the merge base of HEAD and {BASE_REF}, where there is one)")
    parser.add_argument("--no-git-base", action="store_true",
                        help="do not read the base from git: without --base, there is none")
    parser.add_argument("--require-base", action="store_true",
                        help="fail where no base is found, rather than checking only the match with the tables")
    parser.add_argument("--write", action="store_true", help="write the lists the tables compute")
    arguments = parser.parse_args(argv)
    root = pathlib.Path(arguments.root)
    computed = computeLists(root)
    if arguments.write:
        (root / LISTS).parent.mkdir(parents=True, exist_ok=True)
        (root / LISTS).write_text(textOf(computed), encoding="utf-8")
        return 0
    recorded = readLists((root / LISTS).read_text(encoding="utf-8"))
    if arguments.base:
        baseText, baseName = pathlib.Path(arguments.base).read_text(encoding="utf-8"), arguments.base
    elif not arguments.no_git_base:
        baseText, baseName = gitBaseText(root), f"the merge base of HEAD and {BASE_REF}"
    else:
        baseText, baseName = None, None
    if baseText is None and arguments.require_base:
        print(f"no base to compare with ({baseName or '--no-git-base'}), and --require-base needs one: fetch "
              f"{BASE_REF} with enough history to reach the merge base", file=sys.stderr)
        return 1
    if baseText is FIRST_VERSION:
        baseText = None
    baseSections = set()
    base = readLists(baseText, baseSections) if baseText is not None else None
    problems = problemsOf(computed, recorded, base, baseSections)
    for problem in problems:
        print(problem, file=sys.stderr)
    if problems:
        return 1
    print(f"lowering data: {len(recorded['emitter'])} rows name a C++ emitter, "
          f"{len(recorded['meaning'])} rows have no meaning, {len(recorded['provider'])} providers emit code, "
          f"{len(recorded['expansion'])} pseudos expand in C++, {len(recorded['routine'])} routines are C++"
          + (f"; none new against {baseName}" if base is not None else "; no base to compare with"))
    return 0


if __name__ == "__main__":
    sys.exit(main())
