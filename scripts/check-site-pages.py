#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Holds the website's pages (website/**/*.md) and the README's code to what is built, run or checked.

A page holds no code of its own. Every fenced block on it, written with ``` or ~~~, at any indentation, inside an
admonition, a details block or a tab, belongs to one of these classes:
- an include (`--8<-- "<path>[:<section>]"` lines and nothing else) of a file a CTest checks, whose kind fits the
  block's language (FENCE_CLASSES): a C++ block shows an example's source, a `text` block its golden output, a
  `console` block a transcript the tool runs, an `sh` block a command file, whose presets, scripts, options and labels
  must exist;
- a block between the markers of a generated block, a row of scripts/generated-blocks.txt.
The README cannot include, and neither can the reference documents the site shows as they stand (DOCUMENTS of
website/hooks/isoline.py), which are written to be read on GitHub: so each of their blocks names what it shows on the
line above it, `<!-- example: <path>#<a>,<b>
-->` or `<!-- command: <path>#<a> -->`, and must equal those sections, each from its own left margin, joined by a blank
line; without a section, all of the file. Every section a page or the README shows exists, ends and holds something; every section and transcript of the
examples is shown somewhere; and an example includes only Isoline's public headers.

An announcement (docs/announcements/<slug>.md) is judged as a page, since a news page includes it whole, and must be on
the site: website/news/<slug>.md includes it, and is a row of mkdocs.yml's nav, whose news pages the hook lists on the
news index. Every document of docs/ is on the site (DOCUMENTS) or says why not (OFF_SITE of the same hook).

Which CTest checks each file is the build tree's docs-examples-manifest.txt (examples/cmake/IsolineDocExamples.cmake),
given by --manifest. Without it, whether a file is tested is not judged.

