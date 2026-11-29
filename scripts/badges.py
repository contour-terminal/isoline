#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""The README's badges, from one table: the README block and the JSON CI publishes both come from BADGES.

A row is one badge. A `static` row states a fact and names its evidence, a regular expression that must
match a file of the repository (the CI workflow, LICENSE, CMakeLists.txt), so that a claim CI stops
backing fails the check instead of going stale. An `endpoint` row is a shields.io endpoint badge: the
`json` command measures it from CI's results and writes `<id>.json`, which the workflow's `badges` job
publishes to the orphan branch `badges`; an input that is missing, or whose job did not succeed, gives
the message `unknown` in grey, never a stale number. A `workflow` row is GitHub's own status badge, an
`external` row another service's, and a `placeholder` row a commented-out line for a badge whose data
does not exist yet.

`readme` checks the block between `<!-- badges:begin -->` and `<!-- badges:end -->` of README.md, and
every static row's evidence, printing a diff when the block differs; --update rewrites the block.
`json` writes the endpoint badges' JSON into a directory.

Usage: python3 -I scripts/badges.py readme [--root <repository>] [--update]
       python3 -I scripts/badges.py json <directory> [--spec-junit <ctest junit.xml>]
                  [--coverage-totals <coverage-check.py --totals json>] [--job <name>=<result>]...
"""

import argparse
import dataclasses
import difflib
import json
import pathlib
import re
import sys
import urllib.parse
import xml.etree.ElementTree

ROOT = pathlib.Path(__file__).resolve().parent.parent

REPOSITORY = "contour-terminal/isoline"
# The orphan branch the badges job force-pushes the endpoint JSON to; GitHub Pages stays the website's.
BADGE_BRANCH = "badges"
WORKFLOW = ".github/workflows/build.yml"

BEGIN = "<!-- badges:begin -->"
END = "<!-- badges:end -->"

# The rows of the block, in order; each renders as one line of badges.
ROWS = ("basics", "rigor", "reach")

UNKNOWN = ("unknown", "lightgrey")


@dataclasses.dataclass(frozen=True)
class Evidence:
    """A regular expression that must match the text of a repository file for a static badge to hold."""
    path: str
    pattern: str


@dataclasses.dataclass(frozen=True)
class Badge:
    row: str
    id: str
    label: str
    kind: str  # static, endpoint, workflow, external or placeholder
    link: str = ""
    message: str = ""  # static: the message; placeholder: why the badge is not there yet
    color: str = "blue"  # static only
    evidence: tuple = ()  # static only: Evidence rows
    measure: str = ""  # endpoint only: the name of a MEASURES entry
    image: str = ""  # external only


def repoLink(path):
    return f"https://github.com/{REPOSITORY}/blob/master/{path}"


def workflowRuns():
    return f"https://github.com/{REPOSITORY}/actions/workflows/{pathlib.PurePosixPath(WORKFLOW).name}"


BADGES = (
    Badge("basics", "build", "build", "workflow", link=workflowRuns()),
    Badge("basics", "license", "license", "static", message="Apache-2.0", link=repoLink("LICENSE"),
          evidence=(Evidence("LICENSE", r"Apache License\s+Version 2\.0"),)),
    Badge("basics", "cxx", "C++", "static", message="23", link=repoLink("CMakeLists.txt"),
          evidence=(Evidence("CMakeLists.txt", r"set\(CMAKE_CXX_STANDARD 23\)"),)),
    Badge("basics", "dependencies", "dependencies", "static", message="none (C++23 + CMake)", color="brightgreen",
          link=repoLink("AGENT.md"), evidence=(Evidence("AGENT.md", r"no Rust in its source or build"),)),

    Badge("rigor", "spec-tests", "WebAssembly spec tests", "endpoint", measure="specTests",
          link=repoLink("docs/conformance.md")),
    Badge("rigor", "coverage", "coverage", "endpoint", measure="coverage", link=repoLink("coverage-baseline.txt")),
    # The fuzz targets are not on master yet; the badge links their documentation once they are.
    Badge("rigor", "fuzzing", "fuzzing", "placeholder", message="libFuzzer, once the fuzz targets are on master"),
    Badge("rigor", "sanitizers", "sanitizers", "endpoint", measure="sanitizers", link=workflowRuns()),
    Badge("rigor", "scorecard", "OpenSSF Scorecard", "external",
          image=f"https://api.scorecard.dev/projects/github.com/{REPOSITORY}/badge",
          link=f"https://scorecard.dev/viewer/?uri=github.com/{REPOSITORY}"),

    # No FreeBSD lane runs on master, so FreeBSD is not listed.
    Badge("reach", "platforms", "platforms", "static", message="Linux | macOS | Windows", link=workflowRuns(),
          evidence=(Evidence(WORKFLOW, r"runs-on: ubuntu-"), Evidence(WORKFLOW, r"runs-on: macos-"),
                    Evidence(WORKFLOW, r"runs-on: windows-"))),
    # macos-15 is GitHub's arm64 (Apple silicon) runner; no s390x lane runs on master.
    Badge("reach", "architectures", "architectures", "static", message="x86-64 | arm64", link=workflowRuns(),
          evidence=(Evidence(WORKFLOW, r"runs-on: ubuntu-24\.04"), Evidence(WORKFLOW, r"runs-on: macos-15"))),
    Badge("reach", "compilers", "compilers", "static",
          message="GCC 14 | 15 | 16, Clang 19 | 22, Apple Clang, MSVC", link=workflowRuns(),
          evidence=(Evidence(WORKFLOW, r'GCC_VERSION: "14"'), Evidence(WORKFLOW, r"container: gcc:15\."),
                    Evidence(WORKFLOW, r"container: gcc:16\."), Evidence("scripts/tools.lock", r"llvm\.version = 19\."),
                    Evidence(WORKFLOW, r"llvm: archive"), Evidence(WORKFLOW, r'LLVM_VERSION: "22"'),
                    Evidence(WORKFLOW, r"--preset macos-clang"), Evidence(WORKFLOW, r"--preset msvc-debug"))),
    Badge("reach", "performance", "performance", "placeholder",
          message="the fast interpreter against Wasmtime, once P4 is merged"),
)


# The CI jobs the measurements read, by the names the badges job passes with --job.
SANITIZER_JOBS = (("asan", "ASan + UBSan"), ("tsan", "TSan"))
COVERAGE_JOB = "coverage"
SUCCESS = "success"
FAILURE = "failure"


def specTests(inputs):
    """Passed of all spec-labelled ctest tests, from ctest's --output-junit report."""
    if inputs.specJunit is None or not inputs.specJunit.is_file():
        return None
    try:
        suite = xml.etree.ElementTree.parse(inputs.specJunit).getroot()
    except xml.etree.ElementTree.ParseError:
        return None
    statuses = [case.get("status") for case in suite.iter("testcase")
                if any("spec" in prop.get("value", "").split(";")
                       for prop in case.iter("property") if prop.get("name") == "cmake_labels")]
    if not statuses:
        return None
    passed = statuses.count("run")
    return f"{passed}/{len(statuses)} passed", "brightgreen" if passed == len(statuses) else "red"


