#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Tests the website's MkDocs hook (isoline.py): the version it stamps, and that the site is published only on purpose.

The second half reads .github/workflows/pages.yml: the publish job may run only on a push to master or a dispatch, never
on a schedule or a pull request, whatever triggers the workflow gains later.
"""

import importlib.util
import json
import pathlib
import re
import subprocess
import tempfile
import types
import unittest

HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parent.parent
SPEC = importlib.util.spec_from_file_location("isolineHook", HERE / "isoline.py")
hook = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(hook)

## The events on which the publish job may run.
PUBLISHING_EVENTS = {"push", "workflow_dispatch"}


def page(sourceUri):
    """A stand-in for MkDocs' Page, with the one attribute the hook reads."""
    return types.SimpleNamespace(file=types.SimpleNamespace(src_uri=sourceUri))


def jobCondition(workflow, job):
    """The `if:` of @p job in the workflow text @p workflow, or None when it has none."""
    block = re.search(rf"^  {job}:\n((?:    .*\n|\s*\n)*)", workflow, re.MULTILINE)
    if not block:
        raise ValueError(f"the workflow has no job {job}")
    condition = re.search(r"^    if: (.*)\n((?:      .*\n)*)", block.group(1), re.MULTILINE)
    if not condition:
        return None
    # A folded (>-) or literal (|) block scalar continues on the lines indented below the key.
    if condition.group(1).strip() in (">-", ">", "|", "|-"):
        return " ".join(line.strip() for line in condition.group(2).splitlines())
    return condition.group(1)


def publishingFindings(workflow):
    """What is wrong with how the publish job of @p workflow is gated: an empty list when it runs only on purpose."""
    condition = jobCondition(workflow, "publish")
    if condition is None:
        return ["the publish job has no if:"]
    findings = []
    if re.search(r"github\.event_name\s*!=", condition):
        findings.append("the publish job excludes events (!=) rather than naming the ones it runs on")
    events = set(re.findall(r"github\.event_name\s*==\s*'([\w-]+)'", condition))
    if not events:
        findings.append("the publish job names no event it runs on")
    findings += [f"the publish job runs on {event}" for event in sorted(events - PUBLISHING_EVENTS)]
    if "refs/heads/master" not in condition:
        findings.append("the publish job does not require master")
    return findings


class Version(unittest.TestCase):
    """projectVersion() and commitId()."""

    def test_version_from_project(self):
        self.assertEqual(hook.projectVersion("project(isoline\n    VERSION 0.1.0\n    LANGUAGES CXX)"), "0.1.0")

    def test_version_with_its_prerelease(self):
        cmakeLists = 'project(isoline\n    VERSION 1.0.0\n    LANGUAGES CXX)\nset(ISOLINE_VERSION_PRERELEASE "beta.1")\n'
        self.assertEqual(hook.projectVersion(cmakeLists), "1.0.0-beta.1")
        self.assertEqual(hook.projectVersion(cmakeLists.replace("beta.1", "")), "1.0.0")

    def test_missing_version_raises(self):
        with self.assertRaises(ValueError):
            hook.projectVersion("project(isoline LANGUAGES CXX)")

    def test_version_of_this_repository(self):
        self.assertRegex(hook.readVersion(), r"^\d+\.\d+\.\d+(?:-[0-9A-Za-z.]+)?$")

    def test_commit_prefers_github_sha(self):
        self.assertEqual(hook.commitId({"GITHUB_SHA": "abc123"}, runGit=lambda: "def456"), "abc123")

    def test_commit_from_git(self):
        self.assertEqual(hook.commitId({}, runGit=lambda: "def456"), "def456")

    def test_commit_unknown_without_git(self):
        def noGit():
            raise subprocess.CalledProcessError(128, ["git", "rev-parse", "HEAD"])

        def noExecutable():
            raise FileNotFoundError("git")

        self.assertEqual(hook.commitId({}, runGit=noGit), "unknown")
        self.assertEqual(hook.commitId({}, runGit=noExecutable), "unknown")


