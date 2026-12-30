#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""The fuzz campaign driver and its ledger (P15a D3-D5; docs/fuzzing.md, "A milestone's campaign").

Every subcommand reads the fuzz tables through scripts/fuzz-tables.py: tests/fuzz/targets.txt (the rows),
scripts/build-kinds.txt (each kind's preset, cap and timeout factor) and tests/fuzz/campaign-policy.txt (the hour
credit, the checkpoint window, the extension, the replay presets, the corpus limit).

    run --row R --build-kind K --hours H [--jobs J] [--host-kind local|hosted] [--scope none|user|system]
        [--deadline EPOCH]
        One fork-mode run, niced and capped per build kind, ending by the deadline when one is given. Every byte
        the fuzzer prints goes to out/fuzz/campaign/<row>/logs/, every file it writes to corpus/ and artifacts/
        beside it; the driver prints only a counts line and appends one to the ledger.
                                      Fails, after its ledger line, when the fuzzer executed nothing, ended early, or
                                      had to be ended OVERRUN_SECONDS past its time. Refuses an emulated host.
    checkpoint --row R --before DIR   replays the row's corpus of the corpora checkout DIR, as it was before the hours
                                      it measures, then what its merged corpus added, through one coverage build;
                                      appends the edges before and with the additions
    merge --row R [--delta DIR]       replays the run's new entries under asan, quarantines what fails, then
                                      merges the rest into the corpora checkout (-merge=1); writes the delta only
                                      within corpus-limit-mb. Without --delta the checkout holds what the job found,
                                      so its hours are credited; with it, ingest credits them once it took the delta
    measure --row R                   records the size of the row's corpus (after the owner minimized it)
    replay --row R|all --preset P     replays a row's merged corpus and its regressions; appends the failures count
    seal DIR --recipients FILE --output RUN.age
                                      one age bundle of a run's logs and artifacts; refuses without a real recipient
    finding open --row R --input F --kind crash|timeout|oom|leak|other [--security yes|no]
    finding fix --fingerprint SHA256 --commit C --regression PATH --unit-test NAME
    triage --row R --job RUN_ID [--finding SHA256]... [--duplicates N] [--dismissed N --reason WORD]
                                      what a job's findings, reports and quarantined entries came down to: findings
                                      already opened, by any row, which the row then answers for too; N duplicates of
                                      those; and N false alarms, for a reason of DISMISSAL_REASONS. Until then the row
                                      is not done
    waive --row R --reference URL     the owner's written plateau waiver (D4.2)
    ingest [FILE...] [--deltas DIR...]
                                      appends counts lines (a campaign job's run, quarantine, merge, checkpoint and
                                      replay records, each file all or none, each line once) to the ledger and the
                                      corpus deltas (DIR/<row>/<sha1>) to the corpora, a row's one after another while
                                      they fit its limit; exits 1 when it refused anything
    status [--json] [--milestone M] [--commit SHA]
                                      D4 per row and overall: the contract P9 reads (schema 1)
    matrix --milestone M --hours-per-job H
                                      the campaign workflow's plan, as JSON: its fuzz matrix, its checkpoint matrix
                                      (a job per fuzzed row) and the number of job logs the custody check expects
    check-recipients FILE [--age AGE] exits 0 when FILE names at least one age recipient, and with --age when that
                                      age encrypts to all of them (the result is discarded); 3 while FILE holds the
                                      committed placeholder; 1 for anything else
    custody-check DIR --marker-file F [--canary-counts FILE] [--logs DIR --expected-logs N]
                                      fails when the marker appears outside a .age file under DIR, in any spelling,
                                      when the canary's bundle is missing, or when fewer than N job logs are in

The ledger (ledger.jsonl) and the findings (findings.jsonl) live in the corpora checkout (--corpora, or
ISOLINE_FUZZ_CORPORA, or ~/.cache/isoline/isoline-fuzz-corpora), which is public: every line is checked against
a schema of counts, names, commits and SHA-256 fingerprints, never an input or a report. --counts FILE copies
each line a subcommand appends to FILE as well (a campaign job's upload). Every ledger line names the job that wrote
it (--run-id, or ISOLINE_FUZZ_RUN_ID: the workflow's run id, attempt and job; else a name the row's directory under
out/fuzz/campaign/ keeps, unique to it), so ingest takes it once. A run, quarantine, merge, checkpoint or replay
line's commit is the one its binary was built from: HEAD, by its reflog, when the binary was written. A security
finding's fingerprint is an HMAC-SHA-256 keyed by ISOLINE_FUZZ_FINDING_KEY, the owner's secret."""

import argparse
import base64
import concurrent.futures
import dataclasses
import hashlib
import hmac
import importlib.util
import io
import json
import math
import os
import pathlib
import platform
import re
import secrets
import shutil
import signal
import subprocess
import sys
import tarfile
import tempfile
import time
import zipfile

ROOT = pathlib.Path(__file__).resolve().parent.parent


def loadFuzzTables():
    """Loads fuzz-tables.py by path: its name is not an importable module name."""
    spec = importlib.util.spec_from_file_location("fuzz_tables", ROOT / "scripts" / "fuzz-tables.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


fuzzTables = loadFuzzTables()


class CampaignError(Exception):
    """A refused request, by name. Its text never holds fuzzer output."""


class PlaceholderRecipient(CampaignError):
    """The recipients file still holds the committed placeholder: the owner has added no key yet."""


# The most -fork a run may ask for: the cap counts across every engine on the box (P15a global constraints).
MAX_FORK = 8
# Every campaign process runs at the lowest CPU and I/O priority.
PRIORITY_WRAPPERS = (("nice", "-n", "19"), ("ionice", "-c", "3"))
# The variables a campaign process never inherits: a terminal multiplexer's.
UNSET_ENVIRONMENT = ("CONTOUR_PANE", "CONTOUR_DAEMON", "CONTOUR_MUX")
# A finding does not stop the campaign (D4).
FORK_FLAGS = ("-ignore_crashes=1", "-ignore_timeouts=1", "-ignore_ooms=1", "-print_final_stats=1")
# The files libFuzzer writes into -artifact_prefix that are findings; its slow-unit- files are none (docs/fuzzing.md,
# "A finding").
ARTIFACT_PREFIXES = ("crash-", "timeout-", "oom-", "leak-")
# The least share of the wall time asked of a run that it must have fuzzed: below it, the fuzzer died.
MINIMUM_WALL_SHARE = 0.5
# How long past the time asked for a run may go on: its fork parent still waits for its children, each within its
# input's -timeout. Then its process group is ended.
OVERRUN_SECONDS = 600
# How long an ended process may take to be gone (systemd kills a scope 90 seconds after it ended it): then the driver
# goes on without it.
STOP_GRACE_SECONDS = 120
# The corpus entries one replay process executes: a failing batch is halved until its failing entries are alone.
REPLAY_BATCH = 64
# A log line that opens a report: the target's, a sanitizer's, libFuzzer's.
REPORT_LINE = re.compile(rb"ERROR:")
# libFuzzer's status lines: "#1234: cov: ..." under -fork, "#1234\tNEW ..." without. The log is the fuzzer's text,
# so a count of more than 15 digits (past 2^53, a ledger count's bound) is no status line.
EXECUTIONS_LINE = re.compile(rb"^#(\d{1,15})[:\s]", re.M)

# The outer memory scope of a run (D2): none, the user's systemd, or the system's (hosted runners), each a prefix
# that takes the scope's properties.
SCOPES = {
    "none": None,
    "user": ("systemd-run", "--user", "--scope", "--quiet"),
    "system": ("sudo", "--preserve-env", "systemd-run", "--scope", "--quiet"),
}

# The hosted runners (D6): the label and the cores of each host's.
HOSTED_RUNNERS = {"x86-64": ("ubuntu-24.04", 4), "arm64": ("ubuntu-24.04-arm", 4)}
# A hosted job ends at six hours; the fuzzing asked of it and an allowance for its builds stay within 5.5. The
# workflow's deadline takes what the builds and the merge need off the fuzzing.
JOB_WALL_LIMIT_HOURS = 5.5
JOB_OVERHEAD_HOURS = 0.5
# GitHub's largest matrix.
MATRIX_LIMIT = 256
# The jobs of a campaign run besides its fuzz and checkpoint matrices whose logs the custody check reads (it is the
# last job, unfinished while it reads).
FIXED_JOBS = ("matrix", "deploy-key", "collect")
# The custody check's canary (targets.txt's row canary): a minute and a bit in every campaign run.
CANARY_ROW = "canary"
CANARY_HOURS = 0.02

HOST_KINDS = ("local", "hosted")
FINDING_KINDS = ("crash", "timeout", "oom", "leak", "other")
# Why a report may be no bug (docs/fuzzing.md, "Triage"): the reason a triage names -> what it says.
DISMISSAL_REASONS = {
    "asan-quarantine": "only ASan's quarantine passed the RSS limit: the input ends in clang-fuzz",
    "within-limits": "legal work within the target's limits, which ends under a higher RSS limit",
    "slow-runner": "legal work that only a slow or busy machine timed out",
}
# The reason of a triage that dismisses nothing.
NO_REASON = "none"

DEFAULT_CORPORA = pathlib.Path.home() / ".cache" / "isoline" / "isoline-fuzz-corpora"
# The file of a row's campaign directory that names its local runs (Campaign.runIdOf).
RUN_ID_FILE = "run-id"
# A coverage replay's merged profile, in the replay's directory.
PROFILE = "merged.profdata"
LEDGER = "ledger.jsonl"
FINDINGS = "findings.jsonl"

# What a ledger or findings value may be: counts, names, commits and fingerprints. A field that could carry
# an input's bytes, or a report's text, has no pattern that admits it.
VALUE_PATTERNS = {
    "row": r"[a-z0-9][a-z0-9-]{0,63}",
    "target": r"isoline_[a-z0-9_]{1,64}",
    "word": r"[a-z0-9][a-z0-9.-]{0,31}",
    "commit": r"[0-9a-f]{7,40}",
    "fingerprint": r"[0-9a-f]{64}",
    "time": r"\d{4}-\d\d-\d\dT\d\d:\d\d:\d\dZ",
    "url": r"https://[A-Za-z0-9./_#?=&%:~-]{1,300}",
    "regression": r"tests/fuzz/regressions/[a-z0-9_-]{1,64}/[A-Za-z0-9._-]{1,128}",
    "test": r"[A-Za-z0-9_.:]{1,128}",
    "host_kind": "|".join(HOST_KINDS),
    "arch": "|".join(fuzzTables.HOSTS),
    "finding_kind": "|".join(FINDING_KINDS),
    "dismissal": "|".join((NO_REASON, *DISMISSAL_REASONS)),
    "yesno": "yes|no",
    # The job that wrote a line: GitHub's run id, its attempt and the job's name, or a local run's name.
    "run_id": r"[A-Za-z0-9][A-Za-z0-9._-]{0,127}",
}
NUMBER = "number"
# A list of fingerprints, the one field that holds more than one value.
FINGERPRINTS = "fingerprints"
# A count is a JSON number every reader holds exactly: finite, and below 2^53.
COUNT_LIMIT = 1 << 53
COMMON = {"type": "word", "time": "time"}
RECORD_SCHEMAS = {
    "run": {"row": "row", "target": "target", "build_kind": "word", "commit": "commit", "host_kind": "host_kind",
            "arch": "arch", "cpu_seconds": NUMBER, "wall_seconds": NUMBER, "jobs": NUMBER, "executions": NUMBER,
            "corpus_files": NUMBER, "new_corpus_files": NUMBER, "findings": NUMBER, "reports": NUMBER,
            "run_id": "run_id"},
    # The edges of the corpus before the hours it measures and of the corpus with them, by one build, and both
    # corpora's namesDigest(): the next checkpoint must start from the corpus this one ended with.
    "checkpoint": {"row": "row", "commit": "commit", "cpu_hours": NUMBER, "edges_before": NUMBER, "edges": NUMBER,
                   "corpus_before": "fingerprint", "corpus": "fingerprint", "corpus_files": NUMBER,
                   "run_id": "run_id"},
    # The entries a merge's replays failed, written before its -merge=1 pass, which may fail or run out of time.
    "quarantine": {"row": "row", "commit": "commit", "quarantined": NUMBER, "run_id": "run_id"},
    # findings: what the -merge=1 pass itself wrote to artifacts/. delta: the namesDigest() of the added entries, by
    # which ingest knows the job's delta.
    "merge": {"row": "row", "commit": "commit", "replayed": NUMBER, "findings": NUMBER,
              "added": NUMBER, "delta": "fingerprint", "corpus_files": NUMBER, "corpus_bytes": NUMBER,
              "run_id": "run_id"},
    # The corpora hold what the job named in `job` found: its runs before this line count (creditedRuns).
    "credit": {"row": "row", "job": "run_id", "run_id": "run_id"},
    "replay": {"row": "row", "preset": "word", "commit": "commit", "inputs": NUMBER, "failures": NUMBER,
               "run_id": "run_id"},
    # The size of a row's corpus in the corpora repository: ingest's, after the jobs' deltas, or measure's.
    "corpus": {"row": "row", "corpus_bytes": NUMBER, "run_id": "run_id"},
    # What the reports of a job came down to: findings of findings.jsonl, whichever row opened them, duplicates of
    # those, and false alarms with their reason.
    "triage": {"row": "row", "job": "run_id", "findings": FINGERPRINTS, "duplicates": NUMBER, "dismissed": NUMBER,
               "reason": "dismissal"},
    "waiver": {"row": "row", "reference": "url"},
    "finding": {"state": "word", "fingerprint": "fingerprint", "row": "row", "target": "target",
                "kind": "finding_kind", "size": NUMBER, "security": "yesno"},
}
# The fields a fixed finding adds.
FIXED_FINDING = {"fix_commit": "commit", "regression": "regression", "unit_test": "test"}
# The records a campaign job writes, the only ones ingest takes from its counts: a waiver, a triage or
# a finding is the owner's, and a credit is ingest's own.
JOB_RECORDS = ("run", "quarantine", "merge", "checkpoint", "replay")
# The records that carry a row's corpus size: the latest one past corpus-limit-mb blocks the row (D5).
CORPUS_SIZE_RECORDS = ("merge", "corpus")
FINDING_STATES = ("open", "fixed")


def validateRecord(record):
    """Refuses @p record unless it is a ledger or findings line of its type's schema, every value of its pattern."""
    if not isinstance(record, dict) or record.get("type") not in RECORD_SCHEMAS:
        raise CampaignError(f"a record of an unknown type: {str(record.get('type'))[:32]!r}"
                            if isinstance(record, dict) else "a record that is no object")
    schema = {**COMMON, **RECORD_SCHEMAS[record["type"]]}
    if record["type"] == "finding":
        if record.get("state") not in FINDING_STATES:
            raise CampaignError("a finding's state is open or fixed")
        if record["state"] == "fixed":
            schema.update(FIXED_FINDING)
        if record.get("security") == "yes":
            # A security finding's size would narrow a brute force of its fingerprint.
            del schema["size"]
    if set(record) != set(schema):
        unknown = sorted(set(record) - set(schema))
        missing = sorted(set(schema) - set(record))
        raise CampaignError(f"a {record['type']} record's fields: unknown {[name[:32] for name in unknown]},"
                            f" missing {missing}")
    for field, kind in schema.items():
        value = record[field]
        if kind == NUMBER:
            if (isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value)
                    or not 0 <= value < COUNT_LIMIT):
                raise CampaignError(f"a {record['type']} record's {field} is no count")
        elif kind == FINGERPRINTS:
            if not isinstance(value, list) or not all(isinstance(item, str) and re.fullmatch(
                    VALUE_PATTERNS["fingerprint"], item) for item in value):
                raise CampaignError(f"a {record['type']} record's {field} are no fingerprints")
        elif not isinstance(value, str) or not re.fullmatch(VALUE_PATTERNS[kind], value):
            raise CampaignError(f"a {record['type']} record's {field} is no {kind}")


