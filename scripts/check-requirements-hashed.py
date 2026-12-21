#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Holds a pip requirements file to pinning every package exactly and by hash.

The website's toolchain (scripts/site-requirements.txt) is installed with `pip install --require-hashes --no-deps`, so
each package it needs, transitive ones included, must be a line of its own: `name==version`, an optional environment
marker, and at least one `--hash=sha256:<64 hex digits>`. Anything else is a finding, before pip ever sees it.

Usage: check-requirements-hashed.py <requirements.txt>
Exit 0: every line is pinned and hashed; 1: each finding is printed as <file>:<line>: <what>.
"""

import pathlib
import re
import sys

PIN = re.compile(r"^(?P<name>[A-Za-z0-9][A-Za-z0-9._-]*)==(?P<version>[A-Za-z0-9.+!_-]+)\s*(?:;[^\\]*?)?$")
HASH = re.compile(r"^--hash=sha256:[0-9a-f]{64}$")


def requirements(text):
    """The logical lines of @p text as (first line number, text), comments and backslash continuations resolved."""
    logical, start, parts = [], None, []
    for number, line in enumerate(text.splitlines(), 1):
        stripped = line.split(" #", 1)[0].strip() if not line.lstrip().startswith("#") else ""
        if not stripped and not parts:
            continue
        start = start or number
        continued = stripped.endswith("\\")
        parts.append(stripped.rstrip("\\").strip())
        if not continued:
            logical.append((start, " ".join(part for part in parts if part)))
            start, parts = None, []
    if parts:
        logical.append((start, " ".join(part for part in parts if part)))
    return logical


def findingsOf(name, text):
    """The findings of the requirements file @p text, called @p name."""
    findings, seen = [], {}
    lines = requirements(text)
    for number, requirement in lines:
        words = requirement.split(" --")
        pin, options = words[0].strip(), ["--" + word.strip() for word in words[1:]]
        match = PIN.match(pin)
        if not match:
            findings.append(f"{name}:{number}: not pinned with ==: {pin}")
            continue
        package = match.group("name").lower().replace("_", "-")
        if package in seen and ";" not in pin:
            findings.append(f"{name}:{number}: {package} is pinned twice (also line {seen[package]})")
        seen.setdefault(package, number)
        hashes = [option for option in options if option.startswith("--hash=")]
        if not hashes:
            findings.append(f"{name}:{number}: {package} has no --hash")
        findings += [f"{name}:{number}: {package}: not a sha256 hash: {value}"
                     for value in hashes if not HASH.match(value)]
        findings += [f"{name}:{number}: {package}: option not allowed: {value}"
                     for value in options if not value.startswith("--hash=")]
    if not lines:
        findings.append(f"{name}: no requirement")
    return findings


def main(arguments):
    """Checks the file named by @p arguments."""
    if len(arguments) != 1:
        print(__doc__.strip().splitlines()[-2], file=sys.stderr)
        return 2
    path = pathlib.Path(arguments[0])
    findings = findingsOf(path.as_posix(), path.read_text(encoding="utf-8"))
    for finding in findings:
        print(finding, file=sys.stderr)
    return 1 if findings else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