class Events(unittest.TestCase):
    """The three MkDocs events."""

    def test_footer_carries_version(self):
        config = hook.on_config({"copyright": None})
        self.assertIn(hook.readVersion(), config["copyright"])
        self.assertIn("pre-release", config["copyright"])

    def test_home_marker_replaced(self):
        text = f"Version {hook.VERSION_MARKER}."
        self.assertEqual(hook.on_page_markdown(text, page("index.md"), {}, None), f"Version {hook.readVersion()}.")

    def test_marker_elsewhere_kept(self):
        text = f"Version {hook.VERSION_MARKER}."
        self.assertEqual(hook.on_page_markdown(text, page("embedding.md"), {}, None), text)

    def test_version_json_written(self):
        with tempfile.TemporaryDirectory() as site:
            hook.on_post_build({"site_dir": site})
            written = json.loads((pathlib.Path(site) / "version.json").read_text(encoding="utf-8"))
        self.assertEqual(written["version"], hook.readVersion())
        self.assertTrue(written["commit"])


class Documents(unittest.TestCase):
    """The repository's documents on the site: each stub filled with its document, its links rewritten."""

    def target(self, target, document="docs/embedding.md", page="reference/embedding.md"):
        """Where @p target, a link of @p document, leads from @p page."""
        return hook.siteTarget(target, document, page)

    def test_link_to_another_document_stays_on_site(self):
        self.assertEqual(self.target("conformance.md#the-oracle"), "conformance.md#the-oracle")

    def test_link_from_another_directory(self):
        self.assertEqual(self.target("embedding.md", page="guides/limits.md"), "../reference/embedding.md")

    def test_link_to_other_file_leads_to_github(self):
        self.assertEqual(self.target("platform.md#fault-handling"),
                         hook.REPOSITORY_FILES + "docs/platform.md#fault-handling")
        self.assertEqual(self.target("../src/isoline/api/Store.hpp"), hook.REPOSITORY_FILES + "src/isoline/api/Store.hpp")

    def test_urls_and_fragments_kept(self):
        for target in ("https://github.com/WebAssembly/spec", "#life-cycle", "mailto:x@example.org", "/api/"):
            self.assertEqual(self.target(target), target)

    def test_link_out_of_repository_refused(self):
        with self.assertRaises(ValueError):
            self.target("../../elsewhere.md")

    def test_code_left_alone(self):
        text = ("See [the platform](platform.md) and `[x](y.md)`.\n```cpp\nauto f = [x](int y) { return y; };\n```\n"
                "~~~~\n[a](b.md)\n~~~\n~~~~\n[c](d.md)\n")
        expected = (f"See [the platform]({hook.REPOSITORY_FILES}docs/platform.md) and `[x](y.md)`.\n```cpp\n"
                    "auto f = [x](int y) { return y; };\n```\n~~~~\n[a](b.md)\n~~~\n~~~~\n"
                    f"[c]({hook.REPOSITORY_FILES}docs/d.md)\n")
        self.assertEqual(hook.siteLinks(text, "docs/embedding.md", "reference/embedding.md"), expected)

    def test_stub_filled_with_its_document(self):
        stub = page("reference/conformance.md")
        text = (ROOT / "website/reference/conformance.md").read_text(encoding="utf-8")
        filled = hook.on_page_markdown(text, stub, {}, None)
        self.assertTrue(filled.startswith("# "))
        self.assertEqual(stub.edit_url, hook.REPOSITORY_EDIT + "docs/conformance.md")

    def test_stub_and_row_must_agree(self):
        stub = "<!-- The site shows docs/{}.md here: website/hooks/isoline.py, DOCUMENTS. -->\n"
        with self.assertRaises(ValueError):
            hook.documentOf("reference/unlisted.md", stub.format("unlisted"))
        with self.assertRaises(ValueError):
            hook.documentOf("reference/embedding.md", stub.format("conformance"))
        with self.assertRaises(ValueError):
            hook.documentOf("reference/embedding.md", "# A page of its own\n")
        self.assertIsNone(hook.documentOf("index.md", "# Home\n"))

    def test_every_document_has_its_stub_and_nav_row(self):
        nav = (ROOT / "mkdocs.yml").read_text(encoding="utf-8")
        for stub, document in hook.DOCUMENTS.items():
            self.assertTrue((ROOT / document).is_file(), document)
            self.assertTrue((ROOT / "website" / stub).is_file(), stub)
            self.assertIn(f": {stub}\n", nav, stub)


