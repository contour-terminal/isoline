#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Imports wit-parser's ui corpus into tests/wit/corpus/ (P14a Task 5).

wit-parser's own suite (crates/wit-parser/tests/ui at the pinned wasm-tools release) is a set of tests, each a
.wit file or a directory (the directory's .wit files are one package, each entry of its deps/ one more): those
under parse-fail/ must be refused, every other one must resolve, and wit-parser's .wit.json says what each of its
worlds imports and exports. The importer copies every test's .wit files verbatim into corpus/ui/ and turns each
.wit.json into the lines of corpus/MANIFEST, which the C++ runner (tests/wit/CorpusRunner_test.cpp) compares the
reader's worlds with, so the runner reads no JSON:

    pass <test>                       a test that must resolve
    world <namespace:package@version>/<world>
    <import|export> interface <namespace:package@version>/<interface>
    <import|export> name <plain name> <interface|function|type>
    fail <test>                       a test that must be refused

Files other than .wit (the .wat and .wasm tests and dependencies, the .txt a test ignores) are not copied; the
runner's SkipReasons rows name the tests that need them. The source is a wit-parser crate directory, such as
cargo's registry copy:

    tests/wit/import-wit-corpus.py ~/.cargo/registry/src/*/wit-parser-0.263.0
"""

import json
import pathlib
import shutil
import sys

PINNED_VERSION = "0.263.0"  # wit-parser of wasm-tools 1.263.0, pinned apart from the tool (scripts/tools.lock)
DESTINATION = pathlib.Path(__file__).resolve().parent / "corpus"
# The tests' file kinds, as wit-parser's tests/all.rs finds them: every other file is not a test.
TEST_SUFFIXES = (".wit", ".md", ".wat", ".wasm")


def crateVersion(source: pathlib.Path) -> str:
    """The `version` of the crate's Cargo.toml."""
    for line in (source / "Cargo.toml").read_text(encoding="utf-8").splitlines():
        if line.startswith("version = "):
            return line.split("=", 1)[1].strip().strip('"')
    raise SystemExit(f"{source}/Cargo.toml names no version")


def findTests(ui: pathlib.Path) -> list[pathlib.Path]:
    """Every test, as tests/all.rs finds them: entries of ui/ and of ui/parse-fail/, sorted."""
    tests = []
    for directory in (ui, ui / "parse-fail"):
        for entry in directory.iterdir():
            if entry.name == "parse-fail":
                continue
            if entry.is_dir() or entry.suffix in TEST_SUFFIXES:
                tests.append(entry)
    return sorted(tests)


def qualifiedPackage(package: dict) -> str:
    """A package's name as wit-parser's JSON spells it: `namespace:name@version`."""
    return package["name"]


def manifestOf(name: str, document: dict) -> list[str]:
    """The MANIFEST lines of one resolving test, from its .wit.json."""
    packages = document["packages"]
    interfaces = document["interfaces"]
    lines = [f"pass {name}"]
    for world in document["worlds"]:
        lines.append(f"world {qualifiedPackage(packages[world['package']])}/{world['name']}")
        for direction, entries in (("import", world["imports"]), ("export", world["exports"])):
            for key, item in entries.items():
                if key.startswith("interface-"):
                    interface = interfaces[int(key.removeprefix("interface-"))]
                    package = qualifiedPackage(packages[interface["package"]])
                    lines.append(f"{direction} interface {package}/{interface['name']}")
                else:
                    (kind,) = item.keys()
                    lines.append(f"{direction} name {key} {kind}")
    return lines


def copyWit(test: pathlib.Path, target: pathlib.Path) -> None:
    """Copies a test's .wit files, a directory's recursively, keeping their paths."""
    if test.is_file():
        if test.suffix == ".wit":
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(test, target)
        return
    for path in sorted(test.rglob("*.wit")):
        destination = target / path.relative_to(test)
        destination.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(path, destination)


def main(arguments: list[str]) -> int:
    if len(arguments) != 1:
        print(__doc__, file=sys.stderr)
        return 2
    source = pathlib.Path(arguments[0])
    version = crateVersion(source)
    if version != PINNED_VERSION:
        print(f"wit-parser {version} is not the pinned {PINNED_VERSION}", file=sys.stderr)
        return 1
    ui = source / "tests" / "ui"
    if (DESTINATION / "ui").exists():
        shutil.rmtree(DESTINATION / "ui")
    lines = [
        f"# wit-parser {PINNED_VERSION} tests/ui, imported by tests/wit/import-wit-corpus.py. Do not edit.",
    ]
    for test in findTests(ui):
        name = test.relative_to(ui).as_posix()
        copyWit(test, DESTINATION / "ui" / name)
        if name.startswith("parse-fail/"):
            lines.append(f"fail {name}")
            continue
        # tests/all.rs: "foo.wit" and the directory "foo" => "foo.wit.json".
        document = json.loads(test.with_suffix(".wit.json").read_text(encoding="utf-8"))
        lines.extend(manifestOf(name, document))
    shutil.copyfile(source / "LICENSE-APACHE", DESTINATION / "LICENSE-APACHE")
    (DESTINATION / "MANIFEST").write_text("\n".join(lines) + "\n", encoding="utf-8")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
