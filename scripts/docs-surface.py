#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Writes what the API reference documents from the module's own surface, so that the reference shows exactly the
public API: no internal helper, and every type the API re-exports (C2 and D5 of the P16 plan).

It walks the header set once, with the export lint's walk (walkSurface() of check-module-exports.py), and writes:
- docs/doxygen-surface.cfg, which docs/Doxyfile includes: INPUT, the headers that declare a public name and those
  that declare what a public using-declaration re-exports; EXCLUDE_SYMBOLS, every other name those headers declare
  in an internal namespace, a whole namespace where it holds nothing re-exported;
- the api-names block of website/reference/api-names.md: each public name and its page in the reference, a
  re-exported name the page of what it re-exports.
The cfg's INPUT also holds the C API (P16 Task 15): isoline.h and every header of its own directory it includes, which
are no part of the module's walk; wasm.h, which it includes from the vendored wasm-c-api, is upstream's, and the
reference's page links upstream for it instead.
Some of those headers are generated into the build tree (isoline::config's VersionConfig.hpp among them): the cfg
names them under $(ISOLINE_DOCS_BUILD_DIR), which Doxygen reads from the environment, so that the cfg is the same
for every build tree.

Usage: docs-surface.py --manifest <isoline.surface.json> --clang <clang++> --work-directory <dir> (--write | --check)
                       [--build-dir <dir>]
Exit 0: written, or current; 1: --check found a difference; 2: the walk failed.
"""

import argparse
import importlib.util
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
SPEC = importlib.util.spec_from_file_location("checkModuleExports", ROOT / "scripts" / "check-module-exports.py")
lint = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(lint)

## Where the outputs go, relative to the repository.
SURFACE_CFG = "docs/doxygen-surface.cfg"
API_NAMES_PAGE = "website/reference/api-names.md"
API_NAMES_BLOCK = "api-names"

## The environment variable Doxygen reads the build tree from, for the headers generated there.
BUILD_DIR_VARIABLE = "ISOLINE_DOCS_BUILD_DIR"

## Where the reference is published: the site's /api/ (docs/Doxyfile's HTML_OUTPUT).
API_URL = "https://contour-terminal.github.io/isoline/api/"

## The C API's umbrella header, relative to the repository, and the include directory its includes are spelled from.
C_API_HEADER = "src/isoline/c/isoline.h"
C_API_INCLUDE_DIRECTORY = "src"

## An include of another header of the C API, `#include <isoline/c/<name>.h>`.
C_API_INCLUDE = re.compile(r"^[ \t]*#[ \t]*include[ \t]*<(isoline/c/[^>/]+\.h)>", re.MULTILINE)

## The page Doxygen writes for each class key; every other declaration is documented on its namespace's page.
COMPOUND_PREFIXES = {"class": "class", "struct": "struct", "union": "union"}


class SurfaceFileVisitor(lint.SurfaceVisitor):
    """Collects, from the one walk, what the reference documents and what it leaves out."""

    def __init__(self):
        # Public qualified name -> (declaring header, class key or None).
        self.public = {}
        # Exported qualified name -> the target ids it names.
        self.reexports = {}
        # (qualified name, file) of the declarations of internal namespaces.
        self.internal = []

    def onDeclaration(self, node, qualifiedName, header, isDefinition):
        """Records a public name and its header; a definition's header wins over a declaration's."""
        if node.get("kind") == "UsingDecl":
            return
        known = self.public.get(qualifiedName)
        if known is None or isDefinition:
            # A class only declared here has no page of its own: Doxygen documents definitions.
            self.public[qualifiedName] = (header, lint.classKey(node) if isDefinition else None)

    def onInternalDeclaration(self, node, qualifiedName, file):
        """Records an internal name and where it is declared."""
        self.internal.append((qualifiedName, file))

    def onUsingTarget(self, usingNode, qualifiedName, target):
        """Records what a public using-declaration re-exports."""
        if target is not None:
            self.reexports.setdefault(qualifiedName, []).append(target.id)


def doxygenName(qualifiedName):
    """@p qualifiedName as Doxygen escapes it in a file name (CASE_SENSE_NAMES = YES)."""
    return qualifiedName.replace("_", "__").replace("::", "_1_1")


def pageOf(qualifiedName, tag):
    """The reference's page of @p qualifiedName, a class of key @p tag, or a declaration of its namespace."""
    if tag in COMPOUND_PREFIXES:
        return f"{COMPOUND_PREFIXES[tag]}{doxygenName(qualifiedName)}.html"
    namespace = qualifiedName.rpartition("::")[0]
    return f"namespace{doxygenName(namespace)}.html"


def relative(path, root, buildDirectory=None):
    """@p path as the cfg names it: relative to @p root, or under $(ISOLINE_DOCS_BUILD_DIR) where it is in
    @p buildDirectory, with forward slashes; None for a file outside both."""
    resolved = pathlib.Path(path).resolve()
    for base, prefix in ((buildDirectory, f"$({BUILD_DIR_VARIABLE})/"), (root, "")):
        if base is None:
            continue
        try:
            return prefix + resolved.relative_to(pathlib.Path(base).resolve()).as_posix()
        except ValueError:
            continue
    return None


def surfaceOf(visitor, index, root, buildDirectory=None, publicNamespaces=()):
    """The cfg's INPUT and EXCLUDE_SYMBOLS, and the api-names rows, from a walk's @p visitor and @p index; no
    namespace of @p publicNamespaces is excluded whole."""
    inputs = {relative(header, root, buildDirectory) for header, _ in visitor.public.values() if header}
    targets, rows = {}, []
    for name, (_, tag) in sorted(visitor.public.items()):
        rows.append((name, pageOf(name, tag), None))
    for name, ids in sorted(visitor.reexports.items()):
        records = [record for nodeId in ids for record in index.redeclarations(nodeId)]
        for record in records:
            targets[record.qualifiedName] = record
            inputs.add(relative(record.file, root, buildDirectory) if record.file else None)
        first = next((record for record in records if record.tag and record.isDefinition),
                     records[0] if records else None)
        if first is not None:
            tag = first.tag if first.isDefinition else None
            rows.append((name, pageOf(first.qualifiedName, tag), first.qualifiedName))
    inputs.discard(None)
    namespacesWithTargets = {prefix for name in targets
                             for prefix in ("::".join(name.split("::")[:depth])
                                            for depth in range(1, name.count("::") + 1))}
    namespacesWithTargets |= set(publicNamespaces)
    excluded = set()
    for name, file in visitor.internal:
        if name in targets or file is None or relative(file, root, buildDirectory) not in inputs:
            continue
        # The outermost namespace below one that holds a target: all of it, where it holds none.
        parts = name.split("::")
        cut = next((depth for depth in range(2, len(parts))
                    if "::".join(parts[:depth]) not in namespacesWithTargets), len(parts))
        excluded.add("::".join(parts[:cut]))
    return sorted(inputs), sorted(excluded), sorted(rows)


def cApiHeaders(root):
    """C_API_HEADER and every header of its directory it includes, transitively, as the cfg names them (relative to
    @p root); none where @p root has no C API."""
    found, pending = set(), [C_API_HEADER]
    while pending:
        header = pending.pop()
        path = root / header
        if header in found or not path.is_file():
            continue
        found.add(header)
        pending += [f"{C_API_INCLUDE_DIRECTORY}/{name}"
                    for name in C_API_INCLUDE.findall(path.read_text(encoding="utf-8"))]
    return sorted(found)


def renderCfg(inputs, excluded):
    """The text of docs/doxygen-surface.cfg."""
    lines = ["# The public surface the API reference documents (docs/Doxyfile includes it), generated by",
             "# scripts/docs-surface.py --write from the isoline module's header set: do not edit it.", ""]
    for key, values in (("INPUT", inputs), ("EXCLUDE_SYMBOLS", excluded)):
        lines.append(f"{key} = \\" if values else f"{key} =")
        lines += [f"    {value}" + (" \\" if index < len(values) - 1 else "") for index, value in enumerate(values)]
        lines.append("")
    return "\n".join(lines)


def renderNames(rows):
    """The lines of the api-names block."""
    lines = ["| Name | Its page in the reference |", "|---|---|"]
    for name, page, target in rows:
        shown = f"`{target}`" if target else "its own"
        lines.append(f"| `{name}` | [{shown}]({API_URL}{page}) |")
    return lines


def withBlock(text, block, lines):
    """@p text with the lines between @p block's markers replaced by @p lines."""
    begin, end = f"<!-- {block}:begin -->", f"<!-- {block}:end -->"
    head, separator, rest = text.partition(begin)
    if not separator or end not in rest:
        raise ValueError(f"no {block} markers")
    return head + begin + "\n" + "\n".join(lines) + "\n" + end + rest.partition(end)[2]


def outputs(manifestPath, clang, workDirectory, root, buildDirectory):
    """What --write writes: path (relative to @p root) -> text."""
    manifest = lint.readManifest(manifestPath)
    visitor = SurfaceFileVisitor()
    _, index = lint.walkSurface(manifest, clang, workDirectory, lint.DUMP_SIZE_LIMIT_BYTES, visitor)
    inputs, excluded, rows = surfaceOf(visitor, index, root, buildDirectory, manifest.namespaces)
    inputs = sorted(set(inputs) | set(cApiHeaders(root)))
    page = (root / API_NAMES_PAGE).read_text(encoding="utf-8")
    return {SURFACE_CFG: renderCfg(inputs, excluded), API_NAMES_PAGE: withBlock(page, API_NAMES_BLOCK,
                                                                                 renderNames(rows))}


def main(arguments):
    """Writes or checks the outputs, or renders the version header."""
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--manifest", type=pathlib.Path)
    parser.add_argument("--clang")
    parser.add_argument("--work-directory", type=pathlib.Path)
    parser.add_argument("--root", type=pathlib.Path, default=ROOT)
    parser.add_argument("--build-dir", type=pathlib.Path,
                        help="the build tree of the manifest (default: the manifest's directory's parent)")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--write", action="store_true")
    mode.add_argument("--check", action="store_true")
    options = parser.parse_args(arguments)
    root = options.root
    if not (options.manifest and options.clang and options.work_directory and (options.write or options.check)):
        parser.error("--manifest, --clang, --work-directory and --write or --check go together")
    options.work_directory.mkdir(parents=True, exist_ok=True)
    try:
        buildDirectory = options.build_dir or options.manifest.resolve().parent.parent
        written = outputs(options.manifest, options.clang, options.work_directory, root, buildDirectory)
    except (lint.ToolError, ValueError) as error:
        print(f"docs-surface: {error}", file=sys.stderr)
        return 2
    stale = []
    for path, text in written.items():
        current = (root / path).read_text(encoding="utf-8") if (root / path).exists() else None
        if current == text:
            continue
        if options.write:
            (root / path).write_text(text, encoding="utf-8")
        else:
            stale.append(path)
    for path in stale:
        print(f"{path}: not what the surface gives; run scripts/docs-surface.py --write", file=sys.stderr)
    return 1 if stale else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
