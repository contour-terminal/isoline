#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Checks that docs/conformance.md lists exactly what the imported spec suites exclude, skip and leave pending.

The block between `<!-- exclusions:begin -->` and `<!-- exclusions:end -->` holds one line per
excluded file, `<source> <path>: <reason>`, from the `exclude` rows of tests/spec/files.txt. The core
suites cut nothing (the oracle validates with GC and threads on), so the only `skip` entries of an imported
.oracle are those of the commands that wait for a proposal Isoline does not run yet (the importer's
UNRUNNABLE rows), and any other skip fails the check. The block between `<!-- unrunnable:begin -->` and
`<!-- unrunnable:end -->` counts them per file: the modules loaded only, its `unrunnable` entries, and the
skips of the commands that use them, `<source> <path>: <n> skipped, <m> loaded only, <feature>: runs from
<task>`. The block between `<!-- pending:begin -->` and `<!-- pending:end -->` holds one line per file with
pending commands, `<source> <path>: reference <n>, interpreter <n>`, from the `pending` counts of files.txt:
what each engine refuses for work a later P20 task does. `--gate` refuses any pending count, as P20 Task
19's gate does. The block between `<!-- selections:begin -->` and `<!-- selections:end -->` lists the files
tests/spec/selections.txt imports in part, `<source> <path>: lines <line>…`. The block between
`<!-- divergences:begin -->` and
`<!-- divergences:end -->` holds one line per expected divergence, a `message` entry of an .oracle,
`<source> <path>:<wast line>: <Isoline's message>`, and the block between
`<!-- parity-divergences:begin -->` and `<!-- parity-divergences:end -->` one line per `parity` entry,
`<source> <path>:<wast line>: 0x<offset> sha256:<digest> <reason>`. The component suites of
tests/component-files.txt have blocks of their own: `component-exclusions` (`<source> <path>: <reason>`),
`component-skips` (`<source> <path>: <count> × <reason>`, every skip by file and reason but the recorded
ones), `component-recorded-skips` (`<source> <path>:<wast line>: <reason>`, those tests/component-skips.txt
records) and `component-divergences` (`<source> <path>:<wast line>: <kind> <value>`). The lines are sorted
by source, path and wast line (or reason). The check fails, printing a diff, when a block differs from what the data says;
--update rewrites the blocks.