def readRecords(path):
    """The records of a JSON-lines file, each validated; none when it does not exist."""
    if not path.exists():
        return []
    records = []
    for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), start=1):
        if not line.strip():
            continue
        try:
            record = json.loads(line)
        except json.JSONDecodeError:
            raise CampaignError(f"{path.name}: line {number} is no JSON") from None
        validateRecord(record)
        records.append(record)
    return records


def currentFindings(findings):
    """Each finding's latest record: fingerprint -> record (findings.jsonl only appends)."""
    current = {}
    for finding in findings:
        current[finding["fingerprint"]] = finding
    return current


@dataclasses.dataclass(frozen=True)
class Command:
    """A process to run: @p prefix (the wrappers: scope, priority, cap) and then @p argv, in @p environment."""
    prefix: list
    argv: list
    environment: dict


@dataclasses.dataclass(frozen=True)
class Outcome:
    """How a process ended: its exit status, and its children's CPU-seconds (getrusage) and wall seconds."""
    status: int
    cpuSeconds: float
    wallSeconds: float


class RunPaths:
    """Where a row's run keeps what it makes, runner-local and never committed (D5)."""

    def __init__(self, out, row):
        self.out = pathlib.Path(out)
        self.directory = self.out / "fuzz" / "campaign" / row
        self.corpus = self.directory / "corpus"
        self.artifacts = self.directory / "artifacts"
        self.logs = self.directory / "logs"
        self.coverage = self.directory / "coverage"

    def binary(self, preset, target):
        return self.out / preset / "tests" / "fuzz" / target


class RusageRunner:
    """Runs a command with its output in a file and reads the CPU time of it and every child it waited for
    (wait4's rusage: a fork-mode parent waits for each of its children)."""

    def __init__(self, stopGrace=STOP_GRACE_SECONDS, poll=0.5):
        self._stopGrace = stopGrace
        self._poll = poll

    def run(self, command, outputPath, errorPath=None, limit=None):
        """Runs @p command to its end; with @p limit, in a process group of its own, which is killed once it has run
        for that many seconds. The CPU time is then what the command had waited for, or 0 when it would not die."""
        outputPath.parent.mkdir(parents=True, exist_ok=True)
        start = time.monotonic()
        with open(outputPath, "ab") as output:
            error = open(errorPath, "ab") if errorPath else output
            try:
                try:
                    process = subprocess.Popen([*command.prefix, *command.argv], stdin=subprocess.DEVNULL,
                                               stdout=output, stderr=error, env=command.environment,
                                               start_new_session=limit is not None)
                except OSError as failure:
                    raise CampaignError(f"cannot start {pathlib.Path(command.argv[0]).name}:"
                                        f" {failure.strerror}") from None
                waitStatus, cpuSeconds = self._wait(process.pid, limit)
                process.returncode = os.waitstatus_to_exitcode(waitStatus)
            finally:
                if errorPath:
                    error.close()
        return Outcome(status=process.returncode, cpuSeconds=cpuSeconds, wallSeconds=time.monotonic() - start)

    def _wait(self, pid, limit):
        """The wait status and the CPU-seconds of the child @p pid, whose group is killed after @p limit seconds, or
        when the driver itself is interrupted: a terminal's Ctrl-C does not reach that group."""
        if limit is None:
            _, waitStatus, usage = os.wait4(pid, 0)
            return waitStatus, usage.ru_utime + usage.ru_stime
        try:
            ended = self._waitUntil(pid, time.monotonic() + limit)
        except BaseException:
            self._killGroup(pid)
            raise
        if ended is None:
            self._killGroup(pid)
            ended = self._waitUntil(pid, time.monotonic() + self._stopGrace)
        return ended or (int(signal.SIGKILL), 0.0)

    def _waitUntil(self, pid, deadline):
        """The wait status and the CPU-seconds of @p pid, or None while it still runs at @p deadline."""
        while True:
            reaped, waitStatus, usage = os.wait4(pid, os.WNOHANG)
            if reaped == pid:
                return waitStatus, usage.ru_utime + usage.ru_stime
            if time.monotonic() >= deadline:
                return None
            time.sleep(self._poll)

    def _killGroup(self, pid):
        """Kills the group @p pid leads. A process of root's in it (sudo, for the system scope) stays, and ends with
        its child."""
        try:
            os.killpg(pid, signal.SIGKILL)
        except (PermissionError, ProcessLookupError):
            pass


class Host:
    """The machine the driver runs on."""

    def machine(self):
        return platform.machine()

    def emulator(self):
        """The name of the qemu-user binary that runs this machine's processes, or None. qemu-user answers for its
        own process's /proc entries, so this asks the kernel what a child's executable is. Emulation of a whole
        machine is not seen."""
        if not sys.platform.startswith("linux"):
            return None
        with subprocess.Popen(["cat"], stdin=subprocess.PIPE, stdout=subprocess.DEVNULL) as child:
            return emulatorNamed(os.readlink(f"/proc/{child.pid}/exe"))


def emulatorNamed(executable):
    """The qemu-user binary @p executable (qemu-aarch64, qemu-aarch64-static, ...) names, or None."""
    name = pathlib.PurePosixPath(executable).name
    return name if name.startswith("qemu-") else None


class SystemClock:
    def now(self):
        return time.time()