Usage: check-site-pages.py [--manifest <docs-examples-manifest.txt>] [<repository>]
Exit 0: the pages hold; 1: each finding is printed as <file>:<line>: <rule>: <what>.
"""

import argparse
import dataclasses
import importlib.util
import json
import pathlib
import re
import sys

## Every finding the lint makes, and what it means.
RULES = {
    "fence-not-included": "a code block that includes nothing, or holds text of its own",
    "fence-unterminated": "a code block that never ends",
    "fence-language-missing": "a code block without a language",
    "fence-language-unknown": "a code block in a language no row of FENCE_CLASSES names",
    "fence-kind-mismatch": "a code block that includes a kind of file its language does not show",
    "include-untested": "an include of a file no CTest checks (docs-examples-manifest.txt) and no other row names",
    "section-missing": "an include of a section its file does not mark",
    "section-empty": "an include of a section that holds nothing",
    "section-unterminated": "a section that starts and never ends, which MkDocs would read to the end of the file",
    "orphan-example": "a section or transcript of the examples that no page and no README block shows",
    "non-public-include": "an example that includes a header outside Isoline's public surface",
    "readme-fence-unpaired": "a README code block without an example: or command: line naming what it shows",
    "readme-drift": "a README code block that differs from the sections it names",
    "command-unknown-preset": "a command file naming a preset CMakePresets.json does not define",
    "command-unknown-script": "a command file naming a script that does not exist",
    "command-unknown-option": "a command file setting a cache option nothing defines",
    "command-unknown-label": "a command file selecting a CTest label no test has",
    "gated-file-unchecked": "a GATED_FILES row whose file scripts/site-gate.sh does not name",
    "doc-source-lane-missing": "a doc source tested only where a condition holds, whose LANE is no job of WORKFLOW",
    "news-unlisted": "an announcement that no news page of the nav includes, so the news index does not link it",
    "document-unplaced": "a document of docs/ neither on the site (DOCUMENTS) nor kept off it with a reason (OFF_SITE)",
    "document-row-stale": "an OFF_SITE row for a document that does not exist, is on the site, or gives no reason",
}

## What a block in each language may include: the kinds of file (kindOf()) that language shows.
FENCE_CLASSES = {
    "cpp": {"source"},
    "c": {"source"},
    "cmake": {"source", "gated"},
    "console": {"transcript"},
    "sh": {"command"},
    "text": {"golden"},
    "json": {"golden"},
    "wat": {"guest-text"},
    "wit": {"guest-text"},
}

## The MkDocs hook whose DOCUMENTS names the repository's documents the site shows as they stand.
SITE_HOOK = "website/hooks/isoline.py"

## The repository's documents, each a row of the hook's DOCUMENTS (on the site) or OFF_SITE (not, and why).
DOCUMENTS_GLOB = "docs/*.md"

## Where announcements are written: docs/announcements/<slug>.md, published as news/<slug> (P15b's D20).
ANNOUNCEMENTS = "docs/announcements"

## The site's pages (mkdocs.yml, docs_dir), and its news pages among them: news/<slug>.md includes the announcement
## <slug>, and the hook lists every news page of the nav on news/index.md.
SITE_PAGES = "website"
NEWS = "news"

## The site's configuration, whose nav rows (NAV_ROW) are its pages.
MKDOCS = "mkdocs.yml"

## The workflow whose jobs a conditional doc source's LANE names (isoline_register_doc_source()).
WORKFLOW = ".github/workflows/build.yml"

## Where the command files live: the shell commands a page gives, checked (commandFindings()), not run.
COMMANDS = "examples/website/commands"

## Files that no CTest checks but scripts/site-gate.sh runs or builds as a reader would, and why.
GATED_FILES = {
    "examples/website/commands/build.sh": "the gate runs Get started's build commands as they stand",
    "examples/website/project/CMakeLists.txt": "the gate builds it as a project of its own",
}

## The examples whose sections and transcripts must each be shown somewhere.
EXAMPLES = "examples/website"

## The module interface whose global module fragment lists Isoline's public headers (P18's surface).
MODULE_INTERFACE = "src/isoline/isoline.cppm"

## Why an example may include a header of the component API.
COMPONENT_REASON = ("the component API (isoline::component) is built only in Isoline's own tree, neither installed nor "
                    "in module isoline: its examples are that tree's (website/components.md)")

## Why an example may include a header of the cache.
CACHE_REASON = ("the cache is an installed library of its own (isoline::cache), engine-free so that a key holder links "
                "it without a compiler, and so outside module isoline (website/cache/embedding.md)")

## Why an example may include a header of the WASI host.
WASI_REASON = ("the WASI host (isoline::wasi) is built only in Isoline's own tree, over the component API, neither "
               "installed nor in module isoline: its example is that tree's (website/wasi/permissions.md)")

## Why an example may include a header of the symbol library.
SYMBOLS_REASON = ("the source behind a guest's code is an installed library of its own (isoline::symbols), so that an "
                  "embedder that debugs nothing never links it, and so outside module isoline (docs/debug-symbols.md)")

## Headers an example may include beyond the module's, and why. isoline::text is internal (the P16 ruling of
## 2026-11-27) and has no module row, but the website's guests are text, compiled where the reader sees them (#403).
EXTRA_PUBLIC_INCLUDES = {
    "isoline/text/TextLimits.hpp": "the website's guests are WebAssembly text (#403)",
    "isoline/text/TopLevel.hpp": "the website's guests are WebAssembly text (#403)",
    "isoline/component/api/Component.hpp": COMPONENT_REASON,
    "isoline/component/api/ComponentStore.hpp": COMPONENT_REASON,
    "isoline/component/api/Linker.hpp": COMPONENT_REASON,
    "isoline/component/api/Typed.hpp": COMPONENT_REASON,
    "isoline/component/text/Forms.hpp": COMPONENT_REASON,
    "isoline/component/Features.hpp": COMPONENT_REASON,
    "isoline/wasi/Grants.hpp": WASI_REASON,
    "isoline/wasi/NativeWasiServices.hpp": WASI_REASON,
    "isoline/wasi/WasiContext.hpp": WASI_REASON,
    "isoline/wasi/WasiHost.hpp": WASI_REASON,
    "isoline/wasi/WasiLimits.hpp": WASI_REASON,
    "isoline/cache/Cache.hpp": CACHE_REASON,
    "isoline/cache/CacheKey.hpp": CACHE_REASON,
    "isoline/cache/Envelope.hpp": CACHE_REASON,
    "isoline/cache/InMemoryCacheStorage.hpp": CACHE_REASON,
    "isoline/cache/MacKey.hpp": CACHE_REASON,
    "isoline/cache/ObjectError.hpp": CACHE_REASON,
    "isoline/symbols/DwarfSymbols.hpp": SYMBOLS_REASON,
    "isoline/symbols/FormatterRules.hpp": SYMBOLS_REASON,
    "isoline/symbols/PausedProgram.hpp": SYMBOLS_REASON,
    "isoline/symbols/StepDriver.hpp": SYMBOLS_REASON,
    "isoline/symbols/SymbolSource.hpp": SYMBOLS_REASON,
    "isoline/c/isoline.h": "the C API (isoline::c) is a library of its own, C headers outside module isoline "
                           "(docs/c-api.md)",
}

## The install test, which configures core-cpp to install it beside Isoline: a command may set the core-cpp options it
## sets, since that run is what proves that they exist (examples/website/commands/install.sh).
CORE_CPP_OPTION_SOURCE = "tests/cmake/check-install.cmake"

## The cache options a command may set without Isoline defining them: CMake's own.
BUILTIN_OPTION_PREFIXES = ("CMAKE_", "FETCHCONTENT_", "BUILD_SHARED_LIBS")

## The registry of generated blocks: `block page owner generator` rows (scripts/check-generated-blocks.py).
GENERATED_BLOCKS = "scripts/generated-blocks.txt"

FENCE = re.compile(r"^(?P<indent>[ \t]*)(?P<fence>`{3,}|~{3,})[ \t]*(?P<info>[^`]*?)[ \t]*$")
INCLUDE = re.compile(r'^\s*--8<-- "(?P<path>[^":]+)(?::(?P<section>[\w-]+))?"\s*$')
README_PAIR = re.compile(r"^<!-- (?P<what>example|command): (?P<path>[^#\s]+)(?:#(?P<sections>[\w,-]+))? -->$")
SECTION_START = re.compile(r"--8<-- \[start:([\w-]+)\]")
SECTION_END = re.compile(r"--8<-- \[end:([\w-]+)\]")
BLOCK_MARKER = re.compile(r"^\s*<!-- (?P<block>[\w-]+):(?P<edge>begin|end) -->\s*$")
NAV_ROW = re.compile(r"^\s*-\s+(?:.*?:\s+)?(?P<page>[^\s:]+\.md)\s*$", re.MULTILINE)
PUBLIC_INCLUDE = re.compile(r"^\s*#\s*include\s*<(isoline/[^>]+)>", re.MULTILINE)


@dataclasses.dataclass
class Fence:
    """A fenced code block of a page: where it opens, its info string, its lines, and how it ends."""

    line: int
    info: str
    body: list
    closed: bool
    generated: bool = False
    indent: str = ""


@dataclasses.dataclass
class Repository:
    """What the lint knows of the tree: its root, the manifest's rows, and the tables it reads."""

    root: pathlib.Path
    # path -> the kinds the manifest records it as; None without a manifest.
    tested: dict = None
    # (path, ctest, lane) of each manifest row tested only where a condition holds, in the build.yml job `lane`.
    lanes: list = dataclasses.field(default_factory=list)
    presets: set = dataclasses.field(default_factory=set)
    options: set = dataclasses.field(default_factory=set)
    labels: set = dataclasses.field(default_factory=set)
    # page -> the names of its generated blocks.
    generatedBlocks: dict = dataclasses.field(default_factory=dict)

    def text(self, relative):
        """The text of the file @p relative, or None when it does not exist."""
        path = self.root / relative
        return path.read_text(encoding="utf-8") if path.is_file() else None


