#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Vendors the pinned WASI 0.3 WIT into wit/wasi/<release>/, and checks the vendored copy.

The WIT is WebAssembly/WASI's `proposals/<package>/wit/*.wit` at the commit scripts/tools.lock pins
(`wasi-wit.commit`), read from GitHub's archive of that commit, whose SHA-256 the lock records too
(`wasi-wit.source.sha256`): an archive of any other bytes is refused before anything is read from it.
Every `.wit` file is copied verbatim (deps.toml and deps.lock are wit-deps' bookkeeping and are not), and
MANIFEST lists each copied file's SHA-256, one `<sha256>  <package>/<file>` line per file, sorted.

Usage: python3 -I scripts/vendor-wasi-wit.py --vendor [--archive <path>]
    Downloads the pinned archive (or reads the one given), verifies it, and rewrites the vendored tree.
       python3 -I scripts/vendor-wasi-wit.py --check
    Fails unless every MANIFEST row matches its file and no .wit file under the tree is unlisted
    (the CTest `wasi-wit-vendored-copy`, label lint). Needs no network.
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

# The packages vendored: every package of WASI 0.3, one directory each under the release directory.
PACKAGES = ("cli", "clocks", "filesystem", "http", "random", "sockets")


def loadFetchTools():
    """Loads fetch-tools.py by path: its name is not an importable module name."""
    sys.dont_write_bytecode = True  # leave no __pycache__ in the source tree
    spec = importlib.util.spec_from_file_location("fetch_tools", SCRIPTS / "fetch-tools.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def treeOf(lock, root=ROOT):
    """The vendored tree of the pinned release: wit/wasi/<release>/."""
    return root / "wit" / "wasi" / lock["wasi-wit.release"]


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


def witMembersOf(archive):
    """The archive's vendored members as {<package>/<file>: bytes}: proposals/<package>/wit/*.wit."""
    members = {}
    with tarfile.open(archive, "r:gz") as stream:
        for member in stream.getmembers():
            parts = pathlib.PurePosixPath(member.name).parts
            # <archive root>/proposals/<package>/wit/<file>.wit
            if (
                member.isfile()
                and len(parts) == 5
                and parts[1] == "proposals"
                and parts[2] in PACKAGES
                and parts[3] == "wit"
                and parts[4].endswith(".wit")
            ):
                members[f"{parts[2]}/{parts[4]}"] = stream.extractfile(member).read()
    return members


def vendor(archive, tree, expectedDigest):
    """Rewrites @p tree from @p archive, refusing an archive whose SHA-256 is not @p expectedDigest."""
    actual = loadFetchTools().sha256Of(archive)
    if actual != expectedDigest:
        raise SystemExit(f"vendor-wasi-wit: {archive}: SHA-256 {actual}, the lock pins {expectedDigest}")
    members = witMembersOf(archive)
    missing = [package for package in PACKAGES if not any(path.startswith(package + "/") for path in members)]
    if missing:
        raise SystemExit(f"vendor-wasi-wit: no WIT for {', '.join(missing)} in {archive}")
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
    parser.add_argument("--archive", type=pathlib.Path, help="the pinned archive, already downloaded")
    parser.add_argument("--root", type=pathlib.Path, default=ROOT, help="the repository root (tests)")
    arguments = parser.parse_args()

    fetchTools = loadFetchTools()
    lock = fetchTools.readLock(arguments.root / "scripts" / "tools.lock")
    tree = treeOf(lock, arguments.root)
    if arguments.check:
        findings = check(tree)
        for finding in findings:
            print(f"wasi-wit-vendored-copy: {finding}", file=sys.stderr)
        return 1 if findings else 0

    expected = lock["wasi-wit.source.sha256"].lower()
    if arguments.archive:
        vendor(arguments.archive, tree, expected)
        return 0
    url = lock["wasi-wit.source.url"].format(commit=lock["wasi-wit.commit"])
    with tempfile.TemporaryDirectory() as directory:
        archive = pathlib.Path(directory) / "wasi.tar.gz"
        fetchTools.download(url, archive)
        vendor(archive, tree, expected)
    return 0


if __name__ == "__main__":
    sys.exit(main())