class Git:
    """The source tree's commits: HEAD, the one a binary was built from, and whether one commit is an ancestor of
    another."""

    def __init__(self, source):
        self._source = source

    def head(self):
        return subprocess.run(["git", "-C", str(self._source), "rev-parse", "HEAD"], check=True,
                              capture_output=True, text=True).stdout.strip()

    def builtFrom(self, binary):
        """The commit HEAD named when @p binary was written, by HEAD's reflog: a build tree records none, and a pull
        without a rebuild leaves the old code in it. Refuses a binary older than the checkout."""
        try:
            written = binary.stat().st_mtime
        except OSError:
            raise CampaignError(f"there is no {binary}: build it first") from None
        moves = subprocess.run(["git", "-C", str(self._source), "log", "--walk-reflogs", "--date=unix",
                                "--format=%H %gd", "HEAD"], capture_output=True, text=True).stdout
        for commit, moved in re.findall(r"(?m)^([0-9a-f]{40}) HEAD@\{(\d+)\}$", moves):
            if int(moved) <= written:
                return commit
        raise CampaignError(f"{binary} is older than this checkout, so the commit it was built from is unknown:"
                            f" rebuild it")

    def isAncestor(self, ancestor, descendant):
        return subprocess.run(["git", "-C", str(self._source), "merge-base", "--is-ancestor", ancestor, descendant],
                              capture_output=True).returncode == 0


class AgeSealer:
    """Encrypts a payload to age recipients with the age executable (scripts/tools.lock pins it)."""

    def __init__(self, age):
        self._age = age

    def seal(self, payload, recipients, output):
        arguments = [self._age, "--encrypt", "--output", str(output)]
        for recipient in recipients:
            arguments += ["--recipient", recipient]
        try:
            result = subprocess.run(arguments, input=payload, capture_output=True)
        except OSError as failure:
            raise CampaignError(f"cannot start age: {failure.strerror}") from None
        if result.returncode != 0:
            raise CampaignError(f"age failed with exit status {result.returncode}")


# A real age recipient: an X25519 key (age1 and 58 bech32 characters), a post-quantum or a plugin's one
# (age1pq1..., age1yubikey1..., what age-keygen 1.4 makes by default), or an SSH public key.
RECIPIENT = re.compile(r"age1(?:[a-z0-9]+1)?[02-9ac-hj-np-z]{58,4000}|(ssh-ed25519|ssh-rsa) [A-Za-z0-9+/=]+( \S+)?")
# The one line of the committed recipients file until the owner replaces it, and check-recipients' exit status for it:
# the one refusal that leaves a scheduled campaign quietly off.
PLACEHOLDER_RECIPIENT = "REPLACE-WITH-AN-AGE-PUBLIC-KEY"
PLACEHOLDER_STATUS = 3


def readRecipients(path):
    """The recipients of @p path, one per line with `#` comments; refuses the committed placeholder (by an error of
    its own), a line that is no recipient, and a file with none."""
    recipients = []
    text = path.read_text(encoding="utf-8") if path.exists() else ""
    lines = [(number, content) for number, line in enumerate(text.splitlines(), start=1)
             if (content := line.split("#", 1)[0].strip())]
    if [content for _, content in lines] == [PLACEHOLDER_RECIPIENT]:
        raise PlaceholderRecipient(f"{path.name} holds the placeholder: the owner has added no age recipient yet")
    for number, content in lines:
        if not RECIPIENT.fullmatch(content):
            raise CampaignError(f"{path.name}: line {number} is no age recipient (an age1... or ssh- public key)")
        recipients.append(content)
    if not recipients:
        raise CampaignError(f"{path.name} names no age recipient: nothing leaves a runner unsealed, so nothing is"
                            f" sealed until the owner adds a public key")
    return recipients


def probeRecipients(sealer, recipients):
    """Refuses @p recipients unless @p sealer encrypts to all of them: age checks what RECIPIENT cannot, a key's
    checksum and which kinds of key go together. Names the ones it refuses alone, by their place in the file."""
    with tempfile.TemporaryDirectory() as directory:
        def refused(chosen):
            try:
                sealer.seal(b"probe", chosen, pathlib.Path(directory) / "probe.age")
            except CampaignError as error:
                return error
            return None

        error = refused(recipients)
        if error is None:
            return
        places = [str(place) for place, recipient in enumerate(recipients, start=1) if refused([recipient])]
        raise CampaignError(f"nothing could be sealed: {error} for "
                            + (f"recipient {', '.join(places)}" if places else "the recipients together")
                            + f" of {len(recipients)}")


def markerSpellings(marker):
    """@p marker as a report or a log may spell it: raw, hex in either case, libFuzzer's byte list, and Base64 at
    each of the three alignments it may have inside a longer input."""
    spellings = [marker, marker.hex().encode(), marker.hex().upper().encode(),
                 ("0x" + ",0x".join(format(byte, "x") for byte in marker) + ",").encode()]
    for offset in range(3):
        encoded = base64.b64encode(bytes(offset) + marker)
        first = math.ceil(offset * 8 / 6)
        last = (offset + len(marker)) * 8 // 6
        spellings.append(encoded[first:last])
    return spellings


def custodyCheck(directory, marker):
    """The files under @p directory, but .age bundles, that hold @p marker in any spelling (a zip's members too:
    GitHub serves a run's logs as one)."""
    spellings = markerSpellings(marker)
    offenders = []
    for path in sorted(pathlib.Path(directory).rglob("*")):
        if not path.is_file() or path.suffix == ".age":
            continue
        contents = [path.read_bytes()]
        if zipfile.is_zipfile(path):
            with zipfile.ZipFile(path) as archive:
                contents += [archive.read(member) for member in archive.namelist() if not member.endswith(".age")]
        if any(spelling in content for content in contents for spelling in spellings):
            offenders.append(path)
    return offenders


def environmentFor(row, kind, environment):
    """A run's environment: @p environment without a multiplexer's variables, with the kind's sanitizer cap and
    the row's ASAN_OPTIONS, and the row's lane."""
    result = {name: value for name, value in environment.items() if name not in UNSET_ENVIRONMENT}
    result.pop("ASAN_OPTIONS", None)
    result.pop("TSAN_OPTIONS", None)
    if kind["cap-mechanism"] == "environment":
        name, value = kind["cap-value"].split("=", 1)
        if name == "ASAN_OPTIONS" and row["asan-options"] != "-":
            value += ":" + row["asan-options"]
        result[name] = value
    if row["lane"] != "-":
        result["ISOLINE_FUZZ_LANE"] = row["lane"]
    return result


def rowFlags(row):
    """@p row's libFuzzer flags but its -timeout: its own and its row selection (fuzz-tables.py's)."""
    return [flag for flag in fuzzTables.libFuzzerFlags(row) if not flag.startswith("-timeout=")]


def regressionDirectories(row, source):
    """The directories of @p source that hold @p row's committed inputs (fuzz-tables.py's regressionNames)."""
    return [source / "tests" / "fuzz" / "regressions" / name for name in fuzzTables.regressionNames(row)]


def inputDirectories(row, source, out, preset, corpora):
    """The directories a row's run reads beside its corpus: its regressions, its seeds (a `build:` one is written
    by the build of @p preset), its merged corpus. Refuses a seed directory that is missing: hours fuzzed without
    the row's seeds are not the row's."""
    directories = [directory for directory in regressionDirectories(row, source) if directory.is_dir()]
    if row["seeds"] != "-":
        for seed in row["seeds"].split("|"):
            if seed.startswith("build:"):
                directory = out / preset / "tests" / "fuzz" / seed.removeprefix("build:")
            else:
                directory = source / seed
            if not directory.is_dir():
                raise CampaignError(f"row {row['row']} starts from the seeds {seed}, and there is no {directory}:"
                                    f" build them first")
            directories.append(directory)
    merged = corpora / row["row"]
    if merged.is_dir():
        directories.append(merged)
    return directories


def kindsOf(row):
    return row["build-kinds"].split("|")


def askedSeconds(hours):
    """The fuzzing wall time of a run of @p hours, as libFuzzer takes it: 0 would be no limit."""
    return max(1, round(hours * 3600))


def commandFor(row, kind, source, corpora, paths, hours, jobs, scope, environment):
    """The command line of a campaign run of @p row in build kind @p kind (D2, D4): the scope, nice and ionice,
    the kind's cap, then libFuzzer in fork mode with the row's limits and flags."""
    if not 1 <= jobs <= MAX_FORK:
        raise CampaignError(f"--jobs {jobs}: a run forks 1 to {MAX_FORK} processes")
    if kind["kind"] not in (*kindsOf(row), "coverage"):
        raise CampaignError(f"row {row['row']} runs in {', '.join(kindsOf(row))}, not in {kind['kind']}")
    if scope not in SCOPES:
        raise CampaignError(f"--scope {scope} is none of {', '.join(SCOPES)}")
    prefix = []
    seconds = askedSeconds(hours)
    if SCOPES[scope] is not None:
        memoryMax = jobs * int(row["rss-mb"]) + int(kind["outer-headroom-mb"])
        prefix += [*SCOPES[scope], "-p", f"MemoryMax={memoryMax}M", "-p", "MemorySwapMax=0",
                   "-p", f"RuntimeMaxSec={seconds + OVERRUN_SECONDS}"]
        if scope == "system":
            prefix += [f"--uid={os.getuid()}", f"--gid={os.getgid()}"]
    for wrapper in PRIORITY_WRAPPERS:
        prefix += wrapper
    if kind["cap-mechanism"] == "prlimit":
        prefix += ["prlimit", kind["cap-value"], "--"]
    timeout = int(row["timeout-s"]) * int(kind["timeout-factor"])
    argv = [str(paths.binary(kind["preset"], row["target"])), f"-fork={jobs}", *FORK_FLAGS,
            f"-max_total_time={seconds}", f"-rss_limit_mb={row['rss-mb']}", f"-timeout={timeout}",
            f"-max_len={row['max-len']}", f"-artifact_prefix={paths.artifacts}/", *rowFlags(row)]
    if row["dictionary"] != "-":
        argv.append(f"-dict={source / 'tests' / 'fuzz' / 'dictionaries' / (row['dictionary'] + '.dict')}")
    argv.append(str(paths.corpus))
    argv += [str(directory) for directory in inputDirectories(row, source, paths.out, kind["preset"], corpora)]
    return Command(prefix=prefix, argv=argv, environment=environmentFor(row, kind, environment))


def asanReplayRow(row, rows):
    """The row whose asan build replays @p row's corpus (D5): itself, or for a guard row, which runs only without a
    sanitizer, the row of its milestone, lane and feature set that compares the explicit-bounds engine instead."""
    if "asan" in kindsOf(row):
        return row
    participants = row["participants"].replace("compiled-guard", "compiled-explicit")
    for candidate in rows:
        if (candidate["participants"] == participants and "asan" in kindsOf(candidate)
                and all(candidate[column] == row[column] for column in ("milestone", "lane", "feature-set", "hosts"))):
            return candidate
    raise CampaignError(f"row {row['row']} has no asan build and no row that replays its corpus under asan")


def requireOracle(row, environment):
    """Refuses an oracle row without its oracle: the target then compares nothing (GarbageCollectionOracleFuzzer.cpp),
    and its hours and replays would count as if it had."""
    if row["kind"] == "oracle" and not environment.get("ISOLINE_WASMTIME"):
        raise CampaignError(f"row {row['row']} compares with Wasmtime: set ISOLINE_WASMTIME to the pinned one"
                            f" (scripts/fetch-tools.py --tool wasmtime)")