def finding(name, line, rule, what):
    """One finding, as the lint prints it."""
    assert rule in RULES, rule
    return f"{name}:{line}: {rule}: {what}"


def fencesOf(text, generatedBlocks=()):
    """The fenced blocks of the Markdown @p text; the ones between the markers of @p generatedBlocks are marked."""
    fences, current, inside = [], None, set()
    for number, line in enumerate(text.splitlines(), 1):
        if current is None:
            marker = BLOCK_MARKER.match(line)
            if marker and marker.group("block") in generatedBlocks:
                if marker.group("edge") == "begin":
                    inside.add(marker.group("block"))
                else:
                    inside.discard(marker.group("block"))
                continue
            match = FENCE.match(line)
            if match:
                current = (Fence(number, match.group("info").strip(), [], False, bool(inside), match.group("indent")),
                           match)
            continue
        fence, opened = current
        match = FENCE.match(line)
        if (match and match.group("fence")[0] == opened.group("fence")[0]
                and len(match.group("fence")) >= len(opened.group("fence")) and not match.group("info")):
            fence.closed = True
            fences.append(fence)
            current = None
        else:
            fence.body.append((number, line))
    if current is not None:
        fences.append(current[0])
    return fences


def sectionsOf(text):
    """The sections the file @p text marks: name -> (its lines, whether it ends)."""
    lines, sections, opened = text.splitlines(), {}, {}
    for index, line in enumerate(lines):
        for name in SECTION_START.findall(line):
            opened[name] = index
        for name in SECTION_END.findall(line):
            if name in opened:
                inner = lines[opened.pop(name) + 1:index]
                sections[name] = ([text for text in inner
                                   if not SECTION_START.search(text) and not SECTION_END.search(text)], True)
    for name, start in opened.items():
        sections[name] = (lines[start + 1:], False)
    return sections


