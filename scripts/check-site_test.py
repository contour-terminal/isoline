#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Tests check-site.py on small built sites: one case per finding, and the links it must read as the site's own."""

import functools
import http.server
import importlib.util
import io
import json
import pathlib
import tempfile
import threading
import unittest
import urllib.error

HERE = pathlib.Path(__file__).resolve().parent
SPEC = importlib.util.spec_from_file_location("checkSite", HERE / "check-site.py")
checkSite = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(checkSite)

## The site every case starts from: a home page that links a guide, which has a heading the home page links to.
SITE = {
    "index.html": '<a href="guide/">Guide</a> <a href="guide/#limits">Limits</a> <link href="assets/site.css">',
    "guide/index.html": '<h2 id="limits">Limits</h2> <a href="../">Home</a>',
    "assets/site.css": "body {}",
}


class Sites(unittest.TestCase):
    """checkSite() on a scratch site."""

    def rules(self, changes=None, allow=None):
        """The rules found in SITE with @p changes (a file of None is removed)."""
        files = dict(SITE, **(changes or {}))
        with tempfile.TemporaryDirectory() as scratch:
            root = pathlib.Path(scratch)
            for name, text in files.items():
                if text is not None:
                    (root / name).parent.mkdir(parents=True, exist_ok=True)
                    (root / name).write_text(text, encoding="utf-8")
            findings, _ = checkSite.checkSite(root, allow=allow)
        return [item.split(": ")[1] for item in findings]

    def test_every_rule_is_tested(self):
        tested = {name[len("test_"):].replace("_", "-") for name in dir(self) if name.startswith("test_")}
        tested |= {name[len("test_"):].replace("_", "-") for name in dir(Remote) if name.startswith("test_")}
        self.assertEqual(set(checkSite.RULES) - tested, set())

    def test_clean(self):
        self.assertEqual(self.rules(), [])

    def test_broken_link(self):
        self.assertEqual(self.rules({"guide/index.html": SITE["guide/index.html"] + '<a href="../gone/">x</a>'}),
                         ["broken-link"])

    def test_link_out_of_the_site(self):
        self.assertEqual(self.rules({"index.html": SITE["index.html"] + '<a href="../../etc/">x</a>'}),
                         ["broken-link"])

    def test_broken_fragment(self):
        self.assertEqual(self.rules({"index.html": SITE["index.html"] + '<a href="guide/#no-such-heading">x</a>'}),
                         ["broken-fragment"])

    def test_same_page_fragment(self):
        self.assertEqual(self.rules({"guide/index.html": SITE["guide/index.html"] + '<a href="#nope">x</a>'}),
                         ["broken-fragment"])

    def test_unreachable_page(self):
        self.assertEqual(self.rules({"orphan.html": "<p>alone</p>"}), ["unreachable-page"])

    def test_allowed_unreachable_page(self):
        self.assertEqual(self.rules({"404.html": "<p>gone</p>"}, allow={"404.html": "the server's"}), [])

    def test_stale_allow_row(self):
        self.assertEqual(self.rules(allow={"404.html": "the server's"}), ["stale-allow-row"])

    def test_site_url_absolute(self):
        link = '<a href="https://contour-terminal.github.io/isoline/guide/#limits">x</a>'
        self.assertEqual(self.rules({"index.html": SITE["index.html"] + link}), [])

    def test_site_url_absolute_broken(self):
        link = '<a href="https://contour-terminal.github.io/isoline/api/">x</a>'
        self.assertEqual(self.rules({"index.html": SITE["index.html"] + link}), ["broken-link"])

    def test_server_absolute(self):
        self.assertEqual(self.rules({"index.html": SITE["index.html"] + '<a href="/isoline/guide/">x</a>'}), [])
        self.assertEqual(self.rules({"index.html": SITE["index.html"] + '<a href="/other/">x</a>'}), ["broken-link"])

    def test_ignored_and_external(self):
        links = '<a href="mailto:a@b.c">m</a> <a href="https://example.com/">e</a>'
        self.assertEqual(self.rules({"index.html": SITE["index.html"] + links}), [])

    def test_allowed_broken_fragment(self):
        changes = {"guide/index.html": SITE["guide/index.html"] + '<a href="#index_~">x</a>'}
        self.assertEqual(self.rules(changes, allow={"guide/*.html#index_*": "a generator's own"}), [])
        self.assertEqual(self.rules(allow={"guide/*.html#index_*": "a generator's own"}), ["stale-allow-row"])

    def test_allow_row_needs_a_reason(self):
        with self.assertRaises(ValueError):
            checkSite.readAllow("404.html\n")


class Remote(unittest.TestCase):
    """--external and --live."""

    def test_external_unreachable(self):
        def opener(request, timeout):
            del timeout
            if "gone" in request.full_url:
                raise urllib.error.HTTPError(request.full_url, 404, "Not Found", {}, io.BytesIO())
            if "robot" in request.full_url:
                raise urllib.error.HTTPError(request.full_url, 403, "Forbidden", {}, io.BytesIO())
            return io.BytesIO()

        findings = checkSite.checkExternal(["https://a.example/", "https://a.example/gone", "https://robot.example/"],
                                           opener=opener)
        self.assertEqual([item.split(": ")[1] for item in findings], ["external-unreachable"])

    def test_external_deadline(self):
        times = iter([0, checkSite.EXTERNAL_DEADLINE + 1])
        findings = checkSite.checkExternal(["https://a.example/"], opener=None, clock=lambda: next(times))
        self.assertIn("deadline", findings[0])

    def serve(self, version):
        """A local server on port 0, serving a site whose version.json names @p version: its URL and server."""
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        (pathlib.Path(scratch.name) / "version.json").write_text(json.dumps({"version": version}), encoding="utf-8")

        class Quiet(http.server.SimpleHTTPRequestHandler):
            """The handler, without a log line per request."""

            def log_message(self, *arguments):
                del arguments

        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0),
                                                 functools.partial(Quiet, directory=scratch.name))
        server.timeout = 5
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        self.addCleanup(server.server_close)
        self.addCleanup(server.shutdown)
        return f"http://127.0.0.1:{server.server_address[1]}/"

    def test_live(self):
        self.assertEqual(checkSite.checkLive(self.serve("0.1.0"), "0.1.0"), [])

    def test_live_version_mismatch(self):
        findings = checkSite.checkLive(self.serve("0.0.9"), "0.1.0")
        self.assertEqual([item.split(": ")[1] for item in findings], ["live-version-mismatch"])


if __name__ == "__main__":
    unittest.main()
