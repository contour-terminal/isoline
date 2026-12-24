#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Fetches the pinned wasi-testsuite into the build tree, and checks its pins.

The suite is two archives of WebAssembly/wasi-testsuite, each fetched by its commit and checked against the
SHA-256 scripts/tools.lock records before anything is read from it (ARCHIVES):
  wasi-testsuite           the sources: of them only the upstream runner (test-runner/) is extracted;
  wasi-testsuite-prebuilt  the prebuilt guests: only the WASI 0.3 directory (wasi-testsuite-prebuilt.directory),
                           its .wasm guests, .json configurations and fs-tests.dir; the wasip1 suites are never
                           extracted.
Every guest is then checked against its own `wasi-testsuite-prebuilt.guest.<name>` row, and a guest without a row,
or a row without a guest, refuses the fetch. Last, a virtual environment of the runner's Python packages is created
from tests/wasi/requirements.lock: exact versions, pure-Python wheels only, each by its SHA-256
(`pip --require-hashes --no-deps --only-binary :all:`).

The destination holds source/, prebuilt/ and venv/, and a completion marker naming the lock's and the requirements'
digests: a run whose pins are unchanged since the marker was written downloads nothing.

Usage: python3 -I scripts/fetch-wasi-testsuite.py --destination <dir> [--archives <dir>]
    Fetches (or, with --archives, reads <commit>.tar.gz from that directory) and unpacks the suite.
       python3 -I scripts/fetch-wasi-testsuite.py --verify-only
    Checks the pins alone, with no network (the CTest `wasi-testsuite-lock`, label lint): both archive rows, one
    64-hex digest per guest and GUEST_COUNT guests, and a hash on every pinned requirement.