def dedented(lines):
    """@p lines from their common left margin."""
    margin = min((len(line) - len(line.lstrip()) for line in lines if line.strip()), default=0)
    return [line[margin:] if line.strip() else "" for line in lines]


def kindOf(repository, path):
    """The kind of the file @p path as a block may show it, or None when nothing checks it."""
    if path.startswith(COMMANDS + "/") and path.endswith(".sh"):
        return "command"
    if path in GATED_FILES:
        return "gated"
    if repository.tested is not None and path not in repository.tested:
        return None
    kinds = repository.tested.get(path, set()) if repository.tested is not None else set()
    suffix = pathlib.PurePosixPath(path).suffix
    if suffix == ".console":
        return "transcript"
    if suffix in (".wat", ".wit"):
        return "guest-text"
    if "expected" in kinds or path.endswith((".expected.txt", ".expected")):
        return "golden"
    if suffix in (".cpp", ".hpp", ".c", ".h", ".cmake") or path.endswith("CMakeLists.txt"):
        return "source"
    return "data"


def checkSection(repository, name, line, path, section, shown):
    """Shows @p section of @p path (all of it when None) on @p name's @p line: its findings, and its lines or None."""
    text = repository.text(path)
    if text is None:
        return [finding(name, line, "include-untested", f"{path} does not exist")], None
    if section is None:
        shown.add(path)
        return [], text.splitlines()
    sections = sectionsOf(text)
    if section not in sections:
        return [finding(name, line, "section-missing", f"{path} marks no section {section}")], None
    lines, ends = sections[section]
    findings = []
    if not ends:
        findings.append(finding(name, line, "section-unterminated", f"{path}'s section {section} never ends"))
    elif not any(text.strip() for text in lines):
        findings.append(finding(name, line, "section-empty", f"{path}'s section {section} holds nothing"))
    shown.add(f"{path}:{section}")
    return findings, lines


def languageFindings(name, fence):
    """The findings of the info string of @p fence, on the page @p name, and the block's language."""
    language = fence.info.split()[0] if fence.info else ""
    if not language:
        return [finding(name, fence.line, "fence-language-missing", "name the block's language")], language
    if language not in FENCE_CLASSES:
        return [finding(name, fence.line, "fence-language-unknown",
                        f"'{language}' is none of {', '.join(sorted(FENCE_CLASSES))}")], language
    return [], language


def pageFindings(repository, name, text, shown):
    """The findings of the page @p text, called @p name; what it shows is added to @p shown."""
    findings = []
    for fence in fencesOf(text, repository.generatedBlocks.get(name, ())):
        if fence.generated:
            continue
        if not fence.closed:
            findings.append(finding(name, fence.line, "fence-unterminated", "this block never ends"))
            continue
        found, language = languageFindings(name, fence)
        findings += found
        includes = 0
        for number, line in fence.body:
            include = INCLUDE.match(line)
            if not include:
                if line.strip():
                    findings.append(finding(name, number, "fence-not-included",
                                            "text typed into the page; include it from a checked file instead"))
                continue
            includes += 1
            path, section = include.group("path"), include.group("section")
            found, lines = checkSection(repository, name, number, path, section, shown)
            findings += found
            if lines is None and found and "does not exist" in found[0]:
                continue
            kind = kindOf(repository, path)
            if kind is None:
                findings.append(finding(name, number, "include-untested", f"no CTest checks {path}"))
            elif language in FENCE_CLASSES and kind not in FENCE_CLASSES[language]:
                findings.append(finding(name, number, "fence-kind-mismatch",
                                        f"a {language} block cannot show {path}, a {kind} file"))
        if includes == 0 and not any(line.strip() for _, line in fence.body):
            findings.append(finding(name, fence.line, "fence-not-included", "an empty block"))
    return findings


