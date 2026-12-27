#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Downloads one artifact of a workflow run, bounded and repeated (.github/actions/build-tree, docs/ci.md).

actions/download-artifact waits for a transfer without an overall limit: twice on 2026-12-27 a build tree's hung until
its step's 30 minutes were over, and the shard failed before its first test. This script gives each of ATTEMPTS attempts
ATTEMPT_SECONDS, ends one that receives nothing for STALL_SECONDS, and goes on in the next from the bytes it has. The
whole file is then held to the SHA-256 digest GitHub recorded for the upload; one that differs is fetched again from
its start. What no repetition can change ends it at once: a run without such an artifact, a token without the right. A
rate limit, which GitHub answers with 403 too, is a failed attempt: the next one waits as long as GitHub asks, though
not past the failed one's ATTEMPT_SECONDS.

  fetch   writes the artifact, the zip GitHub keeps it as, to --output. The environment names the run as a workflow's
          does (GITHUB_API_URL, GITHUB_REPOSITORY, GITHUB_RUN_ID) and holds a token in GITHUB_TOKEN with
          `actions: read`, which a fork's pull request can have. The token goes to the API alone, never to the storage
          the API redirects to.
  member  writes the zip's one file to standard output, so that a large one is unpacked without a copy on the disk.

Usage: python3 -I scripts/fetch-artifact.py fetch --name <artifact> --output <file.zip>
       python3 -I scripts/fetch-artifact.py member <file.zip> | ...
"""

import argparse
import hashlib
import http.client
import json
import os
import pathlib
import shutil
import sys
import time
import urllib.error
import urllib.parse
import urllib.request
import zipfile

ATTEMPTS = 3
ATTEMPT_SECONDS = 600.0
STALL_SECONDS = 60.0
# Between two attempts, and before the second and last look for an artifact the run does not list.
PAUSE_SECONDS = 10.0
CHUNK_BYTES = 1 << 20
PROGRESS_SECONDS = 30.0
# Answers of the API that asking again does not change, but for a rate limit's (rateLimitSeconds).
FINAL_STATUS = (400, 401, 403, 404, 410)
# The most that is read of an error's body.
ERROR_BYTES = 1 << 16


class Refused(Exception):
    """No further attempt can succeed."""


class Failed(Exception):
    """This attempt failed; another may succeed, after @p waitSeconds where the API asked for a wait."""

    def __init__(self, reason, waitSeconds=0.0):
        super().__init__(reason)
        self.waitSeconds = waitSeconds


class NoRedirect(urllib.request.HTTPRedirectHandler):
    """Leaves a redirect to the caller: followed by urllib, it would take the API's token along."""

    def redirect_request(self, req, fp, code, msg, headers, newurl):
        return None


def headerNumber(headers, name):
    """The number the header @p name of @p headers holds, None without one."""
    value = (headers.get(name) or "").strip()
    return int(value) if value.isascii() and value.isdigit() else None


def rateLimitSeconds(headers, now=time.time):
    """How long the API's error with @p headers asks to wait, 0 when it does not say, None when it is no rate limit."""
    if headers.get("Retry-After") is not None:
        return float(headerNumber(headers, "Retry-After") or 0)
    if headerNumber(headers, "x-ratelimit-remaining") != 0:
        return None
    reset = headerNumber(headers, "x-ratelimit-reset")
    return 0.0 if reset is None else max(0.0, reset - now())


def messageOf(error):
    """What the API says in the body of @p error, an HTTPError, on one line, and its status line's reason without one."""
    try:
        message = json.loads(error.read(ERROR_BYTES))["message"]
    except (OSError, http.client.HTTPException, ValueError, KeyError, TypeError):
        message = None
    return " ".join(str(message or error.reason).split())


class Artifact:
    """The artifact @p name of the run @p run of @p repository, read through @p api with @p token."""

    def __init__(self, api, repository, run, name, token, stallSeconds=STALL_SECONDS):
        self._base = f"{api.rstrip('/')}/repos/{repository}/actions"
        self._run = run
        self._name = name
        self._token = token
        self._stallSeconds = stallSeconds
        self._opener = urllib.request.build_opener(NoRedirect)

    def _ask(self, path):
        """The API's answer to @p path, an http.client.HTTPResponse, or the HTTPError of a redirect."""
        request = urllib.request.Request(f"{self._base}{path}", headers={
            "Authorization": f"Bearer {self._token}", "Accept": "application/vnd.github+json",
            "X-GitHub-Api-Version": "2022-11-28", "User-Agent": "fetch-artifact"})
        try:
            return self._opener.open(request, timeout=self._stallSeconds)
        except urllib.error.HTTPError as error:
            if error.code in (301, 302, 303, 307, 308):
                return error
            answered = f"the API answered {error.code} ({messageOf(error)})"
            wait = rateLimitSeconds(error.headers) if error.code in (403, 429) else None
            if wait is not None:
                raise Failed(f"{answered}, a rate limit", wait) from None
            if error.code in FINAL_STATUS:
                raise Refused(f"{answered}; the job needs `actions: read`") from None
            raise Failed(answered) from None

    def find(self):
        """The run's newest artifact of the name as the API describes it, None where it has none."""
        query = urllib.parse.urlencode({"name": self._name, "per_page": 100})
        with self._ask(f"/runs/{self._run}/artifacts?{query}") as answer:
            listed = json.loads(answer.read())["artifacts"]
        usable = [artifact for artifact in listed if artifact["name"] == self._name and not artifact["expired"]]
        return max(usable, key=lambda artifact: artifact["id"], default=None)

    def location(self, identifier):
        """Where the storage serves the artifact @p identifier: a signed address, good for a minute, not to be shown."""
        with self._ask(f"/artifacts/{identifier}/zip") as answer:
            address = answer.headers.get("Location")
        if not address:
            raise Failed("the API named no address for the artifact")
        return address