"""

import argparse
import hashlib
import importlib.util
import pathlib
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile

SCRIPTS = pathlib.Path(__file__).resolve().parent
ROOT = SCRIPTS.parent
LOCK = SCRIPTS / "tools.lock"
REQUIREMENTS = ROOT / "tests" / "wasi" / "requirements.lock"

# The archives, one row each: the lock name its rows start with, the directory under the destination it is unpacked
# into, and the lock row naming the archive's subdirectory that is extracted (or the fixed subdirectory).
ARCHIVES = (
    {"name": "wasi-testsuite", "into": "source", "subdirectory": "test-runner"},
    {"name": "wasi-testsuite-prebuilt", "into": "prebuilt", "subdirectoryRow": "wasi-testsuite-prebuilt.directory"},
)
# The guests the pinned directory holds: the WASI 0.3 suite at the pin.
GUEST_COUNT = 55
GUEST_ROW = "wasi-testsuite-prebuilt.guest."
# The packages the runner imports (test-runner/requirements/common.txt); their dependencies are pinned beside them.
RUNNER_PACKAGES = ("requests", "colorama")
COMPLETION_MARKER = ".fetch-wasi-testsuite-complete"
HEX40 = re.compile(r"^[0-9a-f]{40}$")
HEX64 = re.compile(r"^[0-9a-f]{64}$")
REQUIREMENT = re.compile(r"^([A-Za-z0-9][A-Za-z0-9._-]*)==([0-9][0-9A-Za-z.]*)$")
HASH = re.compile(r"^--hash=sha256:([0-9a-f]{64})$")


def loadFetchTools():
    """Loads fetch-tools.py by path: its name is not an importable module name."""
    sys.dont_write_bytecode = True  # leave no __pycache__ in the source tree
    spec = importlib.util.spec_from_file_location("fetch_tools", SCRIPTS / "fetch-tools.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def readRequirements(path):
    """The pinned requirements as {name: (version, [sha256, ...])}; a line continues with a trailing backslash."""
    text = pathlib.Path(path).read_text(encoding="utf-8")
    requirements = {}
    for logical in text.replace("\\\n", " ").splitlines():
        words = logical.split("#", 1)[0].split()
        if not words:
            continue
        match = REQUIREMENT.match(words[0])
        if not match:
            raise ValueError(f"{path}: expected `<name>==<version> --hash=sha256:<digest>...`, got {words[0]!r}")
        hashes = []
        for word in words[1:]:
            digest = HASH.match(word)
            if not digest:
                raise ValueError(f"{path}: {match.group(1)}: unexpected {word!r}")
            hashes.append(digest.group(1))
        requirements[match.group(1).lower()] = (match.group(2), hashes)
    return requirements


def verifyPins(lock, requirementsPath):
    """The findings of the pins: an empty list when the lock and the requirements are complete."""
    findings = []
    for archive in ARCHIVES:
        name = archive["name"]
        if not HEX40.match(lock.get(f"{name}.commit", "")):
            findings.append(f"{name}.commit: expected a 40-hex commit")
        if "{commit}" not in lock.get(f"{name}.source.url", ""):
            findings.append(f"{name}.source.url: expected a URL template of {{commit}}")
        if not HEX64.match(lock.get(f"{name}.source.sha256", "")):
            findings.append(f"{name}.source.sha256: expected a 64-hex digest")
        if "subdirectoryRow" in archive and not lock.get(archive["subdirectoryRow"]):
            findings.append(f"{archive['subdirectoryRow']}: missing")
    guests = {key: value for key, value in lock.items() if key.startswith(GUEST_ROW)}
    if len(guests) != GUEST_COUNT:
        findings.append(f"{GUEST_ROW}*: {len(guests)} rows, the pinned suite has {GUEST_COUNT} guests")
    findings += [f"{key}: expected a 64-hex digest" for key, value in sorted(guests.items()) if not HEX64.match(value)]
    try:
        requirements = readRequirements(requirementsPath)
    except (OSError, ValueError) as error:
        return findings + [str(error)]
    findings += [f"{requirementsPath}: {package} not pinned" for package in RUNNER_PACKAGES if package not in requirements]
    findings += [f"{requirementsPath}: {name} has no hash" for name, (_, hashes) in sorted(requirements.items()) if not hashes]
    return findings


def extractSubdirectory(archive, subdirectory, destination):
    """Extracts the members of @p archive under `<archive root>/<subdirectory>/` into @p destination, as regular
    files and directories only, refusing any other member (a link) and any path that would leave it."""
    root = destination.resolve()
    prefix = pathlib.PurePosixPath(subdirectory).parts
    with tarfile.open(archive, "r:gz") as stream:
        for member in stream.getmembers():
            parts = pathlib.PurePosixPath(member.name).parts
            if len(parts) <= len(prefix) or parts[1 : 1 + len(prefix)] != prefix:
                continue
            relative = pathlib.PurePosixPath(*parts[1 + len(prefix) :])
            target = (root / relative).resolve()
            if not target.is_relative_to(root) or ".." in relative.parts:
                raise SystemExit(f"fetch-wasi-testsuite: {archive}: member {member.name!r} escapes the destination")
            if member.isdir():
                target.mkdir(parents=True, exist_ok=True)
            elif member.isfile():
                target.parent.mkdir(parents=True, exist_ok=True)
                with stream.extractfile(member) as source, open(target, "wb") as out:
                    shutil.copyfileobj(source, out)
            else:
                raise SystemExit(f"fetch-wasi-testsuite: {archive}: member {member.name!r} is not a regular file")


def checkGuests(lock, directory, fetchTools):
    """Refuses a guest whose SHA-256 is not its row's, a guest without a row, and a row without a guest."""
    pinned = {key.removeprefix(GUEST_ROW): value for key, value in lock.items() if key.startswith(GUEST_ROW)}
    present = {path.stem: path for path in directory.glob("*.wasm")}
    findings = [f"{name}.wasm: no {GUEST_ROW}{name} row" for name in sorted(present.keys() - pinned.keys())]
    findings += [f"{name}.wasm: pinned but missing" for name in sorted(pinned.keys() - present.keys())]
    for name in sorted(present.keys() & pinned.keys()):
        if fetchTools.sha256Of(present[name]) != pinned[name]:
            findings.append(f"{name}.wasm: differs from its pinned SHA-256")
    if findings:
        raise SystemExit("fetch-wasi-testsuite: " + "; ".join(findings))