def readmeFindings(repository, name, text, shown):
    """The findings of the README, or of a document the site shows as it stands, @p text: each block names the
    sections it shows, and is them."""
    findings, lines = [], text.splitlines()
    for fence in fencesOf(text, repository.generatedBlocks.get(name, ())):
        if fence.generated:
            continue
        if not fence.closed:
            findings.append(finding(name, fence.line, "fence-unterminated", "this block never ends"))
            continue
        previous = next((line for line in reversed(lines[:fence.line - 1]) if line.strip()), "")
        pair = README_PAIR.match(previous.strip())
        if not pair:
            findings.append(finding(name, fence.line, "readme-fence-unpaired",
                                    "say what it shows: <!-- example: <path>#<section>,... --> on the line above"))
            continue
        path, expected, blockFindings = pair.group("path"), [], []
        kind = kindOf(repository, path)
        if kind is None:
            blockFindings.append(finding(name, fence.line, "include-untested", f"no CTest checks {path}"))
        elif (pair.group("what") == "command") != (kind == "command"):
            blockFindings.append(finding(name, fence.line, "fence-kind-mismatch",
                                         f"a {pair.group('what')} line cannot name {path}, a {kind} file"))
        # Without a section it is all of the file: a program's golden output can hold no marker.
        for section in (pair.group("sections") or "").split(","):
            found, sectionLines = checkSection(repository, name, fence.line, path, section or None, shown)
            blockFindings += found
            if sectionLines is not None:
                expected += ([""] if expected else []) + dedented(sectionLines)
        # A block inside a list item is indented with it; its text is what lies right of the fence's own margin.
        body = [line.removeprefix(fence.indent) for _, line in fence.body]
        if not blockFindings and body != expected:
            blockFindings.append(finding(name, fence.line, "readme-drift",
                                         f"the block is not {previous.strip()}; it should read:\n"
                                         + "\n".join(expected)))
        findings += blockFindings
    return findings


def commandFindings(repository, name, text):
    """The findings of the command file @p text, called @p name: what it names must exist."""
    findings = []
    for number, line in enumerate(text.splitlines(), 1):
        command = line.split(" #", 1)[0]
        if command.lstrip().startswith("#"):
            continue
        for preset in re.findall(r"--preset[ =]([\w.-]+)", command):
            if preset not in repository.presets:
                findings.append(finding(name, number, "command-unknown-preset", f"no preset {preset}"))
        for script in re.findall(r"(?<![\w/])(scripts/[\w./-]+)", command):
            if not (repository.root / script).exists():
                findings.append(finding(name, number, "command-unknown-script", f"{script} does not exist"))
        # What `cmake -P` runs reads its -D variables itself: they are what that script names, not cache options.
        scripted = " ".join(repository.text(script) or "" for script in re.findall(r"(?<!\S)-P (\S+)", command))
        for option in re.findall(r"(?<!\S)-D([A-Za-z_][A-Za-z0-9_]*)(?::\w+)?=", command):
            if re.search(rf"\b{option}\b", scripted):
                continue
            if option not in repository.options and not option.startswith(BUILTIN_OPTION_PREFIXES):
                findings.append(finding(name, number, "command-unknown-option", f"nothing defines {option}"))
        for label in re.findall(r"(?<!\S)-LE?[ =]['\"]?\^?([\w-]+)\$?['\"]?", command):
            if label not in repository.labels:
                findings.append(finding(name, number, "command-unknown-label", f"no test is labelled {label}"))
    return findings


def publicIncludes(repository):
    """The headers an example may include: the module interface's, and EXTRA_PUBLIC_INCLUDES."""
    return set(PUBLIC_INCLUDE.findall(repository.text(MODULE_INTERFACE) or "")) | set(EXTRA_PUBLIC_INCLUDES)


def exampleFindings(repository):
    """The findings of the example sources the manifest names: each includes only public headers."""
    findings, allowed = [], publicIncludes(repository)
    sources = sorted(path for path, kinds in (repository.tested or {}).items()
                     if kinds & {"source", "registered"} and path.endswith((".cpp", ".hpp", ".c", ".h")))
    for path in sources:
        for number, line in enumerate((repository.text(path) or "").splitlines(), 1):
            match = PUBLIC_INCLUDE.match(line)
            if match and match.group(1) not in allowed:
                findings.append(finding(path, number, "non-public-include",
                                        f"<{match.group(1)}> is not part of {MODULE_INTERFACE}'s surface"))
    return findings