Usage: python3 -I scripts/check-conformance.py [--root <repository>] [--update] [--gate]
"""

import argparse
import difflib
import importlib.util
import pathlib
import re
import sys

SCRIPTS = pathlib.Path(__file__).resolve().parent

# The generated blocks, by name: the markers `<!-- <name>:begin -->` and `<!-- <name>:end -->`.
EXCLUSIONS = "exclusions"
PENDING = "pending"
UNRUNNABLE_BLOCK = "unrunnable"
SELECTIONS = "selections"
DIVERGENCES = "divergences"
PARITY_DIVERGENCES = "parity-divergences"
COMPONENT_EXCLUSIONS = "component-exclusions"
COMPONENT_SKIPS = "component-skips"
COMPONENT_RECORDED = "component-recorded-skips"
COMPONENT_DIVERGENCES = "component-divergences"
BLOCKS = (EXCLUSIONS, UNRUNNABLE_BLOCK, PENDING, SELECTIONS, DIVERGENCES, PARITY_DIVERGENCES, COMPONENT_EXCLUSIONS,
          COMPONENT_SKIPS, COMPONENT_RECORDED, COMPONENT_DIVERGENCES)

# The reasons of the component suites' recorded skips (tests/component-skips.txt), each listed by its line;
# every other reason is listed by how many commands of a file it skips.
RECORDED_PREFIXES = ("oracle unavailable since ", "wasmtime restriction (restrictions.wast:",
                     "diverges from CM pin (definitions.py:")

# The skip reasons the importer writes: a root, `<reason> (wast line M)`, and a command that uses a
# skipped module, `<reason> (root wast line N; wast line M)`.
SKIP_REASON = re.compile(r"^(?P<reason>.*) \((?:root wast line (?P<root>\d+); )?wast line (?P<line>\d+)\)$")


def begin(name):
    return f"<!-- {name}:begin -->"


def end(name):
    return f"<!-- {name}:end -->"


def loadImporter():
    """Loads import-spec-tests.py by path, for its files.txt reader: its name is no module name."""
    sys.dont_write_bytecode = True  # leave no __pycache__ in the source tree
    spec = importlib.util.spec_from_file_location("import_spec_tests", SCRIPTS / "import-spec-tests.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def oracleEntries(oracle, kind):
    """The (wast line, hex value) of each entry of one kind of one .oracle manifest,
    `<ordinal> <line> <kind> <hex value>`."""
    entries = []
    for line in oracle.read_text(encoding="utf-8").splitlines():
        fields = line.split(" ")
        if len(fields) == 4 and fields[2] == kind:
            entries.append((int(fields[1]), fields[3]))
    return entries


def unrunnableCounts(path, reasons, prefixes, refusal):
    """How many of the hex-encoded reasons of the oracle at path start with each of prefixes, the importer's
    UNRUNNABLE rows: {prefix: count}. Fails the check on a reason without its wast line, or of no such row,
    which the importer writes no other of: refusal(line, reason) says what is wrong with it."""
    counts = {}
    for reason in reasons:
        reason = bytes.fromhex(reason).decode("utf-8")
        match = SKIP_REASON.match(reason)
        if match is None:
            raise SystemExit(f"{path}: a skip without its wast line: {reason}")
        prefix = next((prefix for prefix in prefixes if match["reason"].startswith(f"{prefix}: ")), None)
        if prefix is None:
            raise SystemExit(f"{path}: {refusal(match['line'], reason)}")
        counts[prefix] = counts.get(prefix, 0) + 1
    return counts


def pendingLine(row, engines):
    """The pending block's line of a files.txt row with pending commands: each engine's count, in order."""
    counts = ", ".join(f"{engine} {row.pending.get(engine, 0)}" for engine in engines)
    return f"{row.source} {row.path}: {counts}"


# The divergence entries of an .oracle manifest, each listed in the block of its kind.
DIVERGENCE_BLOCKS = {"message": DIVERGENCES, "parity": PARITY_DIVERGENCES}


def generated(spec):
    """Each block's lines for the suites imported under spec, the tests/spec directory, in order."""
    entries = {name: [] for name in BLOCKS}
    importer = loadImporter()
    prefixes = [row.prefix() for row in importer.UNRUNNABLE]
    for (source, path), lines in importer.readSelections(spec / importer.SELECTIONS).items():
        entries[SELECTIONS].append(((source, path, 0),
                                    f"{source} {path}: lines {' '.join(str(line) for line in sorted(lines))}"))
    for row in importer.readFiles(spec / "files.txt"):
        if row.pending:
            entries[PENDING].append(((row.source, row.path, 0), pendingLine(row, importer.PENDING_ENGINES)))
        if row.exclude is not None:
            entries[EXCLUSIONS].append(((row.source, row.path, 0), f"{row.source} {row.path}: {row.exclude}"))
            continue
        oracle = (row.directory(spec) / pathlib.PurePosixPath(row.path).name).with_suffix(".oracle")
        for kind, name in DIVERGENCE_BLOCKS.items():
            for line, value in oracleEntries(oracle, kind):
                entries[name].append(((row.source, row.path, line),
                                      f"{row.source} {row.path}:{line}: {bytes.fromhex(value).decode('utf-8')}"))
        skipped = unrunnableCounts(oracle, [reason for _, reason in oracleEntries(oracle, "skip")], prefixes,
                                   lambda line, reason: f"a skip of wast line {line}, which no importer writes: {reason}")
        loaded = unrunnableCounts(oracle, [reason for _, reason in oracleEntries(oracle, "unrunnable")], prefixes,
                                  lambda line, reason: f"a module loaded only for no pending proposal: {reason}")
        for prefix in prefixes:
            if prefix in skipped or prefix in loaded:
                entries[UNRUNNABLE_BLOCK].append(((row.source, row.path, prefixes.index(prefix)),
                                                  f"{row.source} {row.path}: {skipped.get(prefix, 0)} skipped, "
                                                  f"{loaded.get(prefix, 0)} loaded only, {prefix}"))
    generatedComponents(spec.parent, entries)
    return {name: [text for _, text in sorted(lines)] for name, lines in entries.items()}


