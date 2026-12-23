#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Prints the WASI host's packages, interfaces and functions as Markdown tables, from the functions it binds.

    wasi-functions.py [--bound src/isoline/wasi/generated/BoundFunctions.cpp] packages|functions|layer

The source is BoundFunctions.cpp, the generator's manifest of every function the WASI host binds, one row per
(path, direction), which Coverage.witEqualsBound holds equal to the vendored WIT. Its first line names the WASI
releases it was generated from; a path without a version is of the first (WASI 0.3), one of `@<version>` or of
`wasi:io` of the WASI 0.2.9 interfaces D13's exception serves. The tables are generated blocks of the documentation
(scripts/generated-blocks.txt), so that no page types a list of packages or functions by hand:

- packages: per WASI 0.3 package, the interfaces with functions and how many functions it binds (an export and an
  import of one function count twice, as the mechanical 100 % check counts its obligations);
- functions: per WASI 0.3 interface, every function it binds;
- layer: per WASI 0.2.9 interface of D13's exception, every function it binds.

Exit 0: the table is printed; 2: the manifest cannot be read, or holds a row this script cannot place.
Python standard library only.
"""

import argparse
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent

## The manifest, relative to the repository.
BOUND = "src/isoline/wasi/generated/BoundFunctions.cpp"

## A row of the manifest: its path and its direction.
BOUND_ROW = re.compile(r'BoundFunction \{ "(?P<path>[^"]+)", BindingDirection::(?P<direction>Import|Export)')

## The manifest's first line, naming the releases it was generated from, the current one first.
RELEASES = re.compile(r"from WASI v(?P<current>\d+\.\d+\.\d+) \([0-9a-f]+\) and v(?P<layer>\d+\.\d+\.\d+)")

## A bound path: `<package>/<interface>[@<version>]#<function>`.
PATH = re.compile(r"^(?P<package>wasi:[a-z-]+)/(?P<interface>[a-z-]+)(?:@(?P<version>[\d.]+))?#(?P<function>[\w.-]+)$")

## The packages of the layer that have one version only, and so no version in their paths (D13).
UNVERSIONED_LAYER_PACKAGES = ("wasi:io",)

## How an interface's directions read in the packages table: the set of directions -> the words after its name.
DIRECTION_WORDS = {
    frozenset({"import"}): "",
    frozenset({"export"}): " (export)",
    frozenset({"import", "export"}): " (export and import)",
}


class ManifestError(Exception):
    """A manifest this script cannot read: exit status 2."""


def rowsOf(text):
    """The manifest @p text's releases and rows: (current, layer, [(package, interface, function, direction,
    isLayer)])."""
    releases = RELEASES.search(text.splitlines()[0] if text else "")
    if not releases:
        raise ManifestError("the manifest's first line names no `from WASI v<x.y.z> (<commit>) and v<x.y.z>`")
    rows = []
    for match in BOUND_ROW.finditer(text):
        path = PATH.match(match.group("path"))
        if not path:
            raise ManifestError(f"a bound path this script cannot place: {match.group('path')}")
        version = path.group("version")
        if version not in (None, releases.group("layer")):
            raise ManifestError(f"a bound path of a release the manifest does not name: {match.group('path')}")
        isLayer = version is not None or path.group("package") in UNVERSIONED_LAYER_PACKAGES
        rows.append((path.group("package"), path.group("interface"), path.group("function"),
                     match.group("direction").lower(), isLayer))
    if not rows:
        raise ManifestError("the manifest binds no function")
    return releases.group("current"), releases.group("layer"), rows


def grouped(rows, key):
    """@p rows by @p key, in the order of each key's first row."""
    groups = {}
    for row in rows:
        groups.setdefault(key(row), []).append(row)
    return groups


def table(header, lines):
    """A Markdown table of @p header's columns and @p lines' cells."""
    return "\n".join(["| " + " | ".join(header) + " |", "| " + " | ".join("---" for _ in header) + " |",
                      *("| " + " | ".join(cells) + " |" for cells in lines)])


def functionsOf(rows):
    """The functions of @p rows, each once, as code spans."""
    return ", ".join(f"`{function}`" for function in dict.fromkeys(row[2] for row in rows))


def packagesTable(current, layer, rows):
    """Per WASI 0.3 package: its interfaces with functions, and how many functions it binds."""
    del layer
    lines = []
    for package, packageRows in sorted(grouped([row for row in rows if not row[4]], lambda row: row[0]).items()):
        interfaces = grouped(packageRows, lambda row: row[1])
        names = ", ".join(f"`{interface}`{DIRECTION_WORDS[frozenset(row[3] for row in interfaceRows)]}"
                          for interface, interfaceRows in sorted(interfaces.items()))
        lines.append([f"`{package}@{current}`", names, str(len(packageRows))])
    lines.append(["all", "", str(sum(int(line[2]) for line in lines))])
    return table(["Package", "Interfaces with functions", "Functions"], lines)


def interfacesTable(rows, version, title):
    """Per interface of @p rows: every function it binds, each interface named at @p version."""
    lines = [[f"`{package}/{interface}@{version}`", functionsOf(interfaceRows)]
             for (package, interface), interfaceRows
             in sorted(grouped(rows, lambda row: (row[0], row[1])).items())]
    return table([title, "Functions"], lines)


def functionsTable(current, layer, rows):
    """Per WASI 0.3 interface: every function it binds."""
    del layer
    return interfacesTable([row for row in rows if not row[4]], current, "Interface")


def layerTable(current, layer, rows):
    """Per WASI 0.2.9 interface of D13's exception: every function it binds."""
    del current
    return interfacesTable([row for row in rows if row[4]], layer, "Interface")


## The tables this script prints, by name.
TABLES = {"packages": packagesTable, "functions": functionsTable, "layer": layerTable}


def main(arguments=None):
    """Prints one table."""
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--bound", type=pathlib.Path, default=ROOT / BOUND)
    parser.add_argument("table", choices=sorted(TABLES))
    options = parser.parse_args(arguments)
    try:
        print(TABLES[options.table](*rowsOf(options.bound.read_text(encoding="utf-8"))))
    except (OSError, ManifestError) as error:
        print(f"wasi-functions.py: {error}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