def shownBy(root):
    """Every section and transcript of the examples, as a page shows it."""
    names = set()
    for path in sorted((root / EXAMPLES).rglob("*")):
        if not path.is_file() or {"fixtures", "__pycache__"} & set(path.parts):
            continue
        name = path.relative_to(root).as_posix()
        if path.suffix == ".console":
            names.add(name)
        # A binary fixture (an object) marks no section, and is read as what text it holds.
        text = path.read_text(encoding="utf-8", errors="replace")
        names |= {f"{name}:{section}" for section in SECTION_START.findall(text)}
    return names


def gatedFindings(repository):
    """The findings of GATED_FILES: the gate must name each."""
    gate = repository.text("scripts/site-gate.sh") or ""
    return [finding("scripts/site-gate.sh", 1, "gated-file-unchecked", f"{path}: {reason}, but it is not named")
            for path, reason in sorted(GATED_FILES.items())
            if pathlib.PurePosixPath(path).relative_to(EXAMPLES).as_posix() not in gate]


def readManifest(path):
    """The manifest's rows: path -> the kinds it is recorded as, and the (path, ctest, lane) of each conditional row."""
    tested, lanes = {}, []
    for line in path.read_text(encoding="utf-8").splitlines():
        if line.strip():
            file, ctest, kind, lane = (line.split("\t") + ["-"])[:4]
            tested.setdefault(file, set()).add(kind)
            if lane != "-":
                lanes.append((file, ctest, lane))
    return tested, lanes


def workflowJobs(text):
    """The job names of the workflow @p text: the keys indented two spaces under its top-level `jobs:`."""
    jobs, inside = set(), False
    for line in text.splitlines():
        if re.match(r"^\S", line):
            inside = line.rstrip() == "jobs:"
        elif inside:
            job = re.match(r"^  ([\w-]+):\s*$", line)
            if job:
                jobs.add(job.group(1))
    return jobs


def laneFindings(repository):
    """The findings of the conditional doc sources: each names, as its LANE, a job of WORKFLOW."""
    jobs = workflowJobs(repository.text(WORKFLOW) or "")
    return [finding(path, 1, "doc-source-lane-missing", f"{ctest} runs in the lane {lane}, no job of {WORKFLOW}")
            for path, ctest, lane in sorted(set(repository.lanes)) if lane not in jobs]


def siteHook(repository):
    """@p repository's SITE_HOOK, loaded, or None when it has none.

    The hook imports only the standard library (its own contract), so loading it here needs nothing the lint lacks.
    """
    path = repository.root / SITE_HOOK
    if not path.is_file():
        return None
    spec = importlib.util.spec_from_file_location("isolineSiteHook", path)
    hook = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(hook)
    return hook


def siteDocuments(repository):
    """The documents the site shows as they stand: the values of DOCUMENTS in @p repository's SITE_HOOK, if it has
    one."""
    hook = siteHook(repository)
    return sorted(getattr(hook, "DOCUMENTS", {}).values()) if hook else []


def documentFindings(repository):
    """The findings of the documents of docs/: each is on the site or kept off it with a reason (the hook's tables)."""
    hook = siteHook(repository)
    if hook is None:
        return []
    onSite, offSite = set(getattr(hook, "DOCUMENTS", {}).values()), getattr(hook, "OFF_SITE", {})
    findings = [finding(name, 1, "document-unplaced",
                        f"put it on the site (a row of DOCUMENTS in {SITE_HOOK}), or say why not (a row of OFF_SITE)")
                for name in sorted(path.relative_to(repository.root).as_posix()
                                   for path in repository.root.glob(DOCUMENTS_GLOB))
                if name not in onSite and name not in offSite]
    for name, reason in sorted(offSite.items()):
        why = ("it does not exist" if repository.text(name) is None else
               "DOCUMENTS puts it on the site" if name in onSite else
               "it gives no reason" if not reason.strip() else None)
        if why:
            findings.append(finding(SITE_HOOK, 1, "document-row-stale", f"OFF_SITE's row {name}: {why}"))
    return findings


def announcements(repository):
    """The announcements, as paths relative to @p repository."""
    return sorted(path.relative_to(repository.root).as_posix()
                  for path in (repository.root / ANNOUNCEMENTS).glob("*.md"))