def generatedComponents(tests, entries):
    """Adds the component suites' lines (tests/component-files.txt) to entries: their exclusions, their skips
    by file and reason, their recorded skips by line, and their message and parity divergences."""
    files = tests / "component-files.txt"
    if not files.exists():
        return
    for row in loadImporter().readComponentFiles(files):
        if row.exclude is not None:
            entries[COMPONENT_EXCLUSIONS].append(((row.source, row.path, 0), f"{row.source} {row.path}: {row.exclude}"))
            continue
        oracle = (row.directory(tests) / pathlib.PurePosixPath(row.path).name).with_suffix(".oracle")
        counts = {}
        for line, value in oracleEntries(oracle, "skip"):
            reason = bytes.fromhex(value).decode("utf-8")
            if reason.startswith(RECORDED_PREFIXES):
                entries[COMPONENT_RECORDED].append(((row.source, row.path, line), f"{row.source} {row.path}:{line}: {reason}"))
            else:
                counts[reason] = counts.get(reason, 0) + 1
        for reason, count in counts.items():
            entries[COMPONENT_SKIPS].append(((row.source, row.path, reason), f"{row.source} {row.path}: {count} × {reason}"))
        for kind in ("message", "parity"):
            for line, value in oracleEntries(oracle, kind):
                entries[COMPONENT_DIVERGENCES].append(((row.source, row.path, line),
                    f"{row.source} {row.path}:{line}: {kind} {bytes.fromhex(value).decode('utf-8')}"))


def block(lines):
    """The text between the markers: the lines in a fenced block, so that Markdown keeps them apart."""
    return "\n```text\n" + "".join(f"{line}\n" for line in lines) + "```\n"


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--root", type=pathlib.Path, default=SCRIPTS.parent, help="the repository root")
    parser.add_argument("--update", action="store_true", help="rewrite the block instead of checking it")
    parser.add_argument("--gate", action="store_true",
                        help="also refuse any pending command, as P20 Task 19's gate does")
    arguments = parser.parse_args(argv)

    doc = arguments.root / "docs" / "conformance.md"
    text = doc.read_text(encoding="utf-8")
    wanted = generated(arguments.root / "tests" / "spec")
    if arguments.gate and wanted[PENDING]:
        print("pending commands are refused at the gate; every engine must run every command:")
        sys.stdout.writelines(f"  {line}\n" for line in wanted[PENDING])
        return 1
    differences = []
    for name in BLOCKS:
        start = text.find(begin(name))
        stop = text.find(end(name))
        if start < 0 or stop < start:
            raise SystemExit(f"{doc}: expected the markers {begin(name)} and then {end(name)}")
        start += len(begin(name))
        current = text[start:stop]
        expected = block(wanted[name])
        if current != expected:
            differences.extend(difflib.unified_diff(current.splitlines(keepends=True),
                                                    expected.splitlines(keepends=True),
                                                    f"{doc} {name} (committed)",
                                                    f"{doc} {name} (from the imported suites)"))
            text = text[:start] + expected + text[stop:]
    if not differences:
        return 0
    if arguments.update:
        doc.write_text(text, encoding="utf-8", newline="\n")
        print(f"{doc}: generated blocks updated")
        return 0
    sys.stdout.writelines(differences)
    print(f"{doc}: the generated blocks differ from the imported suites; run scripts/check-conformance.py --update")
    return 1


if __name__ == "__main__":
    sys.exit(main())
