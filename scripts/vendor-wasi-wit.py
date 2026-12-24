#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Vendors the pinned WASI WIT into wit/wasi/<release>/, and checks the vendored copies.

Each vendored release is a row of RELEASES: its lock prefix in scripts/tools.lock and the files it takes.
The WIT is WebAssembly/WASI's `proposals/<package>/wit/*.wit` at the commit the lock pins
(`<prefix>.commit`), read from GitHub's archive of that commit, whose SHA-256 the lock records too
(`<prefix>.source.sha256`): an archive of any other bytes is refused before anything is read from it.
Every file taken is copied verbatim (deps.toml and deps.lock are wit-deps' bookkeeping and are not), and
MANIFEST lists each copied file's SHA-256, one `<sha256>  <package>/<file>` line per file, sorted.

  - `wasi-wit`: WASI 0.3, every `.wit` file of every package.
  - `wasi-wit-p2`: WASI 0.2.9, only the files of the interfaces wasip3 toolchains still link (D13's
    exception, docs/conformance.md): wasi:io/{error,poll,streams}, wasi:clocks/monotonic-clock and
    wasi:cli/{environment,exit,stdin,stdout,stderr,terminal-*}. A file leaves the row once no toolchain
    links its interfaces, and the row goes with its last file. wasi:cli declares its package only in
    command.wit and imports.wit, whose worlds name packages this row does not take, so the row's one
    file not copied is `cli/package.wit`, written by the script: the declaration alone, a header comment
    saying so (PACKAGE_DECLARATIONS).

Usage: python3 -I scripts/vendor-wasi-wit.py --vendor [--release <prefix> --archive <path>]
    Downloads each pinned archive (or reads the one given for one release), verifies it, and rewrites the
    vendored tree.
       python3 -I scripts/vendor-wasi-wit.py --check
    Fails unless every MANIFEST row of every release matches its file and no .wit file under a tree is
    unlisted (the CTest `wasi-wit-vendored-copy`, label lint). Needs no network.
"""

import argparse
import hashlib
import importlib.util
import pathlib
import shutil
import sys
import tarfile
import tempfile

SCRIPTS = pathlib.Path(__file__).resolve().parent
ROOT = SCRIPTS.parent
LOCK = SCRIPTS / "tools.lock"

# The packages of WASI 0.3, one directory each under the release directory.
PACKAGES = ("cli", "clocks", "filesystem", "http", "random", "sockets")

# Every vendored release: its lock prefix, and the `<package>/<file>` paths it takes, or None for every .wit
# file of PACKAGES.
RELEASES = (
    ("wasi-wit", None, {}),
    (
        "wasi-wit-p2",
        (
            "cli/environment.wit",
            "cli/exit.wit",
            "cli/stdio.wit",
            "cli/terminal.wit",
            "clocks/monotonic-clock.wit",
            "io/error.wit",
            "io/poll.wit",
            "io/streams.wit",
        ),
        {"cli": "wasi:cli@0.2.9"},
    ),
)

# The text of a package declaration the script writes for a package whose files it takes declare none.
PACKAGE_DECLARATION = """// Written by scripts/vendor-wasi-wit.py, not copied: upstream declares this package in files whose worlds
// name packages not vendored here (D13's exception, docs/conformance.md).
package {name};
"""


def loadFetchTools():
    """Loads fetch-tools.py by path: its name is not an importable module name."""
    sys.dont_write_bytecode = True  # leave no __pycache__ in the source tree
    spec = importlib.util.spec_from_file_location("fetch_tools", SCRIPTS / "fetch-tools.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def treeOf(lock, prefix="wasi-wit", root=ROOT):
    """The vendored tree of the release @p prefix pins: wit/wasi/<release>/."""
    return root / "wit" / "wasi" / lock[f"{prefix}.release"]


def digestOf(data):
    return hashlib.sha256(data).hexdigest()


def readManifest(tree):
    """The MANIFEST's rows as {relative path: sha256}; a malformed line is an error naming it."""
    rows = {}
    manifest = tree / "MANIFEST"
    for number, line in enumerate(manifest.read_text(encoding="utf-8").splitlines(), 1):
        digest, separator, path = line.partition("  ")
        if not separator or len(digest) != 64 or any(c not in "0123456789abcdef" for c in digest) or not path:
            raise ValueError(f"{manifest}:{number}: expected `<sha256>  <path>`")
        if path in rows:
            raise ValueError(f"{manifest}:{number}: {path} listed twice")
        rows[path] = digest
    return rows


def check(tree):
    """The findings of the vendored copy against its MANIFEST: an empty list when it is exact."""
    try:
        rows = readManifest(tree)
    except (OSError, ValueError) as error:
        return [str(error)]
    findings = []
    for path, digest in sorted(rows.items()):
        file = tree / path
        if not file.is_file():
            findings.append(f"{path}: listed in MANIFEST but missing")
        elif digestOf(file.read_bytes()) != digest:
            findings.append(f"{path}: differs from its MANIFEST digest")
    for file in sorted(tree.rglob("*.wit")):
        path = file.relative_to(tree).as_posix()
        if path not in rows:
            findings.append(f"{path}: not listed in MANIFEST")
    return findings


def witMembersOf(archive, files=None):
    """The archive's vendored members as {<package>/<file>: bytes}: proposals/<package>/wit/*.wit, of
    PACKAGES when @p files is None, else exactly @p files."""
    members = {}
    with tarfile.open(archive, "r:gz") as stream:
        for member in stream.getmembers():
            parts = pathlib.PurePosixPath(member.name).parts
            # <archive root>/proposals/<package>/wit/<file>.wit
            if not (
                member.isfile()
                and len(parts) == 5
                and parts[1] == "proposals"
                and parts[3] == "wit"
                and parts[4].endswith(".wit")
            ):
                continue
            path = f"{parts[2]}/{parts[4]}"
            if (parts[2] in PACKAGES) if files is None else (path in files):
                members[path] = stream.extractfile(member).read()
    return members


def vendor(archive, tree, expectedDigest, files=None, declarations=None):
    """Rewrites @p tree from @p archive (only @p files, unless None), refusing an archive whose SHA-256 is
    not @p expectedDigest; writes `<package>/package.wit` for each of @p declarations ({package: name})."""
    actual = loadFetchTools().sha256Of(archive)
    if actual != expectedDigest:
        raise SystemExit(f"vendor-wasi-wit: {archive}: SHA-256 {actual}, the lock pins {expectedDigest}")
    members = witMembersOf(archive, files)
    if files is None:
        missing = [package for package in PACKAGES if not any(path.startswith(package + "/") for path in members)]
    else:
        missing = [path for path in files if path not in members]
    if missing:
        raise SystemExit(f"vendor-wasi-wit: no WIT for {', '.join(missing)} in {archive}")
    for package, name in (declarations or {}).items():
        members[f"{package}/package.wit"] = PACKAGE_DECLARATION.format(name=name).encode("utf-8")
    if tree.exists():
        shutil.rmtree(tree)
    for path, data in members.items():
        target = tree / path
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(data)
    lines = [f"{digestOf(data)}  {path}\n" for path, data in sorted(members.items())]
    (tree / "MANIFEST").write_text("".join(lines), encoding="utf-8", newline="\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--vendor", action="store_true", help="rewrite the vendored tree from the pinned archive")
    mode.add_argument("--check", action="store_true", help="check the vendored tree against its MANIFEST")
    parser.add_argument("--release", help="the lock prefix of the one release --archive is of")
    parser.add_argument("--archive", type=pathlib.Path, help="the pinned archive, already downloaded")
    parser.add_argument("--root", type=pathlib.Path, default=ROOT, help="the repository root (tests)")
    arguments = parser.parse_args()
    if bool(arguments.release) != bool(arguments.archive):
        parser.error("--release and --archive go together")

    fetchTools = loadFetchTools()
    lock = fetchTools.readLock(arguments.root / "scripts" / "tools.lock")
    if arguments.check:
        findings = []
        for prefix, _, _ in RELEASES:
            tree = treeOf(lock, prefix, arguments.root)
            findings += [f"{lock[prefix + '.release']}/{finding}" for finding in check(tree)]
        for finding in findings:
            print(f"wasi-wit-vendored-copy: {finding}", file=sys.stderr)
        return 1 if findings else 0

    for prefix, files, declarations in RELEASES:
        if arguments.release and prefix != arguments.release:
            continue
        tree = treeOf(lock, prefix, arguments.root)
        expected = lock[f"{prefix}.source.sha256"].lower()
        if arguments.archive:
            vendor(arguments.archive, tree, expected, files, declarations)
            continue
        url = lock[f"{prefix}.source.url"].format(commit=lock[f"{prefix}.commit"])
        with tempfile.TemporaryDirectory() as directory:
            archive = pathlib.Path(directory) / "wasi.tar.gz"
            fetchTools.download(url, archive)
            vendor(archive, tree, expected, files, declarations)
    return 0


if __name__ == "__main__":
    sys.exit(main())
