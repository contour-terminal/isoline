# SPDX-License-Identifier: Apache-2.0
"""The website's one MkDocs hook (mkdocs.yml, `hooks:`): it stamps the site with the version it documents, and puts
the repository's reference documents onto it.

Until 1.0 there is one site, built from master, so a reader must be able to tell which version a page describes:
- the footer of every page carries the project version and says it is a pre-release (on_config);
- the home page's `<!-- isoline-version -->` marker becomes that version (on_page_markdown);
- the built site holds version.json, {"version", "commit"}, which `check-site.py --live` reads (on_post_build).

The version is the one CMakeLists.txt's project() declares, followed by `-<label>` where ISOLINE_VERSION_PRERELEASE
names a pre-release (1.0.0-beta.1). The commit is GITHUB_SHA in CI, else `git rev-parse HEAD`,
else "unknown", so that a tree without .git (a release archive) still builds.

The reference documents (docs/embedding.md, …) are written to be read on GitHub, where they live. Each is a row of
DOCUMENTS: a stub page under website/ that the hook fills with the document as it stands (on_page_markdown), each
relative link rewritten for the site (siteLinks()): to the page of another document of DOCUMENTS, else to the file on
GitHub. Their code blocks are checked as the README's are (scripts/check-site-pages.py reads DOCUMENTS). Every other
document of docs/ is a row of OFF_SITE, which says why the site does not show it.

The news index (NEWS_INDEX) lists the news pages, one link to each news/<slug>.md row of the nav, in the nav's order
(on_page_markdown). Each news page includes one announcement, docs/announcements/<slug>.md
(scripts/check-site-pages.py, news-unlisted), so that publishing one is its page and its nav row.

Only the standard library is imported, so that importing the hook needs nothing the lock does not pin.
"""

import json
import os
import pathlib
import posixpath
import re
import subprocess

ROOT = pathlib.Path(__file__).resolve().parent.parent.parent

## The marker on the home page that becomes the version.
VERSION_MARKER = "<!-- isoline-version -->"

## The page that may carry VERSION_MARKER, as MkDocs names it (relative to docs_dir).
HOME_PAGE = "index.md"

## The file the built site holds, beside index.html.
VERSION_FILE = "version.json"

## The repository's documents the site shows as they stand: the stub page (relative to docs_dir) -> the document
## (relative to the repository). Adding one is a row here, its stub, and its row of mkdocs.yml's nav.
DOCUMENTS = {
    "reference/embedding.md": "docs/embedding.md",
    "reference/debug-symbols.md": "docs/debug-symbols.md",
    "reference/c-api.md": "docs/c-api.md",
    "reference/cli.md": "docs/cli.md",
    "reference/cache.md": "docs/cache.md",
    "reference/wasi.md": "docs/wasi.md",
    "reference/modules.md": "docs/modules.md",
    "reference/performance.md": "docs/performance.md",
    "internals/component-model.md": "docs/design/component-model.md",
    "reference/conformance.md": "docs/conformance.md",
    "reference/cross-compiling.md": "docs/cross-compiling.md",
    "reference/stability.md": "docs/stability.md",
}

## The repository's documents (docs/*.md) the site does not show, each with why; a page's link to one leads to it on
## GitHub (siteTarget()). Every document is a row of DOCUMENTS or of this (scripts/check-site-pages.py).
OFF_SITE = {
    "docs/agent-protocol.md": "how agent sessions coordinate through GitHub: the project's process, not Isoline",
    "docs/debugging.md": "its code is editor configuration (Lua, TOML, Elisp, launch.json), which no CTest checks as "
                         "a site page's code must be; the debugging pages link it",
    "docs/building.md": "every build option and preset, for contributors; Get started builds as a reader does, and "
                        "links it",
    "docs/ci.md": "the CI lanes and how to dispatch them: for contributors",
    "docs/compile-cache.md": "caching Isoline's own compiles (Pace, ccache): for contributors; the cache's contract "
                             "links it",
    "docs/compiler.md": "the compiler's internals, linked from Security and the embedding contract; its Internals row "
                        "comes with its phase (D9 of the P16 plan)",
    "docs/fuzzing.md": "how Isoline is fuzzed: for contributors",
    "docs/garbage-collection.md": "the collector's internals, linked from the embedding contract and the performance "
                                  "report; its Internals row comes with its phase (D9)",
    "docs/inspecting-generated-code.md": "reading the code the compiler emits: for contributors; the performance "
                                         "report links it",
    "docs/interpreter.md": "the interpreter's internals, linked from the embedding contract; its Internals row comes "
                           "with its phase (D9)",
    "docs/javascript-guests.md": "JavaScript run as a guest by QuickJS, which Isoline's tests use and no guide shows "
                                 "yet; the performance report links it",
    "docs/language-features.md": "the C++26 features Isoline's source uses: for contributors; the modules page links "
                                 "it",
    "docs/mutation-testing.md": "how Isoline's tests are mutation-tested: for contributors",
    "docs/platform.md": "the platform layer's internals, linked from Platforms and Security",
    "docs/project-board.md": "the project board's fields and workflow: the project's process, not Isoline",
    "docs/threads.md": "the threads proposal's internals, linked from Use it in your app and the embedding contract",
    "docs/windows-gate.md": "the local Windows gate under wine: for contributors; Cross-compiling links it",
}

