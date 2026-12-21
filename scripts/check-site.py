#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Checks the website as it was built (MkDocs into <site>): its links, their fragments, and that every page is reached.

MkDocs --strict checks the links between the Markdown pages; this checks what was built, every page included, so a
link that only the theme, a hook or a later generator writes is held too:
- every href and src of every HTML page names a file of the site, and a fragment names an id or name on that page;
  links under --site-url are read as the local site;
- every HTML page is reachable from index.html by those links, but for the rows of --allow
  (scripts/site-unreachable.txt, `<path> <reason>`); a row `<page>#<fragment> <reason>` allows a broken fragment of a
  generator's own making on the linking page; a row that matches nothing is itself a finding;
- with --external, every link outside the site answers (weekly in CI, never on a pull request);
- with --live <url> --expect-version <v>, the published site's version.json names that version.

Usage: check-site.py <site> [--site-url <url>] [--allow <file>] [--external] [--live <url> --expect-version <v>]
Exit 0: the site holds; 1: each finding is printed as <page>: <rule>: <what>; 2: the site cannot be read.
"""

import argparse
import fnmatch
import html.parser
import json
import pathlib
import posixpath
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

## Every finding, and what it means.
RULES = {
    "broken-link": "a link to a file the site does not hold",
    "broken-fragment": "a link to an id that the page it names does not hold",
    "unreachable-page": "an HTML page that no link from index.html leads to, and no allow row names",
    "stale-allow-row": "an allow row that names no unreachable page",
    "external-unreachable": "a link outside the site that does not answer (--external)",
    "live-version-mismatch": "the published site's version.json names another version (--live)",
}

## The site's address, under which links are read as the local site.
DEFAULT_SITE_URL = "https://contour-terminal.github.io/isoline/"

## Link schemes that name nothing to check.
IGNORED_SCHEMES = ("mailto", "javascript", "data", "tel")

## The attributes that link, per element.
LINK_ATTRIBUTES = {"a": "href", "link": "href", "script": "src", "img": "src", "source": "src", "iframe": "src"}

## How long one external request may take, and all of them together, in seconds.
EXTERNAL_TIMEOUT = 20
EXTERNAL_DEADLINE = 600

## What external requests call themselves.
USER_AGENT = "isoline-site-check (+https://github.com/contour-terminal/isoline)"


class Page(html.parser.HTMLParser):
    """The links and the ids of one HTML page."""

    def __init__(self):
        super().__init__(convert_charrefs=True)
        self.links = []
        self.ids = set()

    def handle_starttag(self, tag, attrs):
        """Records the tag's link and its id."""
        attributes = dict(attrs)
        for name in ("id", "name"):
            if attributes.get(name) and (name == "id" or tag == "a"):
                self.ids.add(attributes[name])
        attribute = LINK_ATTRIBUTES.get(tag)
        if attribute and attributes.get(attribute):
            self.links.append((tag, attributes[attribute]))


def readPage(path):
    """The parsed HTML page at @p path."""
    page = Page()
    page.feed(path.read_text(encoding="utf-8", errors="replace"))
    return page


def finding(page, rule, what):
    """One finding, as the checker prints it."""
    assert rule in RULES, rule
    return f"{page}: {rule}: {what}"


def resolve(site, sitePrefix, pagePath, link):
    """What @p link, on the page @p pagePath (relative to the site), names.

    @return ("internal", path relative to the site or None when outside it, fragment), ("external", url, None), or
    (None, None, None) for a link with nothing to check.
    """
    parsed = urllib.parse.urlsplit(link)
    if parsed.scheme in IGNORED_SCHEMES:
        return None, None, None
    if parsed.scheme in ("http", "https"):
        if not link.startswith(sitePrefix):
            return "external", link, None
        parsed = urllib.parse.urlsplit(urllib.parse.urlsplit(sitePrefix).path + link[len(sitePrefix):])
    if parsed.netloc:
        return "external", link, None
    path = urllib.parse.unquote(parsed.path)
    if path.startswith("/"):
        # Absolute on the server: the site is served under the path of its URL (/isoline/).
        sitePath = urllib.parse.urlsplit(sitePrefix).path
        if not path.startswith(sitePath):
            return "internal", None, parsed.fragment
        target = posixpath.normpath(path[len(sitePath):] or ".")
    elif path:
        target = posixpath.normpath(posixpath.join(posixpath.dirname(pagePath), path))
    else:
        target = pagePath
    if target == "." or (site / target).is_dir():
        target = posixpath.join("" if target == "." else target, "index.html")
    if target.startswith("../"):
        return "internal", None, parsed.fragment
    return "internal", target, parsed.fragment


def readAllow(text):
    """The allow rows of @p text: pattern -> reason."""
    rows = {}
    for line in text.splitlines():
        if line.strip() and not line.lstrip().startswith("#"):
            pattern, _, reason = line.strip().partition(" ")
            if not reason.strip():
                raise ValueError(f"the allow row {pattern} gives no reason")
            rows[pattern] = reason.strip()
    return rows