def pairOf(row):
    """The engine pair a row's hours count toward: its engines but the reference, against it, on its hosts."""
    others = [participant for participant in row["participants"].split(",") if participant != "reference"]
    return f"{'+'.join(others) or row['target']}/reference@{row['hosts']}"


def credits(record, row, rowsByName, policy):
    """Whether run @p record counts toward @p row (D3): its own row's, or with every-pair a run of more engines
    that holds the row's pair, in its lane and feature set, on its host."""
    if record["row"] == row["row"]:
        return True
    if policy["hour-credit"] != "every-pair":
        return False
    source = rowsByName.get(record["row"])
    if source is None or source["participants"] in ("-", "every"):
        return False
    if any(source[column] != row[column] for column in ("target", "lane", "feature-set")):
        return False
    return (set(row["participants"].split(",")) <= set(source["participants"].split(","))
            and record["arch"] in row["hosts"].split("|"))


def creditedRuns(records):
    """The runs of @p records, in ledger order, whose corpus the corpora hold: a later `credit` line names the run's
    row and job. Without one the hours do not count: what they found is lost, and a corpus that never received it
    would read as a plateau."""
    credited = set()
    runs = []
    for record in reversed(records):
        if record["type"] == "credit":
            credited.add((record["row"], record["job"]))
        elif record["type"] == "run" and (record["row"], record["run_id"]) in credited:
            runs.append(record)
    return runs[::-1]


# The counts that a person must look at, and the records that carry them.
TRIAGE_COUNTS = ("findings", "reports", "quarantined")
TRIAGE_RECORDS = ("run", "quarantine", "merge")


def untriagedJobs(records):
    """The jobs of one row's @p records whose reports nobody has triaged: job -> the sums of TRIAGE_COUNTS over its
    TRIAGE_RECORDS after its last triage."""
    pending = {}
    for record in records:
        if record["type"] == "triage":
            pending.pop(record["job"], None)
        elif record["type"] in TRIAGE_RECORDS and any(record.get(name, 0) for name in TRIAGE_COUNTS):
            counts = pending.setdefault(record["run_id"], dict.fromkeys(TRIAGE_COUNTS, 0))
            for name in TRIAGE_COUNTS:
                counts[name] += record.get(name, 0)
    return pending


EPSILON = 1e-9


def corpusLimit(policy):
    """The most bytes a row's corpus may hold (campaign-policy.txt's corpus-limit-mb)."""
    return int(policy["corpus-limit-mb"]) << 20


def namesDigest(names):
    """The SHA-256 of a set of corpus entries, by their names: libFuzzer names an entry by its content's SHA-1."""
    return hashlib.sha256("\n".join(sorted(names)).encode()).hexdigest()


def plateauOf(checkpoints, window, plateauEdges):
    """(plateaued, edges added in the last window, the index of the window's base checkpoint) of a row's
    checkpoints in ledger order (D4.2). The window is every checkpoint after the latest one at least a window of
    hours before the last. Each measured its old and its new corpus with one build, so the sum of their differences
    is what the window added, whatever master did between them. A negative difference, a checkpoint without both
    numbers, or one that did not start from the corpus its predecessor ended with (hours nobody measured) is no
    plateau."""
    if not checkpoints:
        return False, None, None
    last = checkpoints[-1]
    bases = [index for index, checkpoint in enumerate(checkpoints[:-1])
             if checkpoint["cpu_hours"] <= last["cpu_hours"] - window + EPSILON]
    if not bases:
        return False, None, None
    base = bases[-1]
    measured = checkpoints[base + 1:]
    if any(checkpoint.get(name) is None for checkpoint in measured for name in ("edges_before", "edges")):
        return False, None, base
    differences = [checkpoint["edges"] - checkpoint["edges_before"] for checkpoint in measured]
    unbroken = all(checkpoint["corpus_before"] == previous["corpus"]
                   for previous, checkpoint in zip(checkpoints[base:], measured))
    added = sum(differences)
    return unbroken and min(differences) >= 0 and added < plateauEdges, added, base


def rowStatus(row, rowsByName, policy, records, findings, isAncestor, commit):
    """D4 for one row: its hours, its share, its plateau, its findings and what awaits triage, its fixes and its
    replay."""
    budget = float(row["budget-cpu-hours"])
    share = 0 if row["asan-share"] == "-" else int(row["asan-share"])
    plateauEdges = int(policy["default-plateau-edges"] if row["plateau-edges"] == "-" else row["plateau-edges"])
    window = budget * int(policy["checkpoint-percent"]) / 100
    extension = budget * int(policy["extension-percent"]) / 100
    runs = [record for record in creditedRuns(records) if credits(record, row, rowsByName, policy)]
    allHours = sum(record["cpu_seconds"] for record in records
                   if record["type"] == "run" and credits(record, row, rowsByName, policy)) / 3600
    hours = sum(record["cpu_seconds"] for record in runs) / 3600
    asanHours = sum(record["cpu_seconds"] for record in runs if record["build_kind"] == "asan") / 3600
    own = [record for record in records if record.get("row") == row["row"]]
    checkpointIndices = [index for index, record in enumerate(own) if record["type"] == "checkpoint"]
    checkpoints = [own[index] for index in checkpointIndices]
    waived = any(record["type"] == "waiver" for record in own)
    plateaued, added, base = plateauOf(checkpoints, window, plateauEdges)
    if waived or plateaued or hours < budget:
        required = budget
    else:
        required = budget + extension * (math.floor((hours - budget) / extension + EPSILON) + 1)

    # Its own findings, and those of other rows that its triages name: it met the same bugs.
    named = {fingerprint for record in own if record["type"] == "triage" for fingerprint in record["findings"]}
    rowFindings = [finding for fingerprint, finding in findings.items()
                   if finding["row"] == row["row"] or fingerprint in named]
    openFindings = sum(1 for finding in rowFindings if finding["state"] == "open")
    fixes = [finding["fix_commit"] for finding in rowFindings if finding["state"] == "fixed"]

    # D4.4: every run and checkpoint of the plateau window ran on a commit that holds every fix.
    if base is not None:
        windowRecords = own[checkpointIndices[base] + 1:checkpointIndices[-1] + 1]
    else:
        windowRecords = own[checkpointIndices[-1]:] if checkpointIndices else []
    windowCommits = {record["commit"] for record in windowRecords if record["type"] in ("run", "checkpoint")}
    fixesCovered = bool(windowCommits) and all(isAncestor(fix, windowCommit) for fix in fixes
                                               for windowCommit in windowCommits) if fixes else True

    # D4.5: the latest replay of each preset, after the last checkpoint, replayed something, is clean and holds
    # every fix.
    after = own[checkpointIndices[-1] + 1:] if checkpointIndices else own
    cleanReplay = True
    for preset in policy["replay-presets"].split("|"):
        replays = [record for record in after if record["type"] == "replay" and record["preset"] == preset]
        if not replays or replays[-1]["failures"] != 0 or replays[-1]["inputs"] == 0 or not all(
                isAncestor(fix, replays[-1]["commit"]) for fix in fixes):
            cleanReplay = False

    blockers = []
    if hours + EPSILON < required:
        blockers.append("hours")
    if asanHours + EPSILON < share * required / 100:
        blockers.append("asan-share")
    if not (plateaued or waived):
        blockers.append("plateau")
    if openFindings:
        blockers.append("open-findings")
    untriaged = untriagedJobs(own)
    if untriaged:
        blockers.append("untriaged")
    if not fixesCovered:
        blockers.append("fixes-not-covered")
    if not all(isAncestor(fix, commit) for fix in fixes):
        blockers.append("fix-not-in-commit")
    if not cleanReplay:
        blockers.append("replay")
    sizes = [record for record in own if record["type"] in CORPUS_SIZE_RECORDS]
    if sizes and sizes[-1]["corpus_bytes"] > corpusLimit(policy):
        blockers.append("corpus-limit")
    return {"row": row["row"], "pair": pairOf(row), "cpu_hours": round(hours, 6),
            "uncredited_cpu_hours": round(allHours - hours, 6), "budget": budget,
            "required_cpu_hours": round(required, 6), "asan_share": share, "asan_cpu_hours": round(asanHours, 6),
            "edges_last_window": added, "plateaued": plateaued, "open_findings": openFindings,
            "untriaged_jobs": sorted(untriaged), "fixes_covered": fixesCovered, "clean_replay": cleanReplay,
            "waived": waived, "done": not blockers, "blockers": blockers}


def computeStatus(rows, policy, records, findings, isAncestor, commit, milestone):
    """D4 for every budgeted row of @p milestone, per engine pair, and overall (schema 1, the contract P9 reads)."""
    rowsByName = {row["row"]: row for row in rows}
    current = currentFindings(findings)
    selected = [row for row in rows if row["milestone"] == milestone and row["budget-cpu-hours"] != "-"]
    statuses = [rowStatus(row, rowsByName, policy, records, current, isAncestor, commit) for row in selected]
    pairs = {}
    for status in statuses:
        pair = pairs.setdefault(status["pair"], {"pair": status["pair"], "rows": [], "cpu_hours": 0.0,
                                                 "budget": 0.0, "done": True})
        pair["rows"].append(status["row"])
        pair["cpu_hours"] = round(pair["cpu_hours"] + status["cpu_hours"], 6)
        pair["budget"] += status["budget"]
        pair["done"] = pair["done"] and status["done"]
    return {"schema": 1, "milestone": milestone, "commit": commit, "hour_credit": policy["hour-credit"],
            "done": bool(statuses) and all(status["done"] for status in statuses), "rows": statuses,
            "pairs": list(pairs.values())}


def buildsOf(row, rows, kinds, kindName):
    """The preset:target pairs a campaign job of @p row in @p kindName builds: its own and its asan merge's. The
    coverage build is the checkpoint job's (checkpointMatrix)."""
    peer = asanReplayRow(row, rows)
    builds = [f"{kinds[kindName]['preset']}:{row['target']}", f"{kinds['asan']['preset']}:{peer['target']}"]
    return list(dict.fromkeys(builds))


def replayBuilds(row, rows, kinds, policy):
    builds = []
    for preset in policy["replay-presets"].split("|"):
        target = asanReplayRow(row, rows)["target"] if preset == kinds["asan"]["preset"] else row["target"]
        builds.append(f"{preset}:{target}")
    return builds