## The news index, and the marker on it that becomes the list of the news pages: every row of the nav under the
## index's directory, the index aside.
NEWS_INDEX = "news/index.md"
NEWS_MARKER = "<!-- isoline-news -->"

## A news page, news/<slug>.md, shows its announcement, docs/announcements/<slug>.md, by this include alone.
ANNOUNCEMENT_INCLUDE = re.compile(r'^--8<-- "(?P<announcement>docs/announcements/[^"/]+\.md)"\s*$')

## What the news index says while the nav lists no news page.
NO_NEWS = "Nothing has been announced yet."

## A document's stub: all its page holds, naming the document, so that a stub without its row (or a row whose stub
## names another document) fails the build instead of publishing an empty page.
STUB = re.compile(r"^<!-- The site shows (?P<document>\S+) here: website/hooks/isoline\.py, DOCUMENTS\. -->\s*$")

## Where a document's link to any other file of the repository leads on the site.
REPOSITORY_FILES = "https://github.com/contour-terminal/isoline/blob/master/"

## Where a document is edited, which its page's edit button leads to.
REPOSITORY_EDIT = "https://github.com/contour-terminal/isoline/edit/master/"

## A fence's opening or closing line: its run of backticks or tildes.
FENCE = re.compile(r"^\s*(`{3,}|~{3,})")

## On a line of text: a code span, which is left as it stands, or an inline link's (or image's) target.
CODE_OR_LINK = re.compile(r"(?P<code>(?P<ticks>`+).+?(?P=ticks))|(?P<open>\]\()(?P<target>[^()\s]+)\)")

## A target that leaves the repository: a URL, an address, or a fragment of the same page.
EXTERNAL = re.compile(r"^(?:[A-Za-z][A-Za-z0-9+.-]*:|#|/)")

PROJECT_VERSION = re.compile(r"\bproject\s*\(\s*isoline\b[^)]*?\bVERSION\s+([0-9]+(?:\.[0-9]+){1,3})", re.DOTALL)

## The pre-release label beside project(): set(ISOLINE_VERSION_PRERELEASE "beta.1"), empty for a release.
PRERELEASE = re.compile(r'\bset\s*\(\s*ISOLINE_VERSION_PRERELEASE\s+"([0-9A-Za-z.-]*)"\s*\)')


def projectVersion(cmakeLists):
    """The version that @p cmakeLists, the text of CMakeLists.txt, gives project(isoline), with its pre-release label.

    Raises ValueError when it declares none, so that a site is never stamped with a guess.
    """
    match = PROJECT_VERSION.search(cmakeLists)
    if not match:
        raise ValueError("CMakeLists.txt declares no project(isoline VERSION <x.y.z>)")
    prerelease = PRERELEASE.search(cmakeLists)
    return f"{match.group(1)}-{prerelease.group(1)}" if prerelease and prerelease.group(1) else match.group(1)


def commitId(environ, runGit=None):
    """The commit the site is built from: GITHUB_SHA in @p environ, else what @p runGit says HEAD is, else "unknown".

    @p runGit is a function that returns HEAD's id or raises OSError or CalledProcessError; by default it asks git.
    """
    if environ.get("GITHUB_SHA"):
        return environ["GITHUB_SHA"]
    runGit = runGit or gitHead
    try:
        return runGit() or "unknown"
    except (OSError, subprocess.CalledProcessError):
        return "unknown"


def gitHead():
    """HEAD's commit id in the repository this hook is in."""
    completed = subprocess.run(["git", "rev-parse", "HEAD"], cwd=ROOT, check=True, capture_output=True, text=True)
    return completed.stdout.strip()


def footer(version):
    """The footer line of every page for @p version."""
    return f"Isoline {version}, a pre-release: the API may still change."


def stampHome(markdown, version):
    """@p markdown with every version marker replaced by @p version."""
    return markdown.replace(VERSION_MARKER, version)


def versionDocument(version, commit):
    """The text of version.json."""
    return json.dumps({"version": version, "commit": commit}, indent=2) + "\n"


