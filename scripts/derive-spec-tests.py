#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Derives spec scripts the compiled engine can run from imported ones that use a feature it defers.

The compiler defers typed function references and exception handling to P5b, so the spec runner skips every
command on a module that uses either (tests/spec/compiled-skips.txt), however few of the module's fields do.
Each row of tests/spec/derived/files.txt, `<source> <path> <skips>`, names an imported file, the verbatim
tests/spec/<source>/<path>/<name>.wast, whose derivation lives in tests/spec/derived/<source>/<path>/: the
script with every such use stripped, where stripping keeps the rest meaningful (DERIVATION), and the oracle
manifest and binaries scripts/import-spec-tests.py makes of it. The derivation is data, not judgement:

- a text `module`'s fields that use a deferred feature (DEFERRED) are dropped, and so are the export fields
  naming a dropped field's id;
- an action on an export so dropped (`invoke` or `get` of its name, inside any command) is dropped with its
  command;
- every other command whose own module uses a deferred feature (a `module binary` or `quote` one, an inline
  module of an assertion) is dropped whole; assert_invalid and assert_malformed are kept, as no engine
  compiles their modules.

Each derived script starts with a provenance header naming the upstream file and its SHA-256, so a stale
derivation is caught: `--check` re-derives every row from the in-tree import and fails unless the committed
script is byte for byte what it derives (CTest's spec-derived-current, which needs no wasm-tools); it also fails
unless docs/conformance.md's tables of the compiled engine's totals pin, per target, the skips files.txt (over the
files the compiled engine runs: a reference-only source's are not) and tests/spec/compiled-skips.txt sum to (a
compiled-skips.txt row naming an architecture counts on that target alone). `--update`
writes the scripts and runs the importer's oracle over them (the pinned wasm-tools), and fails unless each
file's GC-cut skips are the row's pin.

Usage: python3 -I scripts/derive-spec-tests.py --check [--spec <tests/spec>]
       python3 -I scripts/derive-spec-tests.py --update [--wasm-tools <path>] [--spec <tests/spec>]
"""

import argparse
import hashlib
import importlib.util
import pathlib
import re
import sys
import tempfile

SCRIPTS = pathlib.Path(__file__).resolve().parent
ROOT = SCRIPTS.parent

# The uses of a feature the compiler defers that a field's text shows: a reference to a concrete or a
# non-nullable heap (typed function references), the instructions of typed function references, and tags,
# exception references and their instructions (exception handling).
DEFERRED = re.compile(
    r"\(ref\s+(?!null\s+(?:func|extern)\s*\))"
    r"|\b(?:call_ref|return_call_ref|br_on_null|br_on_non_null|ref\.as_non_null)\b"
    r"|\(tag\b|\bthrow(?:_ref)?\b|\btry_table\b|\bexnref\b|\(ref\s+null\s+exn\s*\)"
)

# The commands whose modules no engine compiles: kept whatever their modules use.
NEVER_COMPILED = ("assert_invalid", "assert_malformed", "assert_malformed_custom", "assert_invalid_custom")


def forms(text, start=0, end=None):
    """The parenthesized forms of text[start:end], outermost only, as (begin, end) offsets, skipping strings,
    line comments and nested block comments."""
    end = len(text) if end is None else end
    found = []
    depth = 0
    begin = None
    position = start
    while position < end:
        character = text[position]
        if text.startswith(";;", position):
            newline = text.find("\n", position)
            position = end if newline < 0 else newline
            continue
        if text.startswith("(;", position):
            nesting = 1
            position += 2
            while position < end and nesting > 0:
                if text.startswith("(;", position):
                    nesting += 1
                    position += 2
                elif text.startswith(";)", position):
                    nesting -= 1
                    position += 2
                else:
                    position += 1
            continue
        if character == '"':
            position += 1
            while position < end and text[position] != '"':
                position += 2 if text[position] == "\\" else 1
            position += 1
            continue
        if character == "(":
            if depth == 0:
                begin = position
            depth += 1
        elif character == ")":
            depth -= 1
            if depth == 0:
                found.append((begin, position + 1))
        position += 1
    return found


def headOf(form):
    """The keyword a form starts with."""
    match = re.match(r"\(\s*([^\s()]+)", form)
    return match.group(1) if match else ""


def exportsOf(field):
    """The names a field exports inline, and its own id."""
    names = re.findall(r'\(export\s+"((?:[^"\\]|\\.)*)"', field)
    identifier = re.match(r"\(\s*[^\s()]+\s+(\$[^\s()]+)", field)
    return names, identifier.group(1) if identifier else None


def actionNames(form):
    """The export names a command's actions name."""
    return re.findall(r'\((?:invoke|get)\s+(?:\$[^\s()]+\s+)?"((?:[^"\\]|\\.)*)"', form)


def stripModule(module, dropped):
    """A text module with its deferred fields dropped, and to a fixpoint every field that names the id of a
    dropped one (a call of a dropped function, an export or a segment of a dropped table); the names the
    dropped fields exported are added to dropped."""
    fields = forms(module, 1, len(module) - 1)
    removedIds = set()
    final = list(fields)

    def names(field, identifier):
        own = re.escape(identifier) + r"(?![^\s()])"
        return re.search(own, field) is not None

    changed = True
    while changed:
        changed = False
        survivors = []
        for begin, end in final:
            field = module[begin:end]
            exported, identifier = exportsOf(field)
            others = [i for i in removedIds if i != identifier]
            importsDropped = any(n in dropped for _, n in importedNames(field))
            if DEFERRED.search(field) or importsDropped or any(names(field, i) for i in others):
                dropped.update(exported)
                if headOf(field) == "export":
                    dropped.update(re.findall(r'^\(\s*export\s+"((?:[^"\\]|\\.)*)"', field))
                if identifier:
                    removedIds.add(identifier)
                changed = True
            else:
                survivors.append((begin, end))
        final = survivors
    if len(final) == len(fields):
        return module
    # Cut each dropped field out in place, with its own lines where it has them to itself, so that the rest of
    # the module keeps its text, comments and blank lines.
    kept = set(final)
    pieces = []
    position = 0
    for begin, end in fields:
        if (begin, end) in kept:
            continue
        lineStart = module.rfind("\n", 0, begin) + 1
        if module[lineStart:begin].strip() == "":
            begin = lineStart
        lineEnd = module.find("\n", end)
        if lineEnd >= 0 and module[end:lineEnd].strip() == "":
            end = lineEnd + 1
        pieces.append(module[position:begin])
        position = end
    pieces.append(module[position:])
    return "".join(pieces)


def importedNames(form):
    """The (module, name) pairs a module's import fields name."""
    return re.findall(r'\(import\s+"((?:[^"\\]|\\.)*)"\s+"((?:[^"\\]|\\.)*)"', form)


def derive(text):
    """The derivation of a script's text (without its header), and how many commands it dropped."""
    dropped = set()
    output = []
    removed = 0
    previous = 0
    # Whether a top-level action on the current module was dropped: its effects are gone, so what the later
    # commands on that module assert no longer holds; until the next module, they go too.
    tainted = False
    for begin, end in forms(text):
        form = text[begin:end]
        head = headOf(form)
        keepAs = form
        explicitModule = re.match(r"\(\s*[^\s()]+\s+\(\s*(?:invoke|get)\s+\$", form) is not None
        if head == "module" and not re.match(r"\(\s*module\s+(?:\$[^\s()]+\s+)?(?:binary|quote)\b", form):
            keepAs = stripModule(form, dropped)
            tainted = False
        elif head in NEVER_COMPILED:
            keepAs = form
        elif (DEFERRED.search(form) or any(name in dropped for name in actionNames(form))
              or any(name in dropped for _, name in importedNames(form))
              or (tainted and not explicitModule and actionNames(form))):
            keepAs = None
            if head == "invoke" and not explicitModule:
                tainted = True
        elif head == "module":
            tainted = False
        output.append(text[previous:begin])
        if keepAs is None:
            removed += 1
            output.append(f";; derived: dropped a command that uses a feature P5 defers (was line "
                          f"{text.count(chr(10), 0, begin) + 1})")
        else:
            output.append(keepAs)
        previous = end
    output.append(text[previous:])
    return "".join(output), removed


def header(source, path, upstream):
    """The provenance header of a derived script."""
    digest = hashlib.sha256(upstream.encode("utf-8")).hexdigest()
    return (f";; Derived by scripts/derive-spec-tests.py from tests/spec/{source}/{path} "
            f"(sha256 {digest}), the verbatim import\n"
            f";; of the suite's test/{path}.wast: its uses of typed function references and exception handling,\n"
            f";; which the compiled engine defers to P5b, stripped. Do not edit; regenerate with --update.\n")


def readRows(spec):
    """The rows of tests/spec/derived/files.txt: (source, path, skips)."""
    rows = []
    for line in (spec / "derived" / "files.txt").read_text(encoding="utf-8").splitlines():
        if not line.strip() or line.startswith("#"):
            continue
        source, path, skips = line.split()
        rows.append((source, path, int(skips)))
    return rows


def derivedText(spec, source, path):
    """What the derived script of a row must be, from the in-tree import."""
    name = pathlib.PurePosixPath(path).name
    upstream = (spec / source / path / f"{name}.wast").read_text(encoding="utf-8")
    body, _ = derive(upstream)
    return header(source, path, upstream) + body


# A row of docs/conformance.md's tables of the compiled engine's pinned totals: on guard pages the layout first,
# then the targets it pins (each by its TARGETS name, comma-separated), the mode, its counts and, on guard pages,
# the derived commands.
TOTALS_ROW = re.compile(r"^\| (?:`(?P<layout>parity|capped)` \| )?(?P<targets>[a-z0-9-]+(?:, [a-z0-9-]+)*)"
                        r" \| (?P<mode>Production|Deterministic)"
                        r" \| (?P<passed>[0-9']+) \| (?P<cut>[0-9']+) \| (?P<deferred>[0-9']+) \| (?P<failed>[0-9']+)"
                        r" \|(?: (?P<derived>[0-9']+) \|)?$")

# The guard-page layouts the guard totals table pins, each in both modes (tests/spec/CMakeLists.txt's
# specGuardLayouts).
GUARD_LAYOUTS = {"parity", "capped"}
MODES = {"Production", "Deterministic"}

# The targets as docs/conformance.md names them, and as compiled-skips.txt's architecture column does (a
# compiler::machine::Architecture enumerator): one row per isolineCompiledArchitectures entry.
TARGETS = {"x86-64": "X64", "arm64": "Arm64"}


UNCOMPILED = re.compile(r"^set\(specUncompiled_([^ )]+) ", re.MULTILINE)
COMPILED_ARCHITECTURES = re.compile(r"^set\(isolineCompiledArchitectures ([^)]+)\)$", re.MULTILINE)


def uncompiledSources(spec):
    """The suite sources tests/spec/CMakeLists.txt does not run on the compiled engine
    (`specUncompiled_<source>`): it runs none of their files."""
    return set(UNCOMPILED.findall((spec / "CMakeLists.txt").read_text(encoding="utf-8")))


def compiledArchitectures(spec):
    """The architectures a compiled backend generates code for: src/isoline/CMakeLists.txt's
    isolineCompiledArchitectures, which TARGETS must name each of, and no other."""
    found = COMPILED_ARCHITECTURES.findall((spec.parent.parent / "src" / "isoline" / "CMakeLists.txt").read_text(
        encoding="utf-8"))
    if len(found) != 1:
        raise SystemExit("src/isoline/CMakeLists.txt: expected one set(isolineCompiledArchitectures ...)")
    architectures = found[0].split()
    if sorted(architectures) != sorted(TARGETS.values()):
        raise SystemExit(f"scripts/derive-spec-tests.py: TARGETS names {sorted(TARGETS.values())}, but "
                         f"isolineCompiledArchitectures is {architectures}")
    return architectures


def deferredSkips(path, architecture, architectures):
    """The commands tests/spec/compiled-skips.txt skips on @p architecture: its rows without an architecture
    and its rows of that one. Fails on a row naming an architecture @p architectures does not list."""
    total = 0
    for line in path.read_text(encoding="utf-8").splitlines():
        fields = line.split()
        if not fields or line.startswith("#"):
            continue
        if len(fields) == 4 and fields[3] not in architectures:
            raise SystemExit(f"{path}: unknown architecture '{fields[3]}' in '{line}'")
        if len(fields) == 3 or fields[3] == architecture:
            total += int(fields[2])
    return total


def checkPinnedTotals(spec, doc):
    """Fails unless docs/conformance.md pins, for each target, each mode and each bounds mode (explicit, and guard
    pages of each layout), the deferred skips tests/spec/compiled-skips.txt sums to on that target and the GC
    cut's files.txt sums to over the files the compiled engine runs, no failure, and on guard pages the explicit
    run's passed commands. A row may pin several targets at once, where their totals agree."""
    def total(path, column, skippedSources=frozenset()):
        lines = path.read_text(encoding="utf-8").splitlines()
        fields = [line.split() for line in lines if line.strip() and not line.startswith("#")]
        return sum(int(row[column]) for row in fields
                   if len(row) > column and row[column].isdigit() and row[0] not in skippedSources)

    def number(text):
        return int(text.replace("'", ""))

    architectures = compiledArchitectures(spec)
    deferred = {architecture: deferredSkips(spec / "compiled-skips.txt", architecture, architectures)
                for architecture in architectures}
    cut = total(spec / "files.txt", 2, uncompiledSources(spec))
    rows = [TOTALS_ROW.match(line) for line in doc.read_text(encoding="utf-8").splitlines()]
    rows = [row for row in rows if row]
    keys = []
    for row in rows:
        for name in row["targets"].split(", "):
            if name not in TARGETS:
                raise SystemExit(f"{doc}: a totals row names the target '{name}', not one of {sorted(TARGETS)}")
            keys.append((row["layout"], TARGETS[name], row["mode"]))
    expected = [(layout, architecture, mode) for layout in [None, *sorted(GUARD_LAYOUTS)]
                for architecture in architectures for mode in sorted(MODES)]
    if sorted(keys, key=str) != sorted(expected, key=str):
        raise SystemExit(f"{doc}: expected the compiled engine's totals with one row per target and mode, explicit "
                         f"and on guard pages of {sorted(GUARD_LAYOUTS)}; found {sorted(keys, key=str)}")
    explicit = {(TARGETS[name], row["mode"]): number(row["passed"])
                for row in rows if row["layout"] is None for name in row["targets"].split(", ")}
    for row in rows:
        for name in row["targets"].split(", "):
            architecture = TARGETS[name]
            label = f"the {row['layout'] or 'explicit'} {name} {row['mode']} row"
            if number(row["cut"]) != cut or number(row["deferred"]) != deferred[architecture]:
                raise SystemExit(f"{doc}: {label} pins {row['cut']} cut and {row['deferred']} deferred skips, but "
                                 f"files.txt sums to {cut} and compiled-skips.txt to {deferred[architecture]} on "
                                 f"{name}")
            if number(row["failed"]) != 0:
                raise SystemExit(f"{doc}: {label} pins {row['failed']} failed commands")
            passed = explicit[(architecture, row["mode"])]
            if row["layout"] is not None and (row["derived"] is None or number(row["passed"]) != passed):
                raise SystemExit(f"{doc}: {label} must pin the explicit run's {passed} passed commands and its "
                                 "derived commands")


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--check", action="store_true", help="fail unless every derived script is current")
    mode.add_argument("--update", action="store_true", help="rewrite the derived scripts and their oracles")
    parser.add_argument("--spec", type=pathlib.Path, default=ROOT / "tests" / "spec", help="the tests/spec directory")
    parser.add_argument("--wasm-tools", type=pathlib.Path, help="the wasm-tools to use (default: fetched)")
    arguments = parser.parse_args()
    spec = arguments.spec
    rows = readRows(spec)
    if arguments.check:
        stale = []
        for source, path, _ in rows:
            name = pathlib.PurePosixPath(path).name
            committed = spec / "derived" / source / path / f"{name}.wast"
            if not committed.exists() or committed.read_text(encoding="utf-8") != derivedText(spec, source, path):
                stale.append(f"{source} {path}")
        if stale:
            raise SystemExit("derived spec scripts are stale; run scripts/derive-spec-tests.py --update:\n  "
                             + "\n  ".join(stale))
        checkPinnedTotals(spec, ROOT / "docs" / "conformance.md")
        print(f"{len(rows)} derived scripts are current")
        return 0
    sys.dont_write_bytecode = True
    importerSpec = importlib.util.spec_from_file_location("import_spec_tests", SCRIPTS / "import-spec-tests.py")
    importer = importlib.util.module_from_spec(importerSpec)
    importerSpec.loader.exec_module(importer)
    fetchTools = importer.loadFetchTools()
    lock = fetchTools.readLock(importer.LOCK)
    wasmTools = arguments.wasm_tools or fetchTools.ensureWasmTools(importer.LOCK)
    cutFeatures = lock.get("cut.features")
    mismatches = []
    with tempfile.TemporaryDirectory(prefix="isoline-derived-") as temporary:
        temporary = pathlib.Path(temporary)
        for source, path, skips in rows:
            name = pathlib.PurePosixPath(path).name
            script = temporary / "scripts" / source / path / f"{name}.wast"
            script.parent.mkdir(parents=True)
            script.write_text(derivedText(spec, source, path), encoding="utf-8", newline="\n")
            commands, skipped = importer.convert(wasmTools, cutFeatures, script, spec / "derived" / source / path,
                                                 temporary / "json" / source / path, [])
            print(f"derived {source} {path}: {commands} commands, {skipped} skipped")
            if skipped != skips:
                mismatches.append(f"{source} {path}: {skipped} skipped, derived/files.txt pins {skips}")
    if mismatches:
        raise SystemExit("skip counts differ from derived/files.txt:\n  " + "\n  ".join(mismatches))
    return 0


if __name__ == "__main__":
    sys.exit(main())