def matrixFor(status, rows, kinds, policy, hoursPerJob):
    """The campaign workflow's matrix (D6): the canary, then shards of every row that is not done, sized to the
    hours and asan share it still needs, or a replay where only the replay is missing. A row with an open finding
    waits for its fix, and one past its corpus limit for the owner, as its deltas would be refused; one that awaits
    triage goes on."""
    if not 0 < hoursPerJob <= JOB_WALL_LIMIT_HOURS - JOB_OVERHEAD_HOURS:
        raise CampaignError(f"--hours-per-job {hoursPerJob}: a hosted job fuzzes at most"
                            f" {JOB_WALL_LIMIT_HOURS - JOB_OVERHEAD_HOURS} hours beside its builds")
    rowsByName = {row["row"]: row for row in rows}
    canary = rowsByName[CANARY_ROW]
    entries = [{"task": "canary", "name": "canary", "row": CANARY_ROW, "build-kind": "asan",
                "runner": HOSTED_RUNNERS[canary["hosts"].split("|")[0]][0], "hours": CANARY_HOURS, "jobs": 1,
                "builds": [f"{kinds['asan']['preset']}:{canary['target']}"]}]
    for rowState in status["rows"]:
        if rowState["done"] or rowState["open_findings"] or "corpus-limit" in rowState["blockers"]:
            continue
        row = rowsByName[rowState["row"]]
        runner, cores = HOSTED_RUNNERS[row["hosts"].split("|")[0]]
        perJob = hoursPerJob * cores
        required = rowState["required_cpu_hours"]
        remaining = max(0.0, required - rowState["cpu_hours"])
        if remaining <= EPSILON and "fixes-not-covered" in rowState["blockers"]:
            remaining = rowState["budget"] * int(policy["checkpoint-percent"]) / 100
        asanNeeded = 0.0
        if "asan" in kindsOf(row):
            asanNeeded = max(0.0, rowState["asan_share"] * required / 100 - rowState["asan_cpu_hours"])
        asanJobs = math.ceil(asanNeeded / perJob - EPSILON) if asanNeeded > EPSILON else 0
        otherKinds = [kind for kind in kindsOf(row) if kind != "asan"] or ["asan"]
        other = max(0.0, remaining - asanJobs * perJob)
        otherJobs = math.ceil(other / perJob - EPSILON) if other > EPSILON else 0
        shards = [("asan", index) for index in range(asanJobs)] + [(otherKinds[0], index) for index in
                                                                    range(otherJobs)]
        for kindName, shard in shards:
            entries.append({"task": "fuzz", "name": f"{row['row']}-{kindName}-{shard}", "row": row["row"],
                            "build-kind": kindName, "runner": runner, "hours": hoursPerJob, "jobs": cores,
                            "builds": buildsOf(row, rows, kinds, kindName)})
        if not shards and "replay" in rowState["blockers"]:
            entries.append({"task": "replay", "name": f"{row['row']}-replay", "row": row["row"], "build-kind": "-",
                            "runner": runner, "hours": 0, "jobs": 1, "builds": replayBuilds(row, rows, kinds, policy)})
    return entries[:MATRIX_LIMIT]


def checkpointMatrix(entries, rows, kinds):
    """The checkpoint jobs of a campaign run (D4.2): one per row it fuzzes, after every shard of the row, on the
    row's host with its coverage build, so its hours and edges are the whole run's."""
    rowsByName = {row["row"]: row for row in rows}
    names = dict.fromkeys(entry["row"] for entry in entries if entry["task"] == "fuzz")
    return [{"name": f"{name}-checkpoint", "row": name,
             "runner": HOSTED_RUNNERS[rowsByName[name]["hosts"].split("|")[0]][0],
             "builds": [f"{kinds['coverage']['preset']}:{rowsByName[name]['target']}"]} for name in names]


def campaignPlan(entries, checkpoints):
    """The campaign workflow's plan: its two matrices and the job logs the custody check must find."""
    return {"fuzz": {"include": entries}, "checkpoints": {"include": checkpoints},
            "expected_logs": len(entries) + len(checkpoints) + len(FIXED_JOBS)}


def isoTime(seconds):
    return time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime(seconds))


def filesIn(directory):
    return sorted(path for path in directory.iterdir() if path.is_file()) if directory.is_dir() else []


def artifactStamps(directory):
    """The findings among libFuzzer's files in @p directory, each with its time: a run's own are the ones that are
    new or written again since an earlier look."""
    return {(path.name, path.stat().st_mtime_ns) for path in filesIn(directory)
            if path.name.startswith(ARTIFACT_PREFIXES)}


@dataclasses.dataclass(frozen=True)
class Config:
    """What a campaign works on: the source tree, the build trees' root, the corpora checkout, the tables, and the
    LLVM coverage tools."""
    source: pathlib.Path
    out: pathlib.Path
    corpora: pathlib.Path
    rows: list
    kinds: dict
    policy: dict
    llvmProfdata: str = "llvm-profdata"
    llvmCov: str = "llvm-cov"
    environment: dict = dataclasses.field(default_factory=lambda: dict(os.environ))
    # The job every ledger line it writes names (RECORD_SCHEMAS' run_id); none: the row's own (Campaign.runIdOf).
    runId: str | None = None
    # The owner's key of a security finding's fingerprint (ISOLINE_FUZZ_FINDING_KEY); none refuses one.
    findingKey: bytes | None = None
    # The replay processes that run at once.
    workers: int = min(MAX_FORK, os.cpu_count() or 1)


