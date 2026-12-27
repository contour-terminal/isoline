#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Tests fetch-artifact.py against a GitHub of its own on this machine, whose storage stalls, cuts, trickles or
damages a transfer: what is repeated and from where, what fails at once, and that the token stays with the API."""

import contextlib
import hashlib
import http.server
import importlib.util
import io
import json
import pathlib
import re
import tempfile
import threading
import time
import unittest
import zipfile

SCRIPT = pathlib.Path(__file__).resolve().parent / "fetch-artifact.py"
SPEC = importlib.util.spec_from_file_location("fetchArtifact", SCRIPT)
fetchArtifact = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(fetchArtifact)

CONTENT = bytes(range(256)) * 4096  # 1 MiB
DIGEST = f"sha256:{hashlib.sha256(CONTENT).hexdigest()}"
TREE = {"id": 7, "name": "build-tree-x", "expired": False, "digest": DIGEST}


class GitHub(http.server.ThreadingHTTPServer):
    """The API and the storage. @p listings and @p transfers are what each request in turn gets, the last one again:
    a list of artifacts, a status or a (status, message, headers); and "whole", "stall", "cut", "trickle", "damaged",
    "ignore-range" or a status."""

    def __init__(self, listings, transfers):
        super().__init__(("127.0.0.1", 0), Handler)
        self.daemon_threads = True
        self.listings, self.transfers = list(listings), list(transfers)
        self.asked, self.ranges, self.tokens = [], [], []
        self.over = threading.Event()

    @staticmethod
    def next(answers):
        return answers.pop(0) if len(answers) > 1 else answers[0]


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *arguments):
        pass

    def answer(self, status, body=b"", **headers):
        self.send_response(status)
        for name, value in {"Content-Length": len(body), **headers}.items():
            self.send_header(name.replace("_", "-"), str(value))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        github = self.server
        github.asked.append(self.path)
        if self.path.startswith("/blob"):
            github.tokens.append(self.headers.get("Authorization"))
            github.ranges.append(self.headers.get("Range"))
            return self.blob(github.next(github.transfers))
        if self.headers.get("Authorization") != "Bearer secret":
            return self.answer(401)
        if self.path.endswith("/zip"):
            return self.answer(302, Location=f"http://127.0.0.1:{github.server_port}/blob?signature=1")
        listing = github.next(github.listings)
        if isinstance(listing, int):
            return self.answer(listing)
        if isinstance(listing, tuple):
            status, message, headers = listing
            return self.answer(status, json.dumps({"message": message}).encode(), **headers)
        return self.answer(200, json.dumps({"total_count": len(listing), "artifacts": listing}).encode())

    def blob(self, how):
        if isinstance(how, int):
            return self.answer(how)
        start = int(re.match(r"bytes=(\d+)-", self.headers.get("Range") or "bytes=0-")[1])
        if how == "ignore-range":
            start = 0
        body = CONTENT[start:]
        if not body:
            return self.answer(416)
        if how == "damaged":
            body = b"\xff" + body[1:]
        self.send_response(206 if start else 200)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        if how in ("whole", "ignore-range", "damaged"):
            return self.wfile.write(body)
        self.wfile.write(body[:len(body) // 2])
        self.wfile.flush()
        if how == "stall":
            self.server.over.wait(20)
        elif how == "trickle":
            with contextlib.suppress(OSError):
                for index in range(len(body) // 2, len(body)):
                    self.wfile.write(body[index:index + 1])
                    self.wfile.flush()
                    if self.server.over.wait(0.05):
                        break
        self.close_connection = True


class FetchArtifactTest(unittest.TestCase):
    def fetch(self, transfers=("whole",), listings=([TREE],), **limits):
        """(the bytes fetched, None when refused; what was printed; the server; the seconds it took)."""
        github = GitHub(listings, transfers)
        thread = threading.Thread(target=github.serve_forever, kwargs={"poll_interval": 0.01}, daemon=True)
        thread.start()
        limits = {"attemptSeconds": 5.0, "stallSeconds": 0.3, "pauseSeconds": 0.01, **limits}
        printed = io.StringIO()
        start = time.monotonic()
        try:
            with tempfile.TemporaryDirectory() as directory, contextlib.redirect_stdout(printed):
                output = pathlib.Path(directory) / "new" / "tree.zip"
                artifact = fetchArtifact.Artifact(f"http://127.0.0.1:{github.server_port}", "o/r", "5", "build-tree-x",
                                                  "secret", limits["stallSeconds"])
                try:
                    fetchArtifact.fetch(artifact, output, **limits)
                    content = output.read_bytes()
                except fetchArtifact.Refused as error:
                    content = None
                    print(f"refused: {error}")
        finally:
            seconds = time.monotonic() - start
            github.over.set()
            github.shutdown()
            github.server_close()
        return content, printed.getvalue(), github, seconds

    def test_fetchesTheNewestArtifactOfTheName(self):
        other = {**TREE, "name": "build-tree-xy", "id": 9}
        gone = {**TREE, "id": 8, "expired": True}
        content, printed, github, _ = self.fetch(listings=[[{**TREE, "id": 3}, TREE, other, gone]])
        self.assertEqual(content, CONTENT)
        self.assertIn("/repos/o/r/actions/runs/5/artifacts?name=build-tree-x&", github.asked[0])
        self.assertIn("/repos/o/r/actions/artifacts/7/zip", github.asked)
        self.assertIn(DIGEST, printed)

    def test_theTokenStaysWithTheApiAndTheSignedAddressOutOfTheLog(self):
        _, printed, github, _ = self.fetch(["cut", "whole"])
        self.assertEqual(github.tokens, [None, None])
        self.assertNotIn("signature", printed)

    def test_aFailedTransferGoesOnFromWhatHasArrived(self):
        half = len(CONTENT) // 2
        for how in ("stall", "cut"):
            with self.subTest(how=how):
                content, printed, github, seconds = self.fetch([how, "whole"])
                self.assertEqual(content, CONTENT)
                self.assertEqual(github.ranges, [None, f"bytes={half}-"])
                self.assertIn("attempt 1 of 3", printed)
                self.assertLess(seconds, 5)

    def test_aTrickleEndsWithTheAttemptsTime(self):
        content, printed, _, seconds = self.fetch(["trickle", "whole"], attemptSeconds=0.6)
        self.assertEqual(content, CONTENT)
        self.assertIn("not over in the attempt's time", printed)
        self.assertLess(seconds, 5)

    def test_aStorageWithoutRangesStartsOver(self):
        self.assertEqual(self.fetch(["cut", "ignore-range"])[0], CONTENT)

    def test_aDamagedFileIsFetchedAgainFromItsStart(self):
        content, printed, github, _ = self.fetch(["damaged", "whole"])
        self.assertEqual(content, CONTENT)
        self.assertEqual(github.ranges, [None, None])
        self.assertIn("its digest is", printed)

    def test_threeFailedAttemptsAreTheEnd(self):
        for transfers in (["stall"], ["damaged"], [503]):
            with self.subTest(transfers=transfers):
                content, printed, github, _ = self.fetch(transfers)
                self.assertIsNone(content)
                self.assertEqual(len(github.ranges), 3)
                self.assertIn("refused: 3 attempts failed", printed)

    def test_aRunWithoutTheArtifactFailsAtOnce(self):
        content, printed, github, seconds = self.fetch(listings=[[]])
        self.assertIsNone(content)
        self.assertIn("refused: the run has no such artifact", printed)
        # A second look for a listing that lags, and no attempt.
        self.assertEqual((len(github.asked), github.ranges), (2, []))
        self.assertLess(seconds, 2)
        self.assertEqual(self.fetch(listings=[[], [TREE]])[0], CONTENT)

    def test_aRefusedTokenFailsAtOnceAndAFailingApiIsAskedAgain(self):
        content, printed, github, _ = self.fetch(listings=[403])
        self.assertIsNone(content)
        self.assertIn("the job needs `actions: read`", printed)
        self.assertEqual(len(github.asked), 1)
        self.assertEqual(self.fetch(listings=[502, [TREE]])[0], CONTENT)

    def test_aRateLimitIsAskedAgainAndToldInTheApisWords(self):
        exceeded = "API rate limit exceeded for installation."
        for status, headers in ((403, {"Retry_After": 0}), (403, {"x_ratelimit_remaining": 0}),
                                (429, {"Retry_After": 0})):
            with self.subTest(status=status, headers=headers):
                limited = (status, exceeded, headers)
                content, printed, github, _ = self.fetch(listings=[limited, [TREE]])
                self.assertEqual(content, CONTENT)
                self.assertIn(f"attempt 1 of 3: the API answered {status} ({exceeded}), a rate limit", printed)
                self.assertNotIn("actions: read", printed)
                # One that stays ends with the attempts.
                content, printed, github, _ = self.fetch(listings=[limited])
                self.assertIsNone(content)
                self.assertEqual(len(github.asked), 3)
                self.assertIn("refused: 3 attempts failed", printed)

    def test_aRateLimitsWaitIsKeptWithinTheAttemptsTime(self):
        for wait, attemptSeconds, least in ((1, 5.0, 1.0), (3600, 0.5, 0.4)):
            with self.subTest(wait=wait):
                limited = (403, "slow down", {"Retry_After": wait})
                content, _, _, seconds = self.fetch(listings=[limited, [TREE]], attemptSeconds=attemptSeconds)
                self.assertEqual(content, CONTENT)
                self.assertGreaterEqual(seconds, least)
                self.assertLess(seconds, 5)

    def test_whatTheApiAsksToWait(self):
        spent = {"x-ratelimit-remaining": "0"}
        for headers, wait in (({}, None), ({"x-ratelimit-remaining": "12", "x-ratelimit-reset": "1060"}, None),
                              ({"Retry-After": "60", **spent, "x-ratelimit-reset": "1030"}, 60),
                              ({"Retry-After": "Wed, 21 Oct 2026 07:28:00 GMT"}, 0), (spent, 0),
                              ({**spent, "x-ratelimit-reset": "1060"}, 60), ({**spent, "x-ratelimit-reset": "900"}, 0)):
            with self.subTest(headers=headers):
                self.assertEqual(fetchArtifact.rateLimitSeconds(headers, now=lambda: 1000), wait)

    def test_a403ThatIsNoRateLimitFailsAtOnceInTheApisWords(self):
        denied = (403, "Resource not accessible\nby integration", {"x_ratelimit_remaining": 4999})
        content, printed, github, _ = self.fetch(listings=[denied])
        self.assertIsNone(content)
        self.assertEqual(len(github.asked), 1)
        self.assertIn("refused: the API answered 403 (Resource not accessible by integration); the job needs", printed)

    def test_anArtifactWithoutADigestIsRefused(self):
        self.assertIsNone(self.fetch(listings=[[{**TREE, "digest": None}]])[0])

    def test_theLimitsFitTheCallersStep(self):
        # .github/workflows/build.yml's steps have 45 minutes: the attempts, and ten and more to unpack.
        worst = fetchArtifact.ATTEMPTS * (fetchArtifact.ATTEMPT_SECONDS + fetchArtifact.STALL_SECONDS
                                          + fetchArtifact.PAUSE_SECONDS) + fetchArtifact.PAUSE_SECONDS
        self.assertLessEqual(worst, 35 * 60)

    def test_theMemberIsStreamed(self):
        with tempfile.TemporaryDirectory() as directory:
            archive = pathlib.Path(directory) / "a.zip"
            with zipfile.ZipFile(archive, "w") as made:
                made.writestr("build-tree.tar.zst", CONTENT)
            stream = io.BytesIO()
            fetchArtifact.member(archive, stream)
            self.assertEqual(stream.getvalue(), CONTENT)
            with zipfile.ZipFile(archive, "a") as made:
                made.writestr("second", b"")
            with self.assertRaises(fetchArtifact.Refused):
                fetchArtifact.member(archive, stream)


if __name__ == "__main__":
    unittest.main()
