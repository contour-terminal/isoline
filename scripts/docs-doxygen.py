#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Writes the API reference into a built site with the pinned Doxygen, and holds it to the public surface.

Doxygen runs from the repository's root over docs/Doxyfile, whose input is docs/doxygen-surface.cfg
(scripts/docs-surface.py), with the output directory and tag file given on its standard input, so that it never
writes into the tree. Every Doxygen warning fails the run (WARN_AS_ERROR). Then the reference must show exactly the
surface (CHECKS):
- every page the api-names block of website/reference/api-names.md links exists: the API's own classes, and the
  page of every type the API re-exports;
- no class the cfg excludes has a page: no internal helper is documented;
- isoline::config has its page, and so has the C API's isoline.h;
- no page names isoline::cli, isoline::dap, isoline::dwarf, isoline::json, isoline::symbols or isoline::text, which are not part of the API.

Usage: docs-doxygen.py --doxygen <doxygen> --build-dir <configured tree> --site <site directory>
Exit 0: the reference is written and holds; 1: each finding is printed; 2: Doxygen failed.
"""

import argparse
import os
import pathlib
import re
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
SURFACE_CFG = ROOT / "docs" / "doxygen-surface.cfg"
API_NAMES_PAGE = ROOT / "website" / "reference" / "api-names.md"
API_URL = "https://contour-terminal.github.io/isoline/api/"

## Pages the reference must have, and why.
REQUIRED_PAGES = {
    "namespaceisoline_1_1config.html": "isoline::config, from the generated VersionConfig.hpp",
    "isoline_8h.html": "the C API's isoline.h, and the headers it includes beside it (P16 Task 15)",
}

## Names no page of the reference may mention, and why.
FORBIDDEN_NAMES = {
    "isoline::cli": "the command-line tool's code is no part of the API",
    "isoline::dap": "the debug server is a program built on the API, and is no part of it",
    "isoline::dwarf": "the DWARF reader serves the debugger's symbol support, and is no part of the engine's API",
    "isoline::json": "JSON serves the debugger's symbol support, and is no part of the engine's API",
    "isoline::symbols": "the symbol support is no part of the engine's API",
    "isoline::text": "the text format is internal (P16 ruling, 2026-11-27)",
}

PROJECT_VERSION = re.compile(r"\bproject\s*\(\s*isoline\b[^)]*?\bVERSION\s+([0-9.]+)", re.DOTALL)
PRERELEASE = re.compile(r'\bset\s*\(\s*ISOLINE_VERSION_PRERELEASE\s+"([0-9A-Za-z.-]*)"\s*\)')


def doxygenName(qualifiedName):
    """@p qualifiedName as Doxygen escapes it in a file name (CASE_SENSE_NAMES = YES)."""
    return qualifiedName.replace("_", "__").replace("::", "_1_1")


def excludedSymbols(cfg):
    """The EXCLUDE_SYMBOLS of the cfg text @p cfg."""
    match = re.search(r"^EXCLUDE_SYMBOLS\s*=((?:.*\\\n)*.*)$", cfg, re.MULTILINE)
    return match.group(1).replace("\\", " ").split() if match else []


def linkedPages(page):
    """The reference's pages the api-names block of the Markdown @p page links."""
    return sorted(set(re.findall(re.escape(API_URL) + r"([\w.]+\.html)", page)))


def findings(api, cfg, namesPage):
    """What is wrong with the reference written into @p api, against the @p cfg and the api-names @p namesPage."""
    found = [f"{page}: missing, but the api-names block links it"
             for page in linkedPages(namesPage) if not (api / page).is_file()]
    found += [f"{page}: missing ({why})" for page, why in REQUIRED_PAGES.items() if not (api / page).is_file()]
    for symbol in excludedSymbols(cfg):
        for prefix in ("class", "struct", "union", "namespace"):
            page = f"{prefix}{doxygenName(symbol)}.html"
            if (api / page).is_file():
                found.append(f"{page}: documents {symbol}, which the surface excludes")
    for path in sorted(api.glob("*.html")):
        text = path.read_text(encoding="utf-8", errors="replace")
        found += [f"{path.name}: names {name} ({why})" for name, why in FORBIDDEN_NAMES.items()
                  if name in text or doxygenName(name) in path.name]
    return found


def runDoxygen(doxygen, buildDirectory, site):
    """Runs @p doxygen over docs/Doxyfile into @p site/api; returns its completed process."""
    cmakeLists = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
    version = PROJECT_VERSION.search(cmakeLists).group(1)
    prerelease = PRERELEASE.search(cmakeLists)
    if prerelease and prerelease.group(1):
        version += f"-{prerelease.group(1)}"
    overrides = (f"@INCLUDE = docs/Doxyfile\nOUTPUT_DIRECTORY = {site.as_posix()}\n"
                 f"GENERATE_TAGFILE = {(site / 'api' / 'isoline.tag').as_posix()}\n")
    environment = dict(os.environ, ISOLINE_DOCS_BUILD_DIR=buildDirectory.resolve().as_posix(),
                       ISOLINE_VERSION=version)
    return subprocess.run([str(doxygen), "-"], input=overrides, cwd=ROOT, env=environment, capture_output=True,
                          text=True, check=False)


def main(arguments):
    """Writes and checks the reference."""
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--doxygen", type=pathlib.Path, required=True)
    parser.add_argument("--build-dir", type=pathlib.Path, required=True)
    parser.add_argument("--site", type=pathlib.Path, required=True)
    options = parser.parse_args(arguments)
    site = options.site.resolve()
    (site / "api").mkdir(parents=True, exist_ok=True)
    completed = runDoxygen(options.doxygen, options.build_dir, site)
    # A system's libtinfo older than the one the release was linked against says so on every run; that is no
    # warning of Doxygen's.
    messages = [line for line in (completed.stdout + completed.stderr).splitlines()
                if line.strip() and "no version information available" not in line]
    if completed.returncode != 0 or messages:
        print("\n".join(messages) or f"doxygen exited with {completed.returncode}", file=sys.stderr)
        return 2
    found = findings(site / "api", SURFACE_CFG.read_text(encoding="utf-8"),
                     API_NAMES_PAGE.read_text(encoding="utf-8"))
    for item in found:
        print(item, file=sys.stderr)
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