def receive(address, output, deadline, stallSeconds, clock=time.monotonic):
    """Appends what @p address serves to the file @p output, from the bytes it has. Raises Failed when the transfer
    stalls for @p stallSeconds, ends early or is not over at @p deadline; what has arrived stays."""
    have = output.stat().st_size if output.exists() else 0
    request = urllib.request.Request(address, headers={"Range": f"bytes={have}-"} if have else {})
    try:
        response = urllib.request.urlopen(request, timeout=stallSeconds)
    except urllib.error.HTTPError as error:
        if error.code == 416:  # Nothing past what is there: the digest decides.
            return
        raise Failed(f"the storage answered {error.code}") from None
    with response:
        if have and response.status != 206:
            have = 0  # The whole file, whatever was asked for.
        length = response.headers.get("Content-Length")
        total = None if length is None else have + int(length)
        told = clock()
        with output.open("ab" if have else "wb") as file:
            while True:
                # One read of the socket each, so that a trickle cannot outlast the deadline within a call.
                chunk = response.read1(CHUNK_BYTES)
                if not chunk:
                    break
                file.write(chunk)
                have += len(chunk)
                now = clock()
                if now >= deadline:
                    raise Failed(f"not over in the attempt's time, {have / 1e9:.2f} GB received")
                if now - told >= PROGRESS_SECONDS:
                    told = now
                    print(f"{have / 1e9:.2f} GB received", flush=True)
    if total is not None and have != total:
        raise Failed(f"ended after {have} of {total} bytes")


def digestOf(path):
    """The SHA-256 digest of the file @p path, as GitHub writes it."""
    digest = hashlib.sha256()
    with path.open("rb") as file:
        while chunk := file.read(CHUNK_BYTES):
            digest.update(chunk)
    return f"sha256:{digest.hexdigest()}"


def fetch(artifact, output, attempts=ATTEMPTS, attemptSeconds=ATTEMPT_SECONDS, stallSeconds=STALL_SECONDS,
          pauseSeconds=PAUSE_SECONDS):
    """Writes @p artifact to @p output, its digest checked. Raises Refused when it cannot be had."""
    output.parent.mkdir(parents=True, exist_ok=True)
    output.unlink(missing_ok=True)
    known = None
    for attempt in range(1, attempts + 1):
        deadline = time.monotonic() + attemptSeconds
        try:
            if known is None:
                # The build has ended, so its tree is listed or there is none; a second look, for a listing that lags.
                known = artifact.find()
                if known is None:
                    time.sleep(pauseSeconds)
                    known = artifact.find()
                if known is None:
                    raise Refused("the run has no such artifact: did the job that uploads it fail?")
                if not known.get("digest"):
                    raise Refused("GitHub recorded no digest for the artifact")
            receive(artifact.location(known["id"]), output, deadline, stallSeconds)
            found = digestOf(output)
            if found == known["digest"]:
                print(f"{output.stat().st_size / 1e9:.2f} GB received, digest {found}", flush=True)
                return
            output.unlink()
            raise Failed(f"its digest is {found}, not {known['digest']}")
        except (Failed, OSError, http.client.HTTPException, ValueError) as error:
            # A refused connection, a stall (TimeoutError) and a cut one are OSErrors, a malformed answer a ValueError.
            reason = str(error) or type(error).__name__
            print(f"::warning title=Artifact download::attempt {attempt} of {attempts}: {reason}", flush=True)
            if attempt < attempts:
                # A wait the API asks for takes what is left of the attempt's time at most: the limits stay as they are.
                asked = min(getattr(error, "waitSeconds", 0.0), deadline - time.monotonic())
                time.sleep(max(pauseSeconds, asked))
    raise Refused(f"{attempts} attempts failed")


def member(archive, stream):
    """Writes the one file of the zip @p archive to @p stream; its checksum is checked as it is read."""
    with zipfile.ZipFile(archive) as opened:
        names = opened.namelist()
        if len(names) != 1:
            raise Refused(f"{archive} holds {len(names)} files, not one")
        with opened.open(names[0]) as file:
            shutil.copyfileobj(file, stream, CHUNK_BYTES)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    commands = parser.add_subparsers(dest="command", required=True)
    fetching = commands.add_parser("fetch", help="download an artifact of this run")
    fetching.add_argument("--name", required=True)
    fetching.add_argument("--output", required=True, type=pathlib.Path)
    reading = commands.add_parser("member", help="write the zip's one file to standard output")
    reading.add_argument("archive", type=pathlib.Path)
    args = parser.parse_args(argv)
    try:
        if args.command == "member":
            member(args.archive, sys.stdout.buffer)
            return 0
        needed = ("GITHUB_REPOSITORY", "GITHUB_RUN_ID", "GITHUB_TOKEN")
        environment = {name: os.environ.get(name, "") for name in needed}
        missing = [name for name, value in environment.items() if not value]
        if missing:
            raise Refused(f"{', '.join(missing)} not set")
        fetch(Artifact(os.environ.get("GITHUB_API_URL", "https://api.github.com"), environment["GITHUB_REPOSITORY"],
                       environment["GITHUB_RUN_ID"], args.name, environment["GITHUB_TOKEN"]), args.output)
    except Refused as error:
        print(f"::error title=Artifact download::{getattr(args, 'name', args.command)}: {error}",
              file=sys.stderr if args.command == "member" else sys.stdout, flush=True)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