def obtainArchive(lock, name, archives, scratch, fetchTools):
    """The verified archive of @p name: read from @p archives when given, else downloaded into @p scratch."""
    commit = lock[f"{name}.commit"]
    if archives:
        archive = archives / f"{commit}.tar.gz"
    else:
        archive = scratch / f"{commit}.tar.gz"
        fetchTools.download(lock[f"{name}.source.url"].format(commit=commit), archive)
    expected = lock[f"{name}.source.sha256"].lower()
    actual = fetchTools.sha256Of(archive)
    if actual != expected:
        raise SystemExit(f"fetch-wasi-testsuite: {archive}: SHA-256 {actual}, the lock pins {expected} for {name}")
    return archive


def pinDigest(lockPath, requirementsPath):
    """What the completion marker holds: the digest of the lock and the requirements together."""
    return hashlib.sha256(pathlib.Path(lockPath).read_bytes() + pathlib.Path(requirementsPath).read_bytes()).hexdigest()


def venvPython(venv):
    """The virtual environment's interpreter, as the platform lays it out."""
    windows = venv / "Scripts" / "python.exe"
    return windows if windows.exists() else venv / "bin" / "python"


def fetch(lockPath, requirementsPath, destination, archives):
    fetchTools = loadFetchTools()
    lock = fetchTools.readLock(lockPath)
    findings = verifyPins(lock, requirementsPath)
    if findings:
        raise SystemExit("fetch-wasi-testsuite: " + "; ".join(findings))
    marker = destination / COMPLETION_MARKER
    digest = pinDigest(lockPath, requirementsPath)
    if marker.is_file() and marker.read_text(encoding="utf-8").strip() == digest:
        return
    if destination.exists():
        shutil.rmtree(destination)
    destination.mkdir(parents=True)
    with tempfile.TemporaryDirectory() as scratch:
        for row in ARCHIVES:
            archive = obtainArchive(lock, row["name"], archives, pathlib.Path(scratch), fetchTools)
            subdirectory = row.get("subdirectory") or lock[row["subdirectoryRow"]]
            extractSubdirectory(archive, subdirectory, destination / row["into"])
    checkGuests(lock, destination / "prebuilt", fetchTools)
    venv = destination / "venv"
    subprocess.run([sys.executable, "-I", "-m", "venv", str(venv)], check=True)
    subprocess.run(
        [str(venvPython(venv)), "-I", "-m", "pip", "install", "--disable-pip-version-check", "--no-input",
         "--require-hashes", "--no-deps", "--only-binary", ":all:", "-r", str(requirementsPath)],
        check=True,
    )
    marker.write_text(digest + "\n", encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--verify-only", action="store_true", help="check the pins alone, with no network")
    parser.add_argument("--destination", type=pathlib.Path, help="where the suite is unpacked")
    parser.add_argument("--archives", type=pathlib.Path, help="a directory of the pinned <commit>.tar.gz archives")
    parser.add_argument("--lock", type=pathlib.Path, default=LOCK)
    parser.add_argument("--requirements", type=pathlib.Path, default=REQUIREMENTS)
    arguments = parser.parse_args()
    if arguments.verify_only:
        findings = verifyPins(loadFetchTools().readLock(arguments.lock), arguments.requirements)
        for finding in findings:
            print(f"wasi-testsuite-lock: {finding}", file=sys.stderr)
        return 1 if findings else 0
    if not arguments.destination:
        parser.error("--destination is required unless --verify-only")
    fetch(arguments.lock, arguments.requirements, arguments.destination, arguments.archives)
    return 0


if __name__ == "__main__":
    sys.exit(main())