class News(unittest.TestCase):
    """The news index: a link to each news page the nav lists."""

    NAV = [{"Home": "index.md"},
           {"News": ["news/index.md", {"Isoline 1.0": "news/1.0.md"}, "news/0.9.md"]},
           {"Reference": [{"Cache": "reference/cache.md"}]}]

    def test_news_pages_listed_in_nav_order(self):
        self.assertEqual(hook.newsList(self.NAV), "- [Isoline 1.0](1.0.md)\n- [0.9](0.9.md)")

    def test_no_news(self):
        self.assertEqual(hook.newsList([{"News": ["news/index.md"]}]), hook.NO_NEWS)
        self.assertEqual(hook.newsList(None), hook.NO_NEWS)

    def test_index_marker_replaced(self):
        text = f"# News\n\n{hook.NEWS_MARKER}\n"
        filled = hook.on_page_markdown(text, page(hook.NEWS_INDEX), {"nav": self.NAV}, None)
        self.assertEqual(filled, "# News\n\n- [Isoline 1.0](1.0.md)\n- [0.9](0.9.md)\n")

    def test_news_page_shows_its_announcement(self):
        include = '--8<-- "docs/announcements/1.0.md"\n'
        self.assertEqual(hook.announcementOf("news/1.0.md", include), "docs/announcements/1.0.md")
        self.assertIsNone(hook.announcementOf("news/0.9.md", include))
        self.assertIsNone(hook.announcementOf("reference/1.0.md", include))
        self.assertIsNone(hook.announcementOf("news/1.0.md", "# Isoline 1.0\n" + include))

    def test_announcement_links_work_on_the_site(self):
        text = "See [embedding](../embedding.md#limits) and [the plan](../design/x.md)."
        self.assertEqual(hook.siteLinks(text, "docs/announcements/1.0.md", "news/1.0.md"),
                         "See [embedding](../reference/embedding.md#limits) and "
                         f"[the plan]({hook.REPOSITORY_FILES}docs/design/x.md).")

    def test_this_index_carries_the_marker(self):
        self.assertIn(hook.NEWS_MARKER, (ROOT / "website" / hook.NEWS_INDEX).read_text(encoding="utf-8"))


class Publishing(unittest.TestCase):
    """The publish job of pages.yml runs only on a push to master or a dispatch."""

    GOOD = (
        "jobs:\n  site:\n    runs-on: x\n  publish:\n    needs: site\n"
        "    if: github.ref == 'refs/heads/master' && "
        "(github.event_name == 'push' || github.event_name == 'workflow_dispatch')\n    runs-on: x\n"
    )

    def test_this_repository(self):
        self.assertEqual(publishingFindings((ROOT / ".github/workflows/pages.yml").read_text(encoding="utf-8")), [])

    def test_named_events_pass(self):
        self.assertEqual(publishingFindings(self.GOOD), [])

    def test_schedule_refused(self):
        workflow = self.GOOD.replace("'workflow_dispatch'", "'schedule'")
        self.assertIn("the publish job runs on schedule", publishingFindings(workflow))

    def test_excluding_events_refused(self):
        workflow = self.GOOD.replace(
            "(github.event_name == 'push' || github.event_name == 'workflow_dispatch')",
            "github.event_name != 'pull_request'",
        )
        self.assertTrue(any("excludes events" in finding for finding in publishingFindings(workflow)))

    def test_ungated_refused(self):
        self.assertEqual(publishingFindings("jobs:\n  publish:\n    runs-on: x\n"), ["the publish job has no if:"])


if __name__ == "__main__":
    unittest.main()