def coverageColor(percent):
    for threshold, color in ((90, "brightgreen"), (80, "green"), (70, "yellowgreen"), (60, "yellow")):
        if percent >= threshold:
            return color
    return "orange"


def coverage(inputs):
    """Lines and branches covered of the ratcheted sources, from coverage-check.py --totals."""
    if inputs.jobs.get(COVERAGE_JOB) != SUCCESS or inputs.coverageTotals is None or not inputs.coverageTotals.is_file():
        return None
    try:
        totals = json.loads(inputs.coverageTotals.read_text(encoding="utf-8"))
        percents = {kind: 100.0 * totals[kind]["covered"] / totals[kind]["count"] for kind in ("lines", "branches")}
    except (ValueError, KeyError, TypeError, ZeroDivisionError):
        return None
    return (f"lines {percents['lines']:.1f}% | branches {percents['branches']:.1f}%",
            coverageColor(percents["lines"]))


def sanitizers(inputs):
    """Passing when every sanitizer job succeeded, failing (naming them) when one failed."""
    results = {name: inputs.jobs.get(job) for job, name in SANITIZER_JOBS}
    if all(result == SUCCESS for result in results.values()):
        return " | ".join(results) + " passing", "brightgreen"
    failed = [name for name, result in results.items() if result == FAILURE]
    if failed and all(result in (SUCCESS, FAILURE) for result in results.values()):
        return " | ".join(failed) + " failing", "red"
    return None


MEASURES = {"specTests": specTests, "coverage": coverage, "sanitizers": sanitizers}


@dataclasses.dataclass(frozen=True)
class Inputs:
    specJunit: pathlib.Path = None
    coverageTotals: pathlib.Path = None
    jobs: dict = dataclasses.field(default_factory=dict)


def endpointJson(badge, inputs):
    """The shields.io endpoint document of an endpoint badge: measured, or unknown in grey."""
    message, color = MEASURES[badge.measure](inputs) or UNKNOWN
    return {"schemaVersion": 1, "label": badge.label, "message": message, "color": color}


def shieldsEscape(text):
    """A static badge's path segment: shields reads `-` and `_` as separators, so they are doubled."""
    return urllib.parse.quote(text.replace("-", "--").replace("_", "__"), safe="")


def imageUrl(badge):
    if badge.kind == "static":
        return (f"https://img.shields.io/badge/{shieldsEscape(badge.label)}-{shieldsEscape(badge.message)}-"
                f"{badge.color}")
    if badge.kind == "endpoint":
        raw = f"https://raw.githubusercontent.com/{REPOSITORY}/{BADGE_BRANCH}/{badge.id}.json"
        return "https://img.shields.io/endpoint?url=" + urllib.parse.quote(raw, safe="")
    if badge.kind == "workflow":
        return f"{workflowRuns()}/badge.svg?branch=master"
    return badge.image