def checkSite(site, siteUrl=DEFAULT_SITE_URL, allow=None):
    """The findings of the built site @p site, and the external links it holds."""
    sitePrefix = siteUrl if siteUrl.endswith("/") else siteUrl + "/"
    pages = {path.relative_to(site).as_posix(): readPage(path) for path in sorted(site.rglob("*.html"))}
    findings, external, edges = [], set(), {}
    allow, used = allow or {}, set()
    for name, page in pages.items():
        edges[name] = set()
        for _, link in page.links:
            kind, target, fragment = resolve(site, sitePrefix, name, link)
            if kind == "external":
                external.add(target)
                continue
            if kind is None:
                continue
            if target is None or not (site / target).is_file():
                findings.append(finding(name, "broken-link", link))
                continue
            edges[name].add(target)
            if fragment and target in pages and fragment not in pages[target].ids:
                matching = [pattern for pattern in allow if "#" in pattern
                            and fnmatch.fnmatchcase(f"{name}#{fragment}", pattern)]
                used |= set(matching)
                if not matching:
                    findings.append(finding(name, "broken-fragment", link))
    reached, pending = set(), ["index.html"] if "index.html" in pages else []
    while pending:
        current = pending.pop()
        if current in reached:
            continue
        reached.add(current)
        pending += [target for target in edges.get(current, ()) if target in pages]
    for name in sorted(set(pages) - reached):
        matching = [pattern for pattern in allow if "#" not in pattern and fnmatch.fnmatchcase(name, pattern)]
        used |= set(matching)
        if not matching:
            findings.append(finding(name, "unreachable-page", "no link from index.html leads here"))
    findings += [finding(pattern, "stale-allow-row", f"no unreachable page or broken fragment matches it ({reason})")
                 for pattern, reason in sorted(allow.items()) if pattern not in used]
    # A link the navigation repeats is one finding, not one per repetition.
    return list(dict.fromkeys(findings)), sorted(external)


def checkExternal(urls, opener=urllib.request.urlopen, clock=time.monotonic):
    """The findings of the external @p urls: each must answer within EXTERNAL_TIMEOUT, all within the deadline."""
    findings, deadline = [], clock() + EXTERNAL_DEADLINE
    for url in urls:
        if clock() > deadline:
            findings.append(finding(url, "external-unreachable", "not tried: the deadline passed"))
            continue
        request = urllib.request.Request(url, method="HEAD", headers={"User-Agent": USER_AGENT})
        try:
            with opener(request, timeout=EXTERNAL_TIMEOUT):
                pass
        except urllib.error.HTTPError as error:
            if error.code not in (403, 405, 429):  # refusing a robot, or HEAD, is an answer
                findings.append(finding(url, "external-unreachable", f"HTTP {error.code}"))
        except (urllib.error.URLError, OSError) as error:
            findings.append(finding(url, "external-unreachable", str(error)))
    return findings


def checkLive(url, expectedVersion, opener=urllib.request.urlopen):
    """The findings of the published site at @p url: its version.json must name @p expectedVersion."""
    address = url.rstrip("/") + "/version.json"
    try:
        request = urllib.request.Request(address, headers={"User-Agent": USER_AGENT})
        with opener(request, timeout=EXTERNAL_TIMEOUT) as response:
            published = json.loads(response.read().decode("utf-8"))
    except (urllib.error.URLError, OSError, ValueError) as error:
        return [finding(address, "live-version-mismatch", f"cannot read it: {error}")]
    if published.get("version") != expectedVersion:
        return [finding(address, "live-version-mismatch",
                        f"it serves {published.get('version')!r}, not {expectedVersion!r}")]
    return []


def main(arguments):
    """Checks the site @p arguments name."""
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("site", type=pathlib.Path, nargs="?")
    parser.add_argument("--site-url", default=DEFAULT_SITE_URL)
    parser.add_argument("--allow", type=pathlib.Path)
    parser.add_argument("--external", action="store_true")
    parser.add_argument("--live")
    parser.add_argument("--expect-version")
    options = parser.parse_args(arguments)
    if bool(options.live) != bool(options.expect_version):
        parser.error("--live and --expect-version go together")
    if not options.site and not options.live:
        parser.error("name a site, or --live")
    findings = []
    if options.site:
        if not (options.site / "index.html").is_file():
            print(f"check-site: {options.site} holds no index.html", file=sys.stderr)
            return 2
        try:
            allow = readAllow(options.allow.read_text(encoding="utf-8")) if options.allow else {}
        except (OSError, ValueError) as error:
            print(f"check-site: {error}", file=sys.stderr)
            return 2
        found, external = checkSite(options.site, options.site_url, allow)
        findings += found
        if options.external:
            findings += checkExternal(external)
    if options.live:
        findings += checkLive(options.live, options.expect_version)
    for item in findings:
        print(item, file=sys.stderr)
    return 1 if findings else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
