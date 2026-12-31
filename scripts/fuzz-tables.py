#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Reads the fuzz tables (docs/fuzzing.md, "The fuzz-target table"), refusing an unknown value by name:

- tests/fuzz/targets.txt: every fuzz target, run configuration and budget, one row per run configuration (P15a D1);
- scripts/build-kinds.txt: each build kind's preset, process cap and timeout factor (P15a D2);
- tests/fuzz/campaign-policy.txt: how a campaign credits its hours (P15a D3).

Each table is whitespace-separated columns with `#` comments; targets.txt and build-kinds.txt name their columns
in their first row. CMake (tests/fuzz/FuzzTargets.cmake) reads targets.txt itself; the workflows read every table
through this script.

    fuzz-tables.py runs --host <uname -m> [--runs <row,...>|all] [--trees <preset,...>|all]

prints the runs .github/workflows/fuzz.yml fuzzes, one line each: name|target|inputs|max-len|lane|asan-options|tree|
libFuzzer flags|seed directories. With --runs all (the smoke run), every row whose smoke column is `run` and whose
hosts hold this host; otherwise the rows named, each of which must run on this host. A run is a row in the first of
its build kinds. `fuzz-tables.py check` loads every table and prints nothing when they are valid."""

import argparse
import json
import pathlib
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
TARGETS = ROOT / "tests" / "fuzz" / "targets.txt"
BUILD_KINDS = ROOT / "scripts" / "build-kinds.txt"
POLICY = ROOT / "tests" / "fuzz" / "campaign-policy.txt"
PRESETS = ROOT / "CMakePresets.json"


class TableError(Exception):
    """A table that does not hold what its columns may: the file, the line and the value, by name."""


# targets.txt's columns, in order (docs/fuzzing.md says what each holds).
TARGET_COLUMNS = (
    "row", "target", "source", "main", "depends", "inputs", "bounds", "kind", "milestone", "feature-set",
    "participants", "lane", "hosts", "build-kinds", "smoke", "max-len", "timeout-s", "rss-mb", "budget-cpu-hours",
    "asan-share", "plateau-edges", "asan-options", "flags", "dictionary", "seeds", "regressions",
)

# The columns that describe the target, not the run: every row of one target agrees on them.
TARGET_LEVEL_COLUMNS = ("source", "main", "depends", "inputs", "bounds", "max-len", "timeout-s")

# The participants a differential row may name (FuzzRowOptions.hpp's ParticipantName rows); `every` is every
# engine of the target, and `-` a target that selects none.
PARTICIPANTS = ("reference", "interpreter", "debug-code", "compiled-explicit", "compiled-guard", "compiled-typed")

# The feature sets a row's modules are generated from (FuzzRowOptions.hpp's FeatureSets), each with the
# participants it allows: None for any, or the ones whose engines run its modules, which the row must name
# (`every` is refused), as the target refuses them at initialization. Adding a feature set is adding a row.
FEATURE_SETS = {
    "full": None,
    "m-contour": None,
    # GC modules (GeneratorMode::GarbageCollection): the engines whose ParticipantNameRow::garbageCollection is
    # Runs, the reference, the fast interpreter on every dispatch (P20 Task 17) and the compiled engine's explicit,
    # guard-page and typed participants (P20b).
    "gc": ("reference", "interpreter", "debug-code", "compiled-explicit", "compiled-guard", "compiled-typed"),
}

# The values each enumerated column may hold.
TARGET_VALUES = {
    "main": ("entry", "component"),
    "bounds": ("explicit", "guard-pages", "-"),
    "kind": ("parser", "host", "differential", "oracle", "canary"),
    "milestone": ("m-contour", "1.0", "p20a", "p20b", "-"),
    "feature-set": (*FEATURE_SETS, "-"),
    "lane": ("deterministic", "production", "t1", "t2", "t2s", "-"),
    "smoke": ("run", "skip"),
}

# The hosts a row runs on, each with the names `uname -m` gives it.
HOSTS = {"x86-64": ("x86_64", "amd64"), "arm64": ("aarch64", "arm64")}

# The numeric columns: those that may also be `-` (no value), and the most each may hold.
TARGET_NUMBERS = {"max-len": (False, None), "timeout-s": (False, None), "rss-mb": (False, None),
                  "budget-cpu-hours": (True, None), "asan-share": (True, 100), "plateau-edges": (True, None)}

# build-kinds.txt's columns, in order.
BUILD_KIND_COLUMNS = ("kind", "preset", "cap-mechanism", "cap-value", "outer-headroom-mb", "timeout-factor")
# How a kind caps one process: as cmake/IsolineCappedTest.cmake does (prlimit's limit, or a sanitizer's options).
CAP_MECHANISMS = ("prlimit", "environment", "-")

# campaign-policy.txt's keys and the values each may hold (None: a positive integer; PRESET_LIST: presets of
# CMakePresets.json, separated by `|`).
PRESET_LIST = "presets"
POLICY_KEYS = {
    "hour-credit": ("per-pair", "every-pair"),
    "checkpoint-percent": None,
    "extension-percent": None,
    "default-plateau-edges": None,
    "replay-presets": PRESET_LIST,
    "corpus-limit-mb": None,
}


def dataLines(text):
    """The lines of a table that hold data, with their line numbers: comments and blank lines dropped."""
    for number, line in enumerate(text.splitlines(), start=1):
        content = line.split("#", 1)[0].strip()
        if content:
            yield number, content.split()


def readColumns(text, name, columns):
    """Reads a table whose first data line names @p columns: a dict per row, with its line number."""
    lines = list(dataLines(text))
    if not lines or tuple(lines[0][1]) != columns:
        found = lines[0][1] if lines else []
        missing = [column for column in columns if column not in found]
        unknown = [column for column in found if column not in columns]
        raise TableError(f"{name}: the header must be the columns {' '.join(columns)}"
                         f" (missing: {' '.join(missing) or 'none'}; unknown: {' '.join(unknown) or 'none'};"
                         f" order as listed)")
    rows = []
    for number, fields in lines[1:]:
        if len(fields) != len(columns):
            raise TableError(f"{name}: line {number}: {len(fields)} fields, {len(columns)} columns")
        row = dict(zip(columns, fields))
        row["line"] = number
        rows.append(row)
    return rows


def refuse(name, row, column, value, allowed):
    raise TableError(f"{name}: line {row['line']}: {column} '{value}' is none of {', '.join(allowed)}")


def checkNumber(name, row, column, allowDash, most):
    value = row[column]
    if allowDash and value == "-":
        return
    if not value.isdigit() or (most is not None and int(value) > most):
        bound = f"0 to {most}" if most is not None else "a whole number"
        raise TableError(f"{name}: line {row['line']}: {column} '{value}' is not {bound}"
                         f"{' or -' if allowDash else ''}")


def loadTargets(text=None, path=TARGETS, kinds=None):
    """Reads targets.txt, or @p text, against the build kinds @p kinds (build-kinds.txt by default)."""
    name = path.name
    rows = readColumns(text if text is not None else path.read_text(encoding="utf-8"), name, TARGET_COLUMNS)
    kinds = kinds if kinds is not None else loadBuildKinds()
    seen = {}
    for row in rows:
        if row["row"] in seen:
            raise TableError(f"{name}: line {row['line']}: row '{row['row']}' twice (first on line {seen[row['row']]})")
        seen[row["row"]] = row["line"]
        for column, allowed in TARGET_VALUES.items():
            if row[column] not in allowed:
                refuse(name, row, column, row[column], allowed)
        for host in row["hosts"].split("|"):
            if host not in HOSTS:
                refuse(name, row, "hosts", host, tuple(HOSTS))
        for kind in row["build-kinds"].split("|"):
            if kind not in kinds:
                refuse(name, row, "build-kinds", kind, tuple(kinds))
        if row["participants"] not in ("-", "every"):
            for participant in row["participants"].split(","):
                if participant not in PARTICIPANTS:
                    refuse(name, row, "participants", participant, ("every", *PARTICIPANTS))
        allowed = FEATURE_SETS.get(row["feature-set"])
        if allowed is not None:
            if row["participants"] == "every":
                raise TableError(f"{name}: line {row['line']}: feature-set '{row['feature-set']}' needs its"
                                 f" participants named, not every: only {', '.join(allowed)} run its modules")
            for participant in row["participants"].split(","):
                if participant != "-" and participant not in allowed:
                    raise TableError(f"{name}: line {row['line']}: participant '{participant}' does not run"
                                     f" feature-set '{row['feature-set']}': only {', '.join(allowed)} do")
        for column, (allowDash, most) in TARGET_NUMBERS.items():
            checkNumber(name, row, column, allowDash, most)
    return rows


def loadBuildKinds(text=None, path=BUILD_KINDS):
    """Reads build-kinds.txt, or @p text: kind -> row."""
    name = path.name
    rows = readColumns(text if text is not None else path.read_text(encoding="utf-8"), name, BUILD_KIND_COLUMNS)
    kinds = {}
    for row in rows:
        if row["kind"] in kinds:
            raise TableError(f"{name}: line {row['line']}: kind '{row['kind']}' twice")
        if row["cap-mechanism"] not in CAP_MECHANISMS:
            refuse(name, row, "cap-mechanism", row["cap-mechanism"], CAP_MECHANISMS)
        checkNumber(name, row, "outer-headroom-mb", False, None)
        checkNumber(name, row, "timeout-factor", False, None)
        if int(row["timeout-factor"]) < 1:
            raise TableError(f"{name}: line {row['line']}: timeout-factor '{row['timeout-factor']}' is below 1")
        kinds[row["kind"]] = row
    return kinds


def loadPolicy(text=None, path=POLICY):
    """Reads campaign-policy.txt, or @p text: key -> value. Every key of POLICY_KEYS must be given once."""
    name = path.name
    policy = {}
    for number, fields in dataLines(text if text is not None else path.read_text(encoding="utf-8")):
        if len(fields) != 2:
            raise TableError(f"{name}: line {number}: '{' '.join(fields)}' is not one key and one value")
        key, value = fields
        if key not in POLICY_KEYS:
            raise TableError(f"{name}: line {number}: key '{key}' is none of {', '.join(POLICY_KEYS)}")
        if key in policy:
            raise TableError(f"{name}: line {number}: key '{key}' twice")
        allowed = POLICY_KEYS[key]
        if allowed == PRESET_LIST:
            presets = buildPresetTargets()
            for preset in value.split("|"):
                if preset not in presets:
                    raise TableError(f"{name}: line {number}: {key} '{preset}' is no build preset")
        elif allowed is None:
            if not value.isdigit() or int(value) == 0:
                raise TableError(f"{name}: line {number}: {key} '{value}' is not a positive whole number")
        elif value not in allowed:
            raise TableError(f"{name}: line {number}: {key} '{value}' is none of {', '.join(allowed)}")
        policy[key] = value
    if text is None:
        missing = [key for key in POLICY_KEYS if key not in policy]
        if missing:
            raise TableError(f"{name}: no {', '.join(missing)}")
    return policy


def sourceSeeds(row):
    """The seed directories of @p row in the source tree (relative to its root); `build:` ones are a build's."""
    if row["seeds"] == "-":
        return []
    return [seed for seed in row["seeds"].split("|") if not seed.startswith("build:")]