def readmeBlock():
    """The README block: one paragraph of badges per row, a placeholder as a comment beneath its row."""
    lines = [BEGIN, "<!-- Generated by scripts/badges.py from its BADGES table; edit the table, then run it with "
             "--update. -->"]
    for row in ROWS:
        shown = [badge for badge in BADGES if badge.row == row and badge.kind != "placeholder"]
        lines += ["", " ".join(f"[![{badge.label}]({imageUrl(badge)})]({badge.link})" for badge in shown)]
        lines += [f"<!-- {badge.label} badge: {badge.message} -->" for badge in BADGES
                  if badge.row == row and badge.kind == "placeholder"]
    return "\n".join([*lines, "", END])


def evidenceFindings(root):
    """The evidence of static rows that no longer matches its file."""
    findings = []
    for badge in BADGES:
        for item in badge.evidence:
            path = root / item.path
            text = path.read_text(encoding="utf-8") if path.is_file() else ""
            if not re.search(item.pattern, text):
                findings.append(f"{item.path}: no match for /{item.pattern}/, the evidence of the "
                                f"'{badge.label}: {badge.message}' badge")
    return findings


def tableFindings():
    """Rows the table cannot render: unknown kinds or rows, duplicate ids, a static row without evidence."""
    findings = []
    ids = [badge.id for badge in BADGES]
    findings += [f"badge id '{name}' is not unique" for name in sorted(set(ids)) if ids.count(name) > 1]
    for badge in BADGES:
        if badge.row not in ROWS:
            findings.append(f"{badge.id}: unknown row '{badge.row}'")
        if badge.kind not in ("static", "endpoint", "workflow", "external", "placeholder"):
            findings.append(f"{badge.id}: unknown kind '{badge.kind}'")
        if badge.kind == "static" and not badge.evidence:
            findings.append(f"{badge.id}: a static badge needs evidence")
        if badge.kind == "endpoint" and badge.measure not in MEASURES:
            findings.append(f"{badge.id}: unknown measure '{badge.measure}'")
    return findings


def readme(arguments):
    root = pathlib.Path(arguments.root)
    findings = tableFindings() + evidenceFindings(root)
    for message in findings:
        print(message, file=sys.stderr)
    path = root / "README.md"
    text = path.read_text(encoding="utf-8")
    pattern = re.compile(re.escape(BEGIN) + ".*?" + re.escape(END), re.DOTALL)
    found = pattern.search(text)
    if found is None:
        print(f"{path}: no {BEGIN} … {END} block", file=sys.stderr)
        return 1
    wanted = readmeBlock()
    if found.group(0) != wanted:
        if arguments.update:
            path.write_text(text[:found.start()] + wanted + text[found.end():], encoding="utf-8")
        else:
            sys.stdout.writelines(difflib.unified_diff((found.group(0) + "\n").splitlines(True),
                                                       (wanted + "\n").splitlines(True), "README.md",
                                                       "scripts/badges.py"))
            print(f"\n{path}: the badges block differs from scripts/badges.py; run it with --update",
                  file=sys.stderr)
            return 1
    return 1 if findings else 0


def writeJson(arguments):
    jobs = {}
    for item in arguments.job:
        name, separator, result = item.partition("=")
        if not separator:
            raise SystemExit(f"--job {item}: expected <name>=<result>")
        jobs[name] = result
    inputs = Inputs(specJunit=arguments.spec_junit, coverageTotals=arguments.coverage_totals, jobs=jobs)
    arguments.directory.mkdir(parents=True, exist_ok=True)
    for badge in BADGES:
        if badge.kind == "endpoint":
            document = endpointJson(badge, inputs)
            (arguments.directory / f"{badge.id}.json").write_text(json.dumps(document) + "\n", encoding="utf-8")
            print(f"{badge.id}: {document['message']}")
    return 0


def main(arguments=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    commands = parser.add_subparsers(dest="command", required=True)
    readmeParser = commands.add_parser("readme", help="check (or --update) README.md's badges block")
    readmeParser.add_argument("--root", default=ROOT.as_posix(), help="the repository root")
    readmeParser.add_argument("--update", action="store_true", help="rewrite the block")
    jsonParser = commands.add_parser("json", help="write the endpoint badges' JSON")
    jsonParser.add_argument("directory", type=pathlib.Path)
    jsonParser.add_argument("--spec-junit", type=pathlib.Path, help="ctest's --output-junit report of the spec tests")
    jsonParser.add_argument("--coverage-totals", type=pathlib.Path, help="coverage-check.py's --totals output")
    jsonParser.add_argument("--job", action="append", default=[], help="<name>=<result> of a CI job the badges read")
    arguments = parser.parse_args(arguments)
    return readme(arguments) if arguments.command == "readme" else writeJson(arguments)


if __name__ == "__main__":
    sys.exit(main())
