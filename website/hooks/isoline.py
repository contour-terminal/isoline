# SPDX-License-Identifier: Apache-2.0
"""The website's one MkDocs hook (mkdocs.yml, `hooks:`): it stamps the site with the version it documents.

Until 1.0 there is one site, built from master, so a reader must be able to tell which version a page describes:
- the footer of every page carries the project version and says it is a pre-release (on_config);
- the home page's `<!-- isoline-version -->` marker becomes that version (on_page_markdown);
- the built site holds version.json, {"version", "commit"}, which `check-site.py --live` reads (on_post_build).

The version is the one CMakeLists.txt's project() declares. The commit is GITHUB_SHA in CI, else `git rev-parse HEAD`,
else "unknown", so that a tree without .git (a release archive) still builds.

Only the standard library is imported, so that importing the hook needs nothing the lock does not pin.
"""

import json
import os
import pathlib
import re
import subprocess

ROOT = pathlib.Path(__file__).resolve().parent.parent.parent

## The marker on the home page that becomes the version.
VERSION_MARKER = "<!-- isoline-version -->"

## The page that may carry VERSION_MARKER, as MkDocs names it (relative to docs_dir).
HOME_PAGE = "index.md"

## The file the built site holds, beside index.html.
VERSION_FILE = "version.json"

PROJECT_VERSION = re.compile(r"\bproject\s*\(\s*isoline\b[^)]*?\bVERSION\s+([0-9]+(?:\.[0-9]+){1,3})", re.DOTALL)


def projectVersion(cmakeLists):
    """The version that @p cmakeLists, the text of CMakeLists.txt, gives project(isoline).

    Raises ValueError when it declares none, so that a site is never stamped with a guess.
    """
    match = PROJECT_VERSION.search(cmakeLists)
    if not match:
        raise ValueError("CMakeLists.txt declares no project(isoline VERSION <x.y.z>)")
    return match.group(1)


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


def readVersion():
    """The project version of this repository."""
    return projectVersion((ROOT / "CMakeLists.txt").read_text(encoding="utf-8"))


def on_config(config):
    """Puts the version into the footer of every page."""
    config["copyright"] = footer(readVersion())
    return config


def on_page_markdown(markdown, page, config, files):
    """Replaces the version marker on the home page."""
    del config, files
    if page.file.src_uri == HOME_PAGE:
        return stampHome(markdown, readVersion())
    return markdown


def on_post_build(config):
    """Writes version.json into the built site."""
    path = pathlib.Path(config["site_dir"]) / VERSION_FILE
    path.write_text(versionDocument(readVersion(), commitId(os.environ)), encoding="utf-8")