def newsFindings(repository):
    """The findings of the announcements: each is included by its news page, which is a row of the nav."""
    findings, nav = [], {match.group("page") for match in NAV_ROW.finditer(repository.text(MKDOCS) or "")}
    for name in announcements(repository):
        page = f"{NEWS}/{pathlib.PurePosixPath(name).name}"
        include = f'--8<-- "{name}"'
        missing = []
        if include not in (line.rstrip() for line in (repository.text(f"{SITE_PAGES}/{page}") or "").splitlines()):
            missing.append(f"{SITE_PAGES}/{page}, holding {include} on a line of its own")
        if page not in nav:
            missing.append(f"its row under News in {MKDOCS}'s nav, - <title>: {page}")
        if missing:
            findings.append(finding(name, 1, "news-unlisted", "no news page shows it; add " + ", and ".join(missing)))
    return findings


def readGeneratedBlocks(repository):
    """The registry's rows: page -> the names of its generated blocks."""
    blocks = {}
    for line in (repository.text(GENERATED_BLOCKS) or "").splitlines():
        if line.strip() and not line.lstrip().startswith("#"):
            block, page = line.split()[:2]
            blocks.setdefault(page, set()).add(block)
    return blocks


def readTables(repository):
    """Fills @p repository with the presets, cache options, labels and generated blocks the tree defines."""
    presets = json.loads(repository.text("CMakePresets.json") or "{}")
    for kind in ("configurePresets", "buildPresets", "testPresets", "workflowPresets", "packagePresets"):
        repository.presets |= {preset["name"] for preset in presets.get(kind, [])}
    for pattern in ("**/*.cmake", "**/CMakeLists.txt"):
        for path in repository.root.glob(pattern):
            relative = path.relative_to(repository.root)
            if "out" in relative.parts or "vendor" in relative.parts:
                continue
            text = path.read_text(encoding="utf-8", errors="replace")
            repository.options |= set(re.findall(r"\b(?:isoline_option|option)\(\s*(\w+)", text))
            repository.options |= set(re.findall(r"\bset\(\s*(\w+)\s+[^)]*?\bCACHE\b", text))
            for quoted, bare in re.findall(r"\bLABELS\s+(?:\"([^\"]*)\"|([\w;-]+))", text):
                repository.labels |= {label for label in (quoted or bare).split(";") if label and "$" not in label}
    installTest = repository.text(CORE_CPP_OPTION_SOURCE) or ""
    repository.options |= set(re.findall(r"^\s*-D(CORE_CPP_\w+)=", installTest, re.MULTILINE))
    repository.generatedBlocks = readGeneratedBlocks(repository)


def check(repository):
    """Every finding of the repository's pages, README, command files and examples."""
    findings, shown = [], set()
    pages = sorted((repository.root / SITE_PAGES).rglob("*.md"))
    for page in pages:
        name = page.relative_to(repository.root).as_posix()
        findings += pageFindings(repository, name, page.read_text(encoding="utf-8"), shown)
    for name in announcements(repository):
        findings += pageFindings(repository, name, repository.text(name), shown)
    for name in ["README.md"] + siteDocuments(repository):
        text = repository.text(name)
        if text is not None:
            findings += readmeFindings(repository, name, text, shown)
    for command in sorted((repository.root / COMMANDS).glob("*.sh")):
        name = command.relative_to(repository.root).as_posix()
        findings += commandFindings(repository, name, command.read_text(encoding="utf-8"))
    findings += exampleFindings(repository)
    findings += gatedFindings(repository)
    findings += laneFindings(repository)
    findings += newsFindings(repository)
    findings += documentFindings(repository)
    findings += [finding(name.partition(":")[0], 1, "orphan-example", f"no page shows {name}")
                 for name in sorted(shownBy(repository.root) - shown)]
    if not pages:
        findings.append(finding("website", 1, "fence-not-included", "no page to check"))
    return findings


def main(arguments):
    """Checks the repository named, else the one this script is in."""
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--manifest", type=pathlib.Path, help="the build tree's docs-examples-manifest.txt")
    parser.add_argument("repository", nargs="?", type=pathlib.Path,
                        default=pathlib.Path(__file__).resolve().parent.parent)
    options = parser.parse_args(arguments)
    repository = Repository(options.repository.resolve())
    readTables(repository)
    if options.manifest:
        repository.tested, repository.lanes = readManifest(options.manifest)
    findings = check(repository)
    for item in findings:
        print(item, file=sys.stderr)
    return 1 if findings else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