class Campaign:
    """The subcommands, over an injected runner, clock, git, sealer and host; @p stdout takes the counts lines."""

    def __init__(self, config, runner, clock, git, sealer, host, stdout):
        self._config = config
        self._runner = runner
        self._clock = clock
        self._git = git
        self._sealer = sealer
        self._host = host
        self._stdout = stdout
        self._rowsByName = {row["row"]: row for row in config.rows}

    def row(self, name):
        if name not in self._rowsByName:
            raise CampaignError(f"no row '{name}' in targets.txt")
        return self._rowsByName[name]

    def kind(self, name):
        if name not in self._config.kinds:
            raise CampaignError(f"no build kind '{name}' in build-kinds.txt")
        return self._config.kinds[name]

    def say(self, line):
        print(line, file=self._stdout)

    def runIdOf(self, rowName):
        """The job a line of @p rowName names: the configured one, or one that belongs to the row's directory under
        out/, made once. A merge there credits every run whose corpus the directory still holds, and never another
        workstation's; a deleted directory takes its name with it."""
        if self._config.runId:
            return self._config.runId
        path = RunPaths(self._config.out, rowName).directory / RUN_ID_FILE
        if not path.exists():
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(f"local-{secrets.token_hex(8)}\n", encoding="utf-8")
        return path.read_text(encoding="utf-8").strip()

    def commitOf(self, row, preset):
        """The commit @p row's target in @p preset's tree was built from; says so when it is not HEAD."""
        commit = self._git.builtFrom(RunPaths(self._config.out, row["row"]).binary(preset, row["target"]))
        if commit != self._git.head():
            self.say(f"{row['target']} of {preset} was built from {commit}, not from HEAD: its lines name that commit")
        return commit

    def append(self, record, counts=None, name=LEDGER):
        record = {"type": record.pop("type"), **record}
        if "run_id" in RECORD_SCHEMAS[record["type"]]:
            record["run_id"] = self.runIdOf(record["row"])
        record["time"] = isoTime(self._clock.now())
        validateRecord(record)
        line = json.dumps(record, sort_keys=False) + "\n"
        self._config.corpora.mkdir(parents=True, exist_ok=True)
        targets = [self._config.corpora / name] + ([counts] if counts else [])
        for path in targets:
            path.parent.mkdir(parents=True, exist_ok=True)
            with open(path, "a", encoding="utf-8") as file:
                file.write(line)
        return record

    def records(self):
        return readRecords(self._config.corpora / LEDGER)

    def findings(self):
        return readRecords(self._config.corpora / FINDINGS)

    def status(self, milestone, commit=None):
        known = [name for name in fuzzTables.TARGET_VALUES["milestone"] if name != "-"]
        if milestone not in known:
            raise CampaignError(f"no milestone '{milestone}' in targets.txt: it is one of {', '.join(known)}")
        return computeStatus(self._config.rows, self._config.policy, self.records(), self.findings(),
                             self._git.isAncestor, commit or self._git.head(), milestone)

    def run(self, rowName, kindName, hours, jobs, hostKind, scope, arch=None, counts=None, deadline=None):
        """One campaign run; with @p deadline (epoch seconds) it fuzzes at most until then, so what follows it in
        a hosted job (the merge, the seal, the upload) still fits. It is ended OVERRUN_SECONDS after its time."""
        row = self.row(rowName)
        if deadline is not None:
            remaining = deadline - self._clock.now()
            if remaining < 1:
                raise CampaignError(f"row {rowName}: the job's deadline has passed, no time is left to fuzz")
            hours = min(hours, remaining / 3600)
        kind = self.kind(kindName)
        arch = arch or fuzzTables.hostNamed(self._host.machine())
        if arch not in row["hosts"].split("|"):
            raise CampaignError(f"row {rowName} runs on {row['hosts'].replace('|', ', ')}, not on {arch}")
        emulator = self._host.emulator()
        if emulator:
            raise CampaignError(f"row {rowName}: {emulator} emulates this {arch} host, and emulated hours do not count")
        if hostKind not in HOST_KINDS:
            raise CampaignError(f"--host-kind {hostKind} is none of {', '.join(HOST_KINDS)}")
        requireOracle(row, self._config.environment)
        commit = self.commitOf(row, kind["preset"])
        paths = RunPaths(self._config.out, rowName)
        for directory in (paths.corpus, paths.artifacts, paths.logs):
            directory.mkdir(parents=True, exist_ok=True)
        before = {path.name for path in filesIn(paths.corpus)}
        artifactsBefore = artifactStamps(paths.artifacts)
        command = commandFor(row, kind, self._config.source, self._config.corpora, paths, hours, jobs, scope,
                             self._config.environment)
        log = paths.logs / f"run-{kindName}-{int(self._clock.now())}.log"
        asked = askedSeconds(hours)
        limit = asked + OVERRUN_SECONDS
        outcome = self._runner.run(command, log, limit=limit)
        after = filesIn(paths.corpus)
        data = log.read_bytes() if log.exists() else b""
        executions = [int(match) for match in EXECUTIONS_LINE.findall(data)]
        findings = len(artifactStamps(paths.artifacts) - artifactsBefore)
        reports = len(REPORT_LINE.findall(data))
        record = self.append({"type": "run", "row": rowName, "target": row["target"], "build_kind": kindName,
                              "commit": commit, "host_kind": hostKind, "arch": arch,
                              "cpu_seconds": round(outcome.cpuSeconds, 3),
                              "wall_seconds": round(outcome.wallSeconds, 3), "jobs": jobs,
                              "executions": max(executions, default=0), "corpus_files": len(after),
                              "new_corpus_files": len([path for path in after if path.name not in before]),
                              "findings": findings, "reports": reports}, counts)
        self.say(f"{rowName} {kindName} cpu_seconds={record['cpu_seconds']:.0f} executions={record['executions']}"
                 f" new_corpus_files={record['new_corpus_files']} findings={findings} reports={reports}"
                 f" exit_status={outcome.status}")
        # The line is in the ledger first: what the run did is recorded, and its bundle sealed, either way. The exit
        # status alone tells nothing: it is non-zero after an ignored crash too.
        if outcome.wallSeconds >= limit:
            raise CampaignError(f"row {rowName}: the fuzzer did not end by itself and was ended after"
                                f" {outcome.wallSeconds:.0f} seconds, {asked} asked for: see its log under"
                                f" {paths.logs}")
        if record["executions"] == 0 or outcome.wallSeconds < MINIMUM_WALL_SHARE * asked:
            raise CampaignError(f"row {rowName}: the fuzzer executed {record['executions']} inputs in"
                                f" {outcome.wallSeconds:.0f} of the {asked} seconds asked for, exit status"
                                f" {outcome.status}: see its log under {paths.logs}")
        return record

    def replayCommand(self, row, preset, inputs, libFuzzer, artifacts):
        """A replay of @p inputs by @p row's target in @p preset's tree: libFuzzer's executes them once (-runs=0
        for a directory) and writes what it finds to @p artifacts, never to the working directory; the replay main
        takes only the row's -isoline_ flags (FuzzReplayMain.cpp)."""
        paths = RunPaths(self._config.out, row["row"])
        flags = rowFlags(row)
        if libFuzzer:
            kind = next(kind for kind in self._config.kinds.values() if kind["preset"] == preset)
            timeout = int(row["timeout-s"]) * int(kind["timeout-factor"])
            artifacts.mkdir(parents=True, exist_ok=True)
            flags = [f"-rss_limit_mb={row['rss-mb']}", f"-timeout={timeout}", f"-artifact_prefix={artifacts}/",
                     "-runs=0", *flags]
            environment = environmentFor(row, kind, self._config.environment)
        else:
            flags = [flag for flag in flags if flag.startswith("-isoline_")]
            environment = environmentFor(row, {"cap-mechanism": "-"}, self._config.environment)
        return Command(prefix=[], argv=[str(paths.binary(preset, row["target"])), *flags, *map(str, inputs)],
                       environment=environment)

    def failingEntries(self, entries, commandOf, logs, stem):
        """The files of @p entries whose replay by commandOf(files) fails: replayed REPLAY_BATCH to a process, several
        processes at once, a failing batch halved until each failing entry failed alone. A batch passes only when its
        process executed every entry and exited 0. Each process has a log of its own, @p stem's, in @p logs."""
        def failing(first, last):
            log = logs / f"{stem}-{first}-{last}.log"
            if self._runner.run(commandOf(entries[first:last]), log).status == 0:
                return []
            if last - first == 1:
                return [entries[first]]
            middle = (first + last) // 2
            return failing(first, middle) + failing(middle, last)

        starts = range(0, len(entries), REPLAY_BATCH)
        with concurrent.futures.ThreadPoolExecutor(max_workers=self._config.workers) as pool:
            batches = pool.map(lambda first: failing(first, min(first + REPLAY_BATCH, len(entries))), starts)
            return [entry for batch in batches for entry in batch]

    def merge(self, rowName, delta=None, counts=None):
        row = self.row(rowName)
        peer = asanReplayRow(row, self._config.rows)
        preset = self.kind("asan")["preset"]
        commit = self.commitOf(peer, preset)
        paths = RunPaths(self._config.out, rowName)
        destination = self._config.corpora / rowName
        destination.mkdir(parents=True, exist_ok=True)
        known = {path.name for path in filesIn(destination)}
        quarantine = paths.artifacts / "quarantine"
        entries = [path for path in filesIn(paths.corpus) if path.name not in known]
        artifactsBefore = artifactStamps(paths.artifacts)
        stem = f"merge-{int(self._clock.now())}"
        failed = self.failingEntries(entries, lambda batch: self.replayCommand(
            peer, preset, batch, libFuzzer=True, artifacts=paths.artifacts), paths.logs, f"{stem}-replay")
        if failed:
            self.append({"type": "quarantine", "row": rowName, "commit": commit, "quarantined": len(failed)}, counts)
        for entry in failed:
            quarantine.mkdir(parents=True, exist_ok=True)
            shutil.move(str(entry), str(quarantine / entry.name))
        if len(entries) > len(failed):
            command = self.replayCommand(peer, preset, [], libFuzzer=True, artifacts=paths.artifacts)
            argv = [argument for argument in command.argv if argument != "-runs=0"]
            argv += ["-merge=1", str(destination), str(paths.corpus)]
            if self._runner.run(dataclasses.replace(command, argv=argv), paths.logs / f"{stem}.log").status != 0:
                raise CampaignError(f"the merge of row {rowName} failed: see its log under {paths.logs}")
        added = [path for path in filesIn(destination) if path.name not in known]
        corpusBytes = sum(path.stat().st_size for path in filesIn(destination))
        limit = corpusLimit(self._config.policy)
        # The record either way, so the ledger shows a row past its limit (a blocker); the delta only within it.
        record = self.append({"type": "merge", "row": rowName, "commit": commit, "replayed": len(entries),
                              "findings": len(artifactStamps(paths.artifacts) - artifactsBefore),
                              "added": len(added), "delta": namesDigest(path.name for path in added),
                              "corpus_files": len(filesIn(destination)), "corpus_bytes": corpusBytes}, counts)
        if corpusBytes > limit:
            raise CampaignError(f"row {rowName}'s corpus holds {corpusBytes} bytes, past the {limit} of"
                                f" corpus-limit-mb: minimize it (-merge=1 into an empty directory), then measure it")
        if delta is not None:
            delta.mkdir(parents=True, exist_ok=True)
            for path in added:
                shutil.copy2(path, delta / path.name)
        else:
            self.append({"type": "credit", "row": rowName, "job": self.runIdOf(rowName)})
        self.say(f"{rowName} merge replayed={len(entries)} quarantined={len(failed)} findings={record['findings']}"
                 f" added={len(added)}")

    def coveredEdges(self, row, inputs, directory, log, baseline=None):
        """The branches the coverage build covers over the directories @p inputs, and those of the profile @p baseline
        of an earlier call with them; its own profile is @p directory's PROFILE. A replay that fails measured only
        part of its inputs, so it measures nothing."""
        kind = self.kind("coverage")
        artifacts = RunPaths(self._config.out, row["row"]).artifacts
        directory.mkdir(parents=True)
        command = self.replayCommand(row, kind["preset"], inputs, libFuzzer=True, artifacts=artifacts)
        command.environment["LLVM_PROFILE_FILE"] = str(directory / "%p-%m.profraw")
        if self._runner.run(command, log).status != 0:
            raise CampaignError(f"row {row['row']}: the coverage replay failed: see {log}")
        profiles = sorted(str(path) for path in directory.glob("*.profraw"))
        merged = directory / PROFILE
        tools = Command(prefix=[], argv=[self._config.llvmProfdata, "merge", "-sparse", *profiles,
                                         *([str(baseline)] if baseline else []), "-o", str(merged)],
                        environment=dict(self._config.environment))
        if not profiles or self._runner.run(tools, log).status != 0:
            raise CampaignError(f"row {row['row']}: the coverage replay wrote no profile: see {log}")
        export = directory / "export.json"
        exporting = Command(prefix=[], argv=[self._config.llvmCov, "export", "-summary-only",
                                             f"-instr-profile={merged}", command.argv[0]],
                            environment=dict(self._config.environment))
        if self._runner.run(exporting, export, log).status != 0:
            raise CampaignError(f"row {row['row']}: llvm-cov export failed: see {log}")
        try:
            return json.loads(export.read_text(encoding="utf-8"))["data"][0]["totals"]["branches"]["covered"]
        except (ValueError, KeyError, IndexError):
            raise CampaignError(f"row {row['row']}: llvm-cov export wrote no branch summary") from None

    def checkpoint(self, rowName, before, counts=None):
        """Measures what the row's corpus gained over the one of @p before, a corpora checkout as it was before the
        hours measured, with this tree's one coverage build (D4.2). Only the added entries are replayed over the old
        corpus's profile, so a branch that depends on timing cannot make the gain negative."""
        row = self.row(rowName)
        if row["budget-cpu-hours"] == "-":
            raise CampaignError(f"row {rowName} has no budget, so no plateau to measure")
        if not before.is_dir():
            raise CampaignError(f"--before {before} is no corpora checkout: copy it before the run it measures")
        old, new = filesIn(before / rowName), filesIn(self._config.corpora / rowName)
        known = {path.name for path in old}
        if not known <= {path.name for path in new}:
            raise CampaignError(f"row {rowName}'s corpus lost entries that --before {before} holds: copy it again"
                                f" after a minimization, before the run it measures")
        commit = self.commitOf(row, self.kind("coverage")["preset"])
        hours = rowStatus(row, self._rowsByName, self._config.policy, self.records(), {}, self._git.isAncestor,
                          self._git.head())["cpu_hours"]
        paths = RunPaths(self._config.out, rowName)
        shutil.rmtree(paths.coverage, ignore_errors=True)
        log = paths.logs / f"checkpoint-{int(self._clock.now())}.log"
        inputs = [path for path in (before / rowName, *regressionDirectories(row, self._config.source))
                  if path.is_dir()]
        edges = edgesBefore = self.coveredEdges(row, inputs, paths.coverage / "before", log)
        added = [path for path in new if path.name not in known]
        if added:
            # A directory of their own: a grown corpus's names pass the longest command line.
            directory = paths.coverage / "added"
            directory.mkdir(parents=True)
            for path in added:
                shutil.copy2(path, directory / path.name)
            edges = self.coveredEdges(row, [directory], paths.coverage / "after", log,
                                      baseline=paths.coverage / "before" / PROFILE)
        self.append({"type": "checkpoint", "row": rowName, "commit": commit, "cpu_hours": hours,
                     "edges_before": edgesBefore, "edges": edges,
                     "corpus_before": namesDigest(known), "corpus": namesDigest(path.name for path in new),
                     "corpus_files": len(new)}, counts)
        self.say(f"{rowName} checkpoint cpu_hours={hours:.2f} edges={edges} edges_before={edgesBefore}")
        return edges

    def replay(self, rowName, preset, counts=None):
        names = [rowName] if rowName != "all" else sorted(
            path.name for path in self._config.corpora.iterdir() if path.is_dir() and path.name in self._rowsByName)
        failed = 0
        for name in names:
            row = self.row(name)
            requireOracle(row, self._config.environment)
            libFuzzer = any(kind["preset"] == preset for kind in self._config.kinds.values())
            target = asanReplayRow(row, self._config.rows) if preset == self.kind("asan")["preset"] else row
            commit = self.commitOf(target, preset)
            inputs = filesIn(self._config.corpora / name)
            for directory in regressionDirectories(row, self._config.source):
                inputs += filesIn(directory)
            paths = RunPaths(self._config.out, name)
            failures = len(self.failingEntries(
                inputs, lambda batch: self.replayCommand(target, preset, batch, libFuzzer, paths.artifacts),
                paths.logs, f"replay-{preset}-{int(self._clock.now())}"))
            self.append({"type": "replay", "row": name, "preset": preset, "commit": commit,
                         "inputs": len(inputs), "failures": failures}, counts)
            self.say(f"{name} replay {preset} inputs={len(inputs)} failures={failures}")
            failed += failures
        return failed

    def seal(self, directory, recipientsPath, output):
        recipients = readRecipients(recipientsPath)
        directory = pathlib.Path(directory)
        buffer = io.BytesIO()
        sealed = 0
        with tarfile.open(fileobj=buffer, mode="w:gz") as archive:
            for part in ("logs", "artifacts"):
                for path in sorted((directory / part).rglob("*")) if (directory / part).is_dir() else []:
                    if path.is_file():
                        archive.add(path, arcname=str(path.relative_to(directory.parent)))
                        sealed += 1
        output.parent.mkdir(parents=True, exist_ok=True)
        staging = output.with_name(output.name + ".partial")
        try:
            self._sealer.seal(buffer.getvalue(), recipients, staging)
            staging.rename(output)
        finally:
            staging.unlink(missing_ok=True)
        self.say(f"sealed {sealed} files for {len(recipients)} recipients into {output.name}")

    def fingerprintOf(self, data, security):
        """A finding's fingerprint: the SHA-256 of its minimized input, or for a security finding an HMAC-SHA-256
        keyed by the owner's secret, so that nobody can brute-force a tiny crasher from the public ledger."""
        if security != "yes":
            return hashlib.sha256(data).hexdigest()
        if not self._config.findingKey:
            raise CampaignError("a security finding's fingerprint is keyed: set ISOLINE_FUZZ_FINDING_KEY to the"
                                " owner's finding key")
        return hmac.new(self._config.findingKey, data, hashlib.sha256).hexdigest()

    def openFinding(self, rowName, inputPath, kind, security):
        row = self.row(rowName)
        data = pathlib.Path(inputPath).read_bytes()
        fingerprint = self.fingerprintOf(data, security)
        if fingerprint in currentFindings(self.findings()):
            raise CampaignError(f"finding {fingerprint} is already recorded")
        record = {"type": "finding", "state": "open", "fingerprint": fingerprint, "row": rowName,
                  "target": row["target"], "kind": kind, "size": len(data), "security": security}
        if security == "yes":
            del record["size"]
        self.append(record, name=FINDINGS)
        self.say(f"finding {fingerprint} open")
        return fingerprint

    def unitTestExists(self, name):
        needle = f'"{name}"'
        for base in ("src", "tests"):
            for path in (self._config.source / base).rglob("*_test.cpp"):
                if needle in path.read_text(encoding="utf-8", errors="replace"):
                    return True
        return False

    def fixFinding(self, fingerprint, commit, regression, unitTest):
        finding = currentFindings(self.findings()).get(fingerprint)
        if finding is None or finding["state"] != "open":
            raise CampaignError(f"no open finding {fingerprint}")
        row = self.row(finding["row"])
        # The last is the row's own, where one shares its target's inputs with rows of other flags.
        expected = f"tests/fuzz/regressions/{fuzzTables.regressionNames(row)[-1]}/"
        if not regression.startswith(expected):
            raise CampaignError(f"the regression of a {finding['row']} finding lives in {expected}")
        path = self._config.source / regression
        if not path.is_file():
            raise CampaignError(f"no regression file {regression}: commit the minimized input first")
        if self.fingerprintOf(path.read_bytes(), finding["security"]) != fingerprint:
            raise CampaignError(f"{regression} is not the minimized input of finding {fingerprint}")
        if not self.unitTestExists(unitTest):
            raise CampaignError(f"no unit test '{unitTest}' in a _test.cpp")
        self.append({**{key: value for key, value in finding.items() if key != "time"}, "state": "fixed",
                     "fix_commit": commit, "regression": regression, "unit_test": unitTest}, name=FINDINGS)
        self.say(f"finding {fingerprint} fixed")

    def triage(self, rowName, job, fingerprints, duplicates, dismissed=0, reason=None):
        """Records what the reports of @p job came down to: the findings @p fingerprints, opened before by any row,
        @p duplicates of those, and @p dismissed false alarms for @p reason (DISMISSAL_REASONS). Together they
        account for every artifact and quarantined entry the job counted."""
        self.row(rowName)
        pending = untriagedJobs([record for record in self.records() if record.get("row") == rowName]).get(job)
        if pending is None:
            raise CampaignError(f"row {rowName} has no job of that name that awaits triage: see status --json")
        named = sorted(set(fingerprints))
        if not set(named) <= set(currentFindings(self.findings())):
            raise CampaignError("a triage names recorded findings: `finding open` comes first")
        if duplicates and not named:
            raise CampaignError("a duplicate is one of a recorded finding: name that with --finding")
        if bool(dismissed) != (reason is not None):
            raise CampaignError("--dismissed and --reason go together")
        inputs = pending["findings"] + pending["quarantined"] or 1
        if len(named) + duplicates + dismissed < inputs:
            raise CampaignError(f"the job left {inputs} to triage: {len(named)} findings, {duplicates} duplicates and"
                                f" {dismissed} dismissed do not account for them")
        self.append({"type": "triage", "row": rowName, "job": job, "findings": named, "duplicates": duplicates,
                     "dismissed": dismissed, "reason": reason or NO_REASON})
        self.say(f"{rowName} triaged findings={len(named)} duplicates={duplicates} dismissed={dismissed}")

    def waive(self, rowName, reference):
        self.row(rowName)
        if not re.fullmatch(VALUE_PATTERNS["url"], reference):
            raise CampaignError("a waiver's reference is the URL of the owner's written line")
        self.append({"type": "waiver", "row": rowName, "reference": reference})
        self.say(f"{rowName} plateau waived")

    def measure(self, rowName):
        """Records the size of @p rowName's corpus in the corpora checkout."""
        self.row(rowName)
        size = sum(path.stat().st_size for path in filesIn(self._config.corpora / rowName))
        self.append({"type": "corpus", "row": rowName, "corpus_bytes": size})
        self.say(f"{rowName} corpus_bytes={size}")
        return size

    def readCounts(self, path):
        """A job's counts file: its records, refused whole when one is invalid or no job's record."""
        records = readRecords(path)
        for record in records:
            if record["type"] not in JOB_RECORDS:
                raise CampaignError(f"a {record['type']} record is the owner's, never a job's")
        return records

    def warnUntriaged(self, rows):
        """A workflow warning per row of @p rows that awaits triage: its counts alone, in a public log."""
        records = self.records()
        for name in sorted(rows):
            jobs = untriagedJobs([record for record in records if record.get("row") == name])
            if jobs:
                totals = " ".join(f"{count}={sum(job[count] for job in jobs.values())}" for count in TRIAGE_COUNTS)
                self.say(f"::warning::{name} awaits triage: jobs={len(jobs)} {totals}")

    def ingest(self, paths, deltas=(), annotate=False):
        """Appends campaign jobs' counts lines to the ledger and their corpus deltas (each a directory of
        <row>/<libFuzzer's SHA-1 name> files, already ASan-replayed) to the corpora; returns what it refused.

        A counts file goes in whole or not at all, and a line already in the ledger is skipped (each names its job,
        so a collect run again takes nothing twice). A row's deltas go in one after another, in the order of their
        paths, up to the first that would pass corpus-limit-mb; the size recorded is the one with all of them, so one
        past the limit blocks the row. A job whose merge line's delta went in gets a `credit` line, without which its
        hours do not count. With @p annotate, it warns of what awaits triage."""
        refusals = []
        ledger = self._config.corpora / LEDGER
        present = readRecords(ledger)
        seen = {json.dumps(record, sort_keys=True) for record in present}
        records = []
        merges = []
        for path in map(pathlib.Path, paths):
            try:
                accepted = self.readCounts(path)
            except CampaignError as error:
                refusals.append(f"{path.name}: {error}")
                continue
            merges += [record for record in accepted if record["type"] == "merge"]
            for record in accepted:
                key = json.dumps(record, sort_keys=True)
                if key not in seen:
                    seen.add(key)
                    records.append(record)

        rowDeltas = {}
        for delta in sorted(map(pathlib.Path, deltas)):
            for directory in sorted(path for path in delta.iterdir() if path.is_dir()) if delta.is_dir() else []:
                if directory.name not in self._rowsByName:
                    refusals.append(f"{directory}: no row '{directory.name[:64]}' in targets.txt")
                    continue
                entries = filesIn(directory)
                misnamed = [entry.name for entry in entries if not re.fullmatch(r"[0-9a-f]{40}", entry.name)]
                if misnamed:
                    refusals.append(f"{directory}: a corpus entry is named by its SHA-1, not {misnamed[0][:48]}")
                    continue
                rowDeltas.setdefault(directory.name, []).append(entries)

        limit = corpusLimit(self._config.policy)
        merged = {}
        for record in records:
            if record["type"] == "merge":
                merged[record["row"]] = max(merged.get(record["row"], 0), record["corpus_bytes"])
        sizes = {}
        copied = 0
        # The namesDigest() of each delta taken, by row.
        digests = {}
        for row in sorted({*rowDeltas, *merged}):
            held = {path.name: path.stat().st_size for path in filesIn(self._config.corpora / row)}
            taken = digests.setdefault(row, set())
            refused = 0
            for entries in rowDeltas.get(row, []):
                held.update((entry.name, entry.stat().st_size) for entry in entries)
                # held only grows, so after the first refusal every later delta is refused too.
                if sum(held.values()) > limit:
                    refused += 1
                    continue
                taken.add(namesDigest(entry.name for entry in entries))
                copied += len(entries)
                for entry in entries:
                    target = self._config.corpora / row / entry.name
                    target.parent.mkdir(parents=True, exist_ok=True)
                    shutil.copy2(entry, target)
            sizes[row] = max(sum(held.values()), merged.get(row, 0))
            if sizes[row] > limit:
                refusals.append(f"row {row}'s corpus would hold {sizes[row]} bytes, past the {limit} of"
                                f" corpus-limit-mb: {refused} of its {len(rowDeltas.get(row, []))} deltas are not"
                                f" taken; minimize it (-merge=1 into an empty directory), then `measure --row {row}`")

        self._config.corpora.mkdir(parents=True, exist_ok=True)
        with open(ledger, "a", encoding="utf-8") as file:
            for record in records:
                file.write(json.dumps(record) + "\n")
        for row, size in sizes.items():
            self.append({"type": "corpus", "row": row, "corpus_bytes": size})
        # By the delta itself, not by the job's word: a delta that was lost or refused credits nothing, and a merge
        # that added nothing lost nothing. A job credited before owes no line, so a collect run again adds none.
        complete = present + records
        credited = {id(record) for record in creditedRuns(complete)}
        owed = {(record["row"], record["run_id"]) for record in complete
                if record["type"] == "run" and id(record) not in credited}
        for merge in merges:
            job = (merge["row"], merge["run_id"])
            if job in owed and (merge["added"] == 0 or merge["delta"] in digests.get(merge["row"], ())):
                owed.remove(job)
                self.append({"type": "credit", "row": merge["row"], "job": merge["run_id"]})
        if annotate:
            self.warnUntriaged({record["row"] for record in records})
        self.say(f"ingested {len(records)} records and {copied} corpus entries; refused {len(refusals)}")
        return refusals