def siteTarget(target, document, page):
    """Where the link @p target of @p document leads from its site page @p page.

    A link to another document of DOCUMENTS leads to that document's page, any other file of the repository to that
    file on GitHub, each with its fragment; a URL or a fragment alone stays as it is. Raises ValueError for a link that
    leaves the repository, which no page could follow.
    """
    if EXTERNAL.match(target):
        return target
    path, hashMark, fragment = target.partition("#")
    resolved = posixpath.normpath(posixpath.join(posixpath.dirname(document), path))
    if resolved == ".." or resolved.startswith("../"):
        raise ValueError(f"{document}: the link {target} leaves the repository")
    pages = {source: stub for stub, source in DOCUMENTS.items()}
    if resolved in pages:
        return posixpath.relpath(pages[resolved], posixpath.dirname(page) or ".") + hashMark + fragment
    return REPOSITORY_FILES + resolved + hashMark + fragment


def siteLinks(markdown, document, page):
    """@p markdown, the text of @p document, with each relative link rewritten for its site page @p page (siteTarget()).

    Code blocks and code spans are left as they stand, so that code such as a lambda's `[x](int y)` is never read as a
    link.
    """
    lines, fence = [], None
    for line in markdown.split("\n"):
        opening = FENCE.match(line)
        if fence is None and opening:
            fence = opening.group(1)
        elif fence is not None:
            if opening and opening.group(1)[0] == fence[0] and len(opening.group(1)) >= len(fence) \
                    and not line.strip().lstrip(fence[0]):
                fence = None
        else:
            line = CODE_OR_LINK.sub(lambda match: match.group(0) if match.group("code") else
                                    match.group("open") + siteTarget(match.group("target"), document, page) + ")",
                                    line)
        lines.append(line)
    return "\n".join(lines)


def documentOf(page, markdown):
    """The document the page @p page, whose text is @p markdown, shows, or None for a page of its own.

    Raises ValueError when the page and DOCUMENTS disagree: a stub without its row, or a row whose page is not the
    stub naming its document.
    """
    stub = STUB.match(markdown)
    document = DOCUMENTS.get(page)
    if stub is None and document is None:
        return None
    if stub is None or document != stub.group("document"):
        raise ValueError(f"{page}: DOCUMENTS names {document}, the page is "
                         + (f"the stub of {stub.group('document')}" if stub else "no stub"))
    return document


def announcementOf(page, markdown):
    """The announcement the news page @p page, whose text is @p markdown, includes, or None for any other page.

    A news page is news/<slug>.md holding only the include of docs/announcements/<slug>.md; the hook then shows the
    announcement with its links rewritten for the page (siteLinks()), as it does a document, so that a link written
    for GitHub works on the site too.
    """
    include = ANNOUNCEMENT_INCLUDE.match(markdown.strip())
    if include is None or posixpath.dirname(page) != posixpath.dirname(NEWS_INDEX):
        return None
    announcement = include.group("announcement")
    return announcement if posixpath.basename(announcement) == posixpath.basename(page) else None


def navPages(nav):
    """Each (title, page) of the MkDocs nav @p nav, in its order; a row without a title has the title None."""
    for row in nav or []:
        if isinstance(row, str):
            yield None, row
        elif isinstance(row, dict):
            for title, value in row.items():
                if isinstance(value, list):
                    yield from navPages(value)
                else:
                    yield title, value


def newsList(nav):
    """The list the news index shows for the nav @p nav: a link to each news page, titled as the nav titles it."""
    directory = posixpath.dirname(NEWS_INDEX)
    rows = [(title or posixpath.splitext(posixpath.basename(page))[0], posixpath.relpath(page, directory))
            for title, page in navPages(nav)
            if posixpath.dirname(page) == directory and page != NEWS_INDEX]
    return "\n".join(f"- [{title}]({page})" for title, page in rows) if rows else NO_NEWS


def readVersion():
    """The project version of this repository."""
    return projectVersion((ROOT / "CMakeLists.txt").read_text(encoding="utf-8"))


def on_config(config):
    """Puts the version into the footer of every page."""
    config["copyright"] = footer(readVersion())
    return config


def on_page_markdown(markdown, page, config, files):
    """Replaces the version marker on the home page, the news marker on the news index (newsList()), a news page's
    include with its announcement (announcementOf()), and a document's stub with the document (DOCUMENTS)."""
    del files
    if page.file.src_uri == HOME_PAGE:
        return stampHome(markdown, readVersion())
    if page.file.src_uri == NEWS_INDEX:
        return markdown.replace(NEWS_MARKER, newsList(config["nav"]))
    announcement = announcementOf(page.file.src_uri, markdown)
    if announcement is not None:
        page.edit_url = REPOSITORY_EDIT + announcement
        return siteLinks((ROOT / announcement).read_text(encoding="utf-8"), announcement, page.file.src_uri)
    document = documentOf(page.file.src_uri, markdown)
    if document is not None:
        page.edit_url = REPOSITORY_EDIT + document
        return siteLinks((ROOT / document).read_text(encoding="utf-8"), document, page.file.src_uri)
    return markdown


def on_post_build(config):
    """Writes version.json into the built site."""
    path = pathlib.Path(config["site_dir"]) / VERSION_FILE
    path.write_text(versionDocument(readVersion(), commitId(os.environ)), encoding="utf-8")