def regressionNames(row):
    """The directories under tests/fuzz/regressions/ that @p row starts from and replays: its target's inputs, then
    its own where it has one. The last is where the regression of its findings goes."""
    return [row[column] for column in ("inputs", "regressions") if row[column] != "-"]


def buildPresetTargets():
    """CMakePresets.json's build presets: name -> the targets each builds."""
    presets = json.loads(PRESETS.read_text(encoding="utf-8"))
    return {preset["name"]: preset.get("targets", []) for preset in presets["buildPresets"]}


def hostNamed(machine):
    """The HOSTS row whose names hold @p machine (`uname -m`), or a row's own name."""
    for host, names in HOSTS.items():
        if machine == host or machine in names:
            return host
    raise TableError(f"host '{machine}' is none of {', '.join(HOSTS)}")


# The row flags a target reads (FuzzRowOptions.hpp's FuzzRowFlags), each from its column: a differential target
# (one whose row names participants) every one, and any other target with lanes, the threads target, its lane alone.
ROW_FLAGS = (("-isoline_participants", "participants"), ("-isoline_lane", "lane"),
             ("-isoline_features", "feature-set"))
LANE_FLAG = "-isoline_lane"


def libFuzzerFlags(row):
    """@p row's libFuzzer flags: its -timeout, its own, then its row flags."""
    flags = [f"-timeout={row['timeout-s']}"]
    if row["flags"] != "-":
        flags += row["flags"].split(",")
    flags += [f"{flag}={row[column]}" for flag, column in ROW_FLAGS
              if row[column] != "-" and (flag == LANE_FLAG or row["participants"] != "-")]
    return flags