def printStatus(status, stdout):
    for row in status["rows"]:
        print(f"{row['row']:30} {row['pair']:40} {row['cpu_hours']:8.2f}/{row['required_cpu_hours']:6.2f} CPU-h"
              f" asan {row['asan_cpu_hours']:6.2f} edges {row['edges_last_window']}"
              f" open {row['open_findings']} {'done' if row['done'] else ' '.join(row['blockers'])}", file=stdout)
        for job in row["untriaged_jobs"]:
            print(f"  awaits triage: {job}", file=stdout)
    print(f"{status['milestone']}: {'done' if status['done'] else 'not done'} at {status['commit']}", file=stdout)


def parseArguments(argv):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    common = argparse.ArgumentParser(add_help=False)
    common.add_argument("--corpora", type=pathlib.Path,
                        default=pathlib.Path(os.environ.get("ISOLINE_FUZZ_CORPORA", DEFAULT_CORPORA)))
    common.add_argument("--out", type=pathlib.Path, default=ROOT / "out")
    common.add_argument("--counts", type=pathlib.Path, help="also append each new ledger line here")
    common.add_argument("--run-id", default=os.environ.get("ISOLINE_FUZZ_RUN_ID"),
                        help="the job every new ledger line names; by default a name the row's directory under --out"
                             " keeps, unique to it")
    commands = parser.add_subparsers(dest="command", required=True)
    run = commands.add_parser("run", parents=[common])
    run.add_argument("--row", required=True)
    run.add_argument("--build-kind", required=True)
    run.add_argument("--hours", type=float, required=True)
    run.add_argument("--jobs", type=int, default=min(MAX_FORK, os.cpu_count() or 1))
    run.add_argument("--host-kind", default="local", choices=HOST_KINDS)
    run.add_argument("--scope", default="user", choices=tuple(SCOPES))
    run.add_argument("--deadline", type=float, help="the epoch second by which the run ends")
    checkpoint = commands.add_parser("checkpoint", parents=[common])
    checkpoint.add_argument("--row", required=True)
    checkpoint.add_argument("--before", type=pathlib.Path, required=True,
                            help="the corpora checkout as it was before the hours measured")
    merge = commands.add_parser("merge", parents=[common])
    merge.add_argument("--row", required=True)
    merge.add_argument("--delta", type=pathlib.Path)
    measure = commands.add_parser("measure", parents=[common])
    measure.add_argument("--row", required=True)
    replay = commands.add_parser("replay", parents=[common])
    replay.add_argument("--row", required=True)
    replay.add_argument("--preset", required=True)
    seal = commands.add_parser("seal", parents=[common])
    seal.add_argument("directory", type=pathlib.Path)
    seal.add_argument("--recipients", type=pathlib.Path, default=ROOT / ".github" / "fuzzing-recipients.txt")
    seal.add_argument("--output", type=pathlib.Path, required=True)
    seal.add_argument("--age", default=os.environ.get("ISOLINE_AGE", "age"))
    finding = commands.add_parser("finding", parents=[common])
    findingCommands = finding.add_subparsers(dest="action", required=True)
    opening = findingCommands.add_parser("open", parents=[common])
    opening.add_argument("--row", required=True)
    opening.add_argument("--input", type=pathlib.Path, required=True, help="the minimized input")
    opening.add_argument("--kind", required=True, choices=FINDING_KINDS)
    opening.add_argument("--security", default="no", choices=("yes", "no"))
    fixing = findingCommands.add_parser("fix", parents=[common])
    fixing.add_argument("--fingerprint", required=True)
    fixing.add_argument("--commit", required=True)
    fixing.add_argument("--regression", required=True)
    fixing.add_argument("--unit-test", required=True)
    triage = commands.add_parser("triage", parents=[common])
    triage.add_argument("--row", required=True)
    triage.add_argument("--job", required=True, help="the run_id of the job's ledger lines")
    triage.add_argument("--finding", action="append", default=[], help="the fingerprint of a recorded finding")
    triage.add_argument("--duplicates", type=int, default=0, help="further inputs of the findings named")
    triage.add_argument("--dismissed", type=int, default=0, help="false alarms, for the --reason")
    triage.add_argument("--reason", choices=tuple(DISMISSAL_REASONS),
                        help="; ".join(f"{reason}: {meaning}" for reason, meaning in DISMISSAL_REASONS.items()))
    waive = commands.add_parser("waive", parents=[common])
    waive.add_argument("--row", required=True)
    waive.add_argument("--reference", required=True)
    ingest = commands.add_parser("ingest", parents=[common])
    ingest.add_argument("files", nargs="*", type=pathlib.Path)
    ingest.add_argument("--deltas", nargs="*", type=pathlib.Path, default=[])
    ingest.add_argument("--annotate", action="store_true", help="a ::warning:: per row that awaits triage")
    status = commands.add_parser("status", parents=[common])
    status.add_argument("--json", action="store_true")
    status.add_argument("--milestone", default="m-contour")
    status.add_argument("--commit")
    matrix = commands.add_parser("matrix", parents=[common])
    matrix.add_argument("--milestone", default="m-contour")
    matrix.add_argument("--hours-per-job", type=float, required=True)
    recipients = commands.add_parser("check-recipients")
    recipients.add_argument("file", type=pathlib.Path)
    recipients.add_argument("--age", help="an age executable, which must encrypt a probe to all of them")
    custody = commands.add_parser("custody-check")
    custody.add_argument("directory", type=pathlib.Path)
    custody.add_argument("--marker-file", type=pathlib.Path, required=True)
    custody.add_argument("--canary-counts", type=pathlib.Path)
    custody.add_argument("--logs", type=pathlib.Path, help="the directory of the run's job logs")
    custody.add_argument("--expected-logs", type=int, default=0, help="the job logs the run must have stored")
    return parser.parse_args(argv)


