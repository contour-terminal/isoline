#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Runs x86-64's SIMD tiers under Intel SDE, one emulated CPU after another (P5b D27, D29): the Build workflow's
x86-simd-tiers-sde job, and the same run on a developer's machine.

What runs is data, and so is what each CPU must show:

- CHIPS: the CPUs SDE emulates. `-hsw` (Haswell: AVX2, no AVX-512) aborts on any EVEX instruction, which is the
  only proof by execution that the AVX2 tier holds none on a host that has AVX-512; its AVX-512 tiers SKIP, naming
  what Haswell lacks. `-icx` (Ice Lake server) has every AVX-512 feature SimdTierTable names, so nothing may skip
  there: a skip would be a tier the job claims to cover and does not.
- CATCH2_FILTER: the executed tests, every case of isoline_test tagged `[simd]`. A tree that tags none (before
  the first tier's tests land) runs none, and says so; a tree that tags some and runs none fails.
- SPEC_DIRECTORIES: the imported spec suite's SIMD directories, run on the compiled engine in each mode
  (SPEC_MODES). A directory runs once x86-64 compiles all of it, which is when tests/spec/compiled-skips.txt has
  no row of it for x86-64; until then its modules are skipped, and running them under SDE would execute no SIMD.

Every case runs under each chip; the run fails if any fails, or breaks its chip's rule. SDE comes from
`python3 -I scripts/fetch-tools.py --tool sde` (pinned as sde.* in scripts/tools.lock). On Ubuntu, SDE's
injector needs `sysctl kernel.yama.ptrace_scope=0`.

Usage: python3 -I scripts/simd-tiers-sde.py --sde <sde64> [--build out/clang-release] [--chip hsw] [--jobs N]
"""

import argparse
import concurrent.futures
import enum
import json
import os
import pathlib
import re
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ElementTree
from typing import NamedTuple

ROOT = pathlib.Path(__file__).resolve().parent.parent


class Skips(enum.Enum):
    """Whether a chip's run may skip a [simd] case: a tier the emulated CPU lacks skips by design (D27)."""

    REFUSED = "refused"
    ALLOWED = "allowed"


class Chip(NamedTuple):
    """A row of CHIPS: a CPU SDE emulates, and the rule its run is held to."""

    name: str  # SDE's option, without its dash.
    title: str  # What it proves, for the log.
    skips: Skips


CHIPS = (
    Chip("hsw", "Haswell: the AVX2 tier, aborting on any EVEX instruction", Skips.ALLOWED),
    Chip("icx", "Ice Lake server: every AVX-512 tier, none skipped", Skips.REFUSED),
)

# The executed tests' Catch2 filter, and the binary that holds them.
CATCH2_FILTER = "[simd]"
CATCH2_BINARY = pathlib.Path("src") / "isoline" / "isoline_test"

# Catch2 v3's exit status when every case it ran skipped: a chip that allows skips takes it as a pass.
CATCH2_ALL_SKIPPED = 4

# A test case tagged [simd]: TEST_CASE("Name", "[tag][simd]..."), the arguments perhaps over several lines.
TAGGED_CASE = re.compile(r'TEST_CASE\(\s*"[^"]*"\s*,\s*"[^"]*\[simd\]')

# The imported spec suite's SIMD directories, of SPEC_SOURCE, on the compiled engine in each of SPEC_MODES.
SPEC_SOURCE = "wasm3"
SPEC_DIRECTORIES = ("core/simd", "core/relaxed-simd")
SPEC_MODES = ("production", "deterministic")
SPEC_ARCHITECTURE = "X64"  # As compiled-skips.txt names x86-64.
COMPILED_SKIPS = pathlib.Path("tests") / "spec" / "compiled-skips.txt"


def taggedCaseCount(root):
    """How many test cases under @p root's src/isoline/ carry the [simd] tag."""
    return sum(len(TAGGED_CASE.findall(path.read_text(encoding="utf-8")))
               for path in sorted((root / "src" / "isoline").rglob("*_test.cpp")))


def skippedDirectories(skipsText, directories=SPEC_DIRECTORIES):
    """The directories of @p directories that compiled-skips.txt (@p skipsText) still skips commands of on
    x86-64: a row of SPEC_SOURCE under the directory, for every target or for SPEC_ARCHITECTURE."""
    skipped = set()
    for line in skipsText.splitlines():
        fields = line.split()
        if not fields or fields[0].startswith("#") or fields[0] != SPEC_SOURCE or len(fields) < 3:
            continue
        architecture = fields[3] if len(fields) > 3 else ""
        if architecture not in ("", SPEC_ARCHITECTURE):
            continue
        skipped.update(directory for directory in directories if fields[1].startswith(directory + "/"))
    return skipped


def specPattern(directory):
    """The ctest regex of @p directory's compiled tests in every SPEC_MODES mode."""
    path = re.escape(f"{SPEC_SOURCE}.{directory.replace('/', '.')}.")
    return rf"^spec\.compiled\.({'|'.join(SPEC_MODES)})\.{path}"


def junitCases(reportText):
    """The cases of a Catch2 JUnit report: [(name, skipped)]."""
    return [(case.get("name", ""), case.find("skipped") is not None)
            for case in ElementTree.fromstring(reportText).iter("testcase")]


def catch2Verdict(chip, code, cases):
    """What a chip's [simd] run broke: an error message, or None. @p code is the binary's exit status under SDE,
    @p cases its JUnit report's."""
    skipped = [name for name, isSkipped in cases if isSkipped]
    if not cases:
        return f"sde64 -{chip.name}: no [simd] case ran (exit status {code})"
    if code != 0 and not (code == CATCH2_ALL_SKIPPED and chip.skips == Skips.ALLOWED):
        return f"sde64 -{chip.name}: the [simd] cases failed (exit status {code})"
    if skipped and chip.skips == Skips.REFUSED:
        return f"sde64 -{chip.name}: {len(skipped)} of {len(cases)} [simd] cases skipped: {', '.join(skipped)}"
    return None


def runCatch2(sde, build, chip, run=subprocess.run):
    """Runs the [simd] cases under @p chip; an error message, or None."""
    with tempfile.TemporaryDirectory() as scratch:
        report = pathlib.Path(scratch) / f"sde-{chip.name}.xml"
        print(f"::group::sde64 -{chip.name} -- isoline_test {CATCH2_FILTER}", flush=True)
        code = run([str(sde), f"-{chip.name}", "--", str(build / CATCH2_BINARY), CATCH2_FILTER,
                    "--reporter", "console::out=-::colour-mode=none", "--reporter", f"junit::out={report}"]).returncode
        print("::endgroup::", flush=True)
        cases = junitCases(report.read_text(encoding="utf-8")) if report.is_file() else []
    error = catch2Verdict(chip, code, cases)
    if error is None:
        skipped = sum(1 for _, isSkipped in cases if isSkipped)
        print(f"sde64 -{chip.name}: {len(cases)} [simd] cases ran, {skipped} skipped", flush=True)
    return error


def specTests(build, directory, run=subprocess.run):
    """The ctest entries of @p directory's compiled spec tests in @p build: [(name, command, working directory)]."""
    listing = run(["ctest", "--test-dir", str(build), "--show-only=json-v1", "-R", specPattern(directory)],
                  capture_output=True, text=True, check=True).stdout
    tests = []
    for test in json.loads(listing)["tests"]:
        properties = {prop["name"]: prop["value"] for prop in test.get("properties", [])}
        tests.append((test["name"], test["command"], properties.get("WORKING_DIRECTORY", str(build))))
    return tests


def runSpec(sde, build, chip, directory, jobs, run=subprocess.run):
    """Runs @p directory's compiled spec tests under @p chip, @p jobs at a time; the error messages."""
    tests = specTests(build, directory, run)
    if not tests:
        return [f"sde64 -{chip.name}: no compiled spec test of {directory} in {build}"]

    def runOne(test):
        name, command, cwd = test
        result = run([str(sde), f"-{chip.name}", "--", *command], cwd=cwd, capture_output=True, text=True)
        return name, result.returncode, result.stdout + result.stderr

    print(f"::group::sde64 -{chip.name}: {len(tests)} compiled spec tests of {directory}", flush=True)
    errors = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as pool:
        for name, code, output in pool.map(runOne, tests):
            print(f"{'passed' if code == 0 else 'FAILED'}: {name}", flush=True)
            if code != 0:
                print(output, flush=True)
                errors.append(f"sde64 -{chip.name}: {name} failed (exit status {code})")
    print("::endgroup::", flush=True)
    return errors


def main(arguments, run=subprocess.run):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--sde", required=True, type=pathlib.Path, help="the sde64 executable")
    parser.add_argument("--build", default=ROOT / "out" / "clang-release", type=pathlib.Path,
                        help="the build tree (a Release one: D27)")
    parser.add_argument("--root", default=ROOT, type=pathlib.Path, help="the source tree")
    parser.add_argument("--chip", action="append", choices=[chip.name for chip in CHIPS],
                        help="run this chip alone (repeatable); default: every row of CHIPS")
    parser.add_argument("--jobs", default=os.cpu_count() or 1, type=int, help="spec tests run at once")
    args = parser.parse_args(arguments)

    chips = [chip for chip in CHIPS if not args.chip or chip.name in args.chip]
    tagged = taggedCaseCount(args.root)
    skipped = skippedDirectories((args.root / COMPILED_SKIPS).read_text(encoding="utf-8"))
    directories = [directory for directory in SPEC_DIRECTORIES if directory not in skipped]
    print(f"[simd] cases in the tree: {tagged}", flush=True)
    for directory in SPEC_DIRECTORIES:
        state = "runs" if directory in directories else f"waits: {COMPILED_SKIPS} still skips it on x86-64"
        print(f"spec {SPEC_SOURCE}/{directory}: {state}", flush=True)

    errors = []
    for chip in chips:
        print(f"sde64 -{chip.name}: {chip.title}", flush=True)
        if tagged:
            error = runCatch2(args.sde, args.build, chip, run)
            errors += [error] if error else []
        for directory in directories:
            errors += runSpec(args.sde, args.build, chip, directory, args.jobs, run)
    for error in errors:
        print(f"::error title=SIMD tiers under SDE::{error}", flush=True)
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