def dictionaryFlags(row):
    """@p row's -dict, its file from the root of the source tree, where fuzz.yml starts it."""
    return [] if row["dictionary"] == "-" else [f"-dict=tests/fuzz/dictionaries/{row['dictionary']}.dict"]


def runLines(rows, kinds, machine, runs="all", trees="all"):
    """The runs of @p rows fuzz.yml fuzzes on host @p machine: the smoke rows, or the rows @p runs names, of the
    trees @p trees names. One line per run, as the module's docstring says."""
    host = hostNamed(machine)
    byName = {row["row"]: row for row in rows}
    if runs == "all":
        selected = [row for row in rows if row["smoke"] == "run" and host in row["hosts"].split("|")]
    else:
        selected = []
        for name in runs.split(","):
            if name not in byName:
                raise TableError(f"no row '{name}' in targets.txt")
            row = byName[name]
            if host not in row["hosts"].split("|"):
                raise TableError(f"row '{name}' runs on {row['hosts'].replace('|', ', ')}, not on {host}")
            selected.append(row)
    lines = []
    for row in selected:
        tree = kinds[row["build-kinds"].split("|")[0]]["preset"]
        if trees != "all" and tree not in trees.split(","):
            continue
        asan = "" if row["asan-options"] == "-" else row["asan-options"]
        lane = "" if row["lane"] == "-" else row["lane"]
        lines.append("|".join((row["row"], row["target"], row["inputs"], row["max-len"], lane, asan, tree,
                               " ".join([*libFuzzerFlags(row), *dictionaryFlags(row)]), " ".join(sourceSeeds(row)))))
    return lines


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    commands = parser.add_subparsers(dest="command", required=True)
    runs = commands.add_parser("runs", help="the runs fuzz.yml fuzzes on this host")
    runs.add_argument("--host", required=True, help="this host, as `uname -m` names it")
    runs.add_argument("--runs", default="all", help="rows by name, separated by commas; all for the smoke rows")
    runs.add_argument("--trees", default="all", help="presets, separated by commas; all for every one")
    commands.add_parser("check", help="loads every table")
    arguments = parser.parse_args(argv)
    try:
        kinds = loadBuildKinds()
        rows = loadTargets(kinds=kinds)
        loadPolicy()
        if arguments.command == "runs":
            for line in runLines(rows, kinds, arguments.host, arguments.runs or "all", arguments.trees):
                print(line)
    except TableError as error:
        print(f"fuzz-tables.py: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
