#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Proves the two pymdownx.snippets options the website relies on, at the version the lock pins.

The pages show code only by including it (mkdocs.yml), so two promises of the extension carry the website:
- check_paths: an include of a file that does not exist fails the build, rather than leaving a hole in the page;
- dedent_subsections: a region indented in its file (the body of a function) is shown from its own left margin.

This builds the fixture project under testdata/mkdocs-snippets/, whose snippet options must be the website's own,
once as it is and once with an include of a missing file.

Usage: mkdocs-snippets_test.py --python <a Python whose environment has the pinned MkDocs>
Exit 0: both options hold.
"""

import argparse
import html
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parent
FIXTURE = HERE / "testdata" / "mkdocs-snippets"


def snippetOptions(mkdocsYml):
    """The `pymdownx.snippets:` block of the MkDocs configuration text @p mkdocsYml, as its lines."""
    match = re.search(r"^  - pymdownx\.snippets:\n((?:      .*\n)+)", mkdocsYml, re.MULTILINE)
    if not match:
        raise ValueError("no pymdownx.snippets block")
    return match.group(1).splitlines()


def build(python, project):
    """Builds the MkDocs project in @p project strictly with @p python, and returns the completed process."""
    return subprocess.run([python, "-m", "mkdocs", "build", "--strict", "--quiet", "--site-dir", "site"],
                          cwd=project, capture_output=True, text=True, check=False,
                          env={"PATH": "/usr/bin:/bin", "NO_MKDOCS_2_WARNING": "1"})


def codeOf(page):
    """The text of the first code block in the built HTML @p page."""
    block = re.search(r"<code>(.*?)</code>", page, re.DOTALL)
    return html.unescape(re.sub(r"<[^>]+>", "", block.group(1)))


class Snippets(unittest.TestCase):
    """The fixture project, built."""

    ## The Python that runs MkDocs, from --python.
    python = None

    def setUp(self):
        self.scratch = tempfile.TemporaryDirectory()
        self.project = pathlib.Path(self.scratch.name) / "project"
        shutil.copytree(FIXTURE, self.project)

    def tearDown(self):
        self.scratch.cleanup()

    def test_fixture_uses_the_website_options(self):
        website = snippetOptions((ROOT / "mkdocs.yml").read_text(encoding="utf-8"))
        self.assertEqual(snippetOptions((FIXTURE / "mkdocs.yml").read_text(encoding="utf-8")), website)

    def test_indented_section_renders_dedented(self):
        completed = build(self.python, self.project)
        self.assertEqual(completed.returncode, 0, completed.stderr)
        page = (self.project / "site" / "index.html").read_text(encoding="utf-8")
        self.assertEqual(codeOf(page).splitlines()[:2], ["int const answer = 42;", "return answer - 42;"])

    def test_missing_file_fails_the_build(self):
        page = self.project / "pages" / "index.md"
        page.write_text(page.read_text(encoding="utf-8").replace("indented.cpp", "missing.cpp"), encoding="utf-8")
        completed = build(self.python, self.project)
        self.assertNotEqual(completed.returncode, 0)
        self.assertIn("missing.cpp", completed.stderr + completed.stdout)


def main():
    """Runs the tests with the Python named by --python."""
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--python", required=True, help="a Python whose environment has the pinned MkDocs")
    arguments, rest = parser.parse_known_args()
    Snippets.python = arguments.python
    unittest.main(argv=[sys.argv[0], *rest])


if __name__ == "__main__":
    main()