def main(argv):
    arguments = parseArguments(argv)
    try:
        if arguments.command == "check-recipients":
            recipients = readRecipients(arguments.file)
            if arguments.age:
                probeRecipients(AgeSealer(arguments.age), recipients)
            print(f"{len(recipients)} recipients")
            return 0
        if arguments.command == "custody-check":
            return custodyMain(arguments)
        kinds = fuzzTables.loadBuildKinds()
        config = Config(source=ROOT, out=arguments.out, corpora=arguments.corpora,
                        rows=fuzzTables.loadTargets(kinds=kinds), kinds=kinds, policy=fuzzTables.loadPolicy(),
                        llvmProfdata=os.environ.get("LLVM_PROFDATA", "llvm-profdata"),
                        llvmCov=os.environ.get("LLVM_COV", "llvm-cov"), runId=arguments.run_id,
                        findingKey=os.environ.get("ISOLINE_FUZZ_FINDING_KEY", "").encode() or None)
        if arguments.run_id and not re.fullmatch(VALUE_PATTERNS["run_id"], arguments.run_id):
            raise CampaignError("--run-id is letters, digits, '.', '_' and '-'")
        sealer = AgeSealer(getattr(arguments, "age", "age"))
        driver = Campaign(config, RusageRunner(), SystemClock(), Git(ROOT), sealer, Host(), sys.stdout)
        command = arguments.command
        if command == "run":
            driver.run(arguments.row, arguments.build_kind, arguments.hours, arguments.jobs, arguments.host_kind,
                       arguments.scope, counts=arguments.counts, deadline=arguments.deadline)
        elif command == "checkpoint":
            driver.checkpoint(arguments.row, arguments.before, arguments.counts)
        elif command == "merge":
            driver.merge(arguments.row, arguments.delta, arguments.counts)
        elif command == "measure":
            driver.measure(arguments.row)
        elif command == "replay":
            return 1 if driver.replay(arguments.row, arguments.preset, arguments.counts) else 0
        elif command == "seal":
            driver.seal(arguments.directory, arguments.recipients, arguments.output)
        elif command == "finding" and arguments.action == "open":
            driver.openFinding(arguments.row, arguments.input, arguments.kind, arguments.security)
        elif command == "finding":
            driver.fixFinding(arguments.fingerprint, arguments.commit, arguments.regression, arguments.unit_test)
        elif command == "triage":
            driver.triage(arguments.row, arguments.job, arguments.finding, arguments.duplicates,
                          arguments.dismissed, arguments.reason)
        elif command == "waive":
            driver.waive(arguments.row, arguments.reference)
        elif command == "ingest":
            refusals = driver.ingest(arguments.files, arguments.deltas, arguments.annotate)
            for refusal in refusals:
                print(f"fuzz-campaign.py: ingest refused {refusal}", file=sys.stderr)
            return 1 if refusals else 0
        elif command == "status":
            status = driver.status(arguments.milestone, arguments.commit)
            if arguments.json:
                print(json.dumps(status, indent=2))
            else:
                printStatus(status, sys.stdout)
        elif command == "matrix":
            status = driver.status(arguments.milestone)
            entries = matrixFor(status, config.rows, kinds, config.policy, arguments.hours_per_job)
            print(json.dumps(campaignPlan(entries, checkpointMatrix(entries, config.rows, kinds))))
    except PlaceholderRecipient as error:
        print(f"fuzz-campaign.py: {error}", file=sys.stderr)
        return PLACEHOLDER_STATUS
    except (CampaignError, fuzzTables.TableError) as error:
        print(f"fuzz-campaign.py: {error}", file=sys.stderr)
        return 1
    return 0


def custodyMain(arguments):
    """custody-check: the files that hold the canary's marker outside a bundle, and whether the canary found it."""
    marker = arguments.marker_file.read_bytes()
    offenders = custodyCheck(arguments.directory, marker)
    for path in offenders:
        print(f"custody-check: the marker is outside a .age bundle in {path.relative_to(arguments.directory)}")
    bundles = list(arguments.directory.rglob("*.age"))
    if not list(arguments.directory.rglob(f"{CANARY_ROW}.age")):
        print(f"custody-check: no {CANARY_ROW}.age bundle: the canary's output never reached the check")
        return 1
    if arguments.logs is not None or arguments.expected_logs:
        logs = len(list(arguments.logs.glob("*.log"))) if arguments.logs and arguments.logs.is_dir() else 0
        if logs < arguments.expected_logs:
            print(f"custody-check: {logs} job logs of the {arguments.expected_logs} the run's jobs wrote: the check"
                  f" would pass on what it never read")
            return 1
    if arguments.canary_counts is not None:
        counts = readRecords(arguments.canary_counts)
        if not any(record["type"] == "run" and record["findings"] + record["reports"] > 0 for record in counts):
            print("custody-check: the canary found nothing, so the check had nothing to find")
            return 1
    print(f"custody-check: {len(offenders)} files hold the marker unsealed; {len(bundles)} bundles")
    return 1 if offenders else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
