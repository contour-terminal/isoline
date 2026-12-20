#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Self-test of scripts/fuzz-campaign.py (P15a Task 3, D3-D5): the command line of a campaign run, the hours from
getrusage, the hour credit, D4's "done" arithmetic, the findings, the merge's quarantine, the matrix, and the crash
custody: a fake fuzzer prints a report holding a marker, and neither the driver's output nor any upload but the
sealed bundle holds it in any spelling. Time, processes, git and the encryption are injected; the real `age` path
runs too when an `age` executable is at hand (ISOLINE_AGE, PATH, or scripts/fetch-tools.py's cache)."""

import base64
import contextlib
import hashlib
import importlib.util
import io
import json
import os
import pathlib
import shutil
import subprocess
import sys
import tarfile
import tempfile
import unittest

SCRIPTS = pathlib.Path(__file__).resolve().parent
ROOT = SCRIPTS.parent


def loadScript(name, moduleName):
    """Loads a script by path: its name is not an importable module name."""
    spec = importlib.util.spec_from_file_location(moduleName, SCRIPTS / name)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


campaign = loadScript("fuzz-campaign.py", "fuzz_campaign")
fuzzTables = campaign.fuzzTables
ROWS = fuzzTables.loadTargets()
KINDS = fuzzTables.loadBuildKinds()
POLICY = fuzzTables.loadPolicy()
BY_NAME = {row["row"]: row for row in ROWS}

HEAD = "a" * 40
FIX = "f" * 40
OLD = "0" * 40
MARKER = b"ISOLINE-CANARY-1"


class FakeGit:
    """HEAD and the ancestry the test says: @p ancestors holds (ancestor, descendant) pairs."""

    def __init__(self, head=HEAD, ancestors=()):
        self._head = head
        self._ancestors = set(ancestors)

    def head(self):
        return self._head

    def isAncestor(self, ancestor, descendant):
        return ancestor == descendant or (ancestor, descendant) in self._ancestors


class FakeClock:
    def now(self):
        return 1_800_000_000.0


class FakeRunner:
    """Records each command; @p effect(command) does what the process would and returns its exit status."""

    def __init__(self, cpuSeconds=0.0, wallSeconds=1.0, effect=None):
        self.commands = []
        self._cpuSeconds = cpuSeconds
        self._wallSeconds = wallSeconds
        self._effect = effect

    def run(self, command, outputPath, errorPath=None):
        self.commands.append(command)
        status = self._effect(command) if self._effect else 0
        outputPath.parent.mkdir(parents=True, exist_ok=True)
        with outputPath.open("ab"):
            pass
        return campaign.Outcome(status=status or 0, cpuSeconds=self._cpuSeconds, wallSeconds=self._wallSeconds)


class UnwrappedRunner:
    """The real runner without the command's wrappers (nice, ionice, prlimit: Linux's), for any host."""

    def run(self, command, outputPath, errorPath=None):
        return campaign.RusageRunner().run(campaign.Command(prefix=[], argv=command.argv,
                                                           environment=command.environment), outputPath)


class XorSealer:
    """A reversible stand-in for age, for hosts without it: the bundle is the tarball XORed with the identity."""

    def __init__(self, identity=b"test-identity"):
        self.identity = identity

    def seal(self, payload, recipients, output):
        output.write_bytes(self.xor(payload))

    def xor(self, data):
        return bytes(byte ^ self.identity[index % len(self.identity)] for index, byte in enumerate(data))

    def open(self, bundle):
        return self.xor(bundle.read_bytes())


def ageExecutable():
    """An age executable, or None: ISOLINE_AGE, PATH, or fetch-tools.py's cache (it downloads nothing)."""
    if os.environ.get("ISOLINE_AGE"):
        return os.environ["ISOLINE_AGE"]
    if shutil.which("age"):
        return shutil.which("age")
    with contextlib.suppress(OSError, subprocess.SubprocessError):
        found = subprocess.run([sys.executable, "-I", str(SCRIPTS / "fetch-tools.py"), "--tool", "age", "--cached"],
                               capture_output=True, text=True, timeout=60).stdout.strip()
        if found:
            return found
    return None


def bundleContents(payload):
    """The files of a sealed run's tarball, concatenated."""
    with tarfile.open(fileobj=io.BytesIO(payload), mode="r:gz") as archive:
        return b"".join(archive.extractfile(member).read() for member in archive.getmembers() if member.isfile())


def runRecord(row, hours, kind="asan", commit=HEAD):
    return {"type": "run", "row": row, "target": BY_NAME[row]["target"], "build_kind": kind, "commit": commit,
            "host_kind": "hosted", "arch": BY_NAME[row]["hosts"].split("|")[0], "cpu_seconds": hours * 3600.0,
            "wall_seconds": 1.0, "jobs": 4, "executions": 1, "corpus_files": 1, "new_corpus_files": 0,
            "findings": 0, "reports": 0, "time": "2026-12-20T00:00:00Z"}


def checkpointRecord(row, hours, edges, commit=HEAD):
    return {"type": "checkpoint", "row": row, "commit": commit, "cpu_hours": float(hours), "edges": edges,
            "corpus_files": 1, "time": "2026-12-20T00:00:00Z"}


def replayRecords(row, commit=HEAD, failures=0):
    return [{"type": "replay", "row": row, "preset": preset, "commit": commit, "inputs": 1, "failures": failures,
             "time": "2026-12-20T00:00:00Z"} for preset in POLICY["replay-presets"].split("|")]


def completeRow(row="interpreter-deterministic", lastEdges=1004, commit=HEAD):
    """A row that meets D4: 50 CPU-hours (12.5 of them asan), checkpoints that plateau, a clean replay."""
    return [runRecord(row, 37.5, "unsanitized", commit), runRecord(row, 12.5, "asan", commit),
            checkpointRecord(row, 45, 1000, commit), checkpointRecord(row, 50, lastEdges, commit),
            *replayRecords(row, commit)]


def statusOf(records, findings=(), git=None, commit=HEAD, rows=ROWS, policy=POLICY, milestone="m-contour"):
    git = git or FakeGit()
    return campaign.computeStatus(rows, policy, list(records), list(findings), git.isAncestor, commit, milestone)


def rowOf(status, name):
    return next(row for row in status["rows"] if row["row"] == name)


class Workspace(unittest.TestCase):
    """A temporary root: a source tree with the regressions, a build tree, a corpora checkout."""

    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.root = pathlib.Path(self.directory.name)
        self.corpora = self.root / "corpora"
        self.corpora.mkdir()
        self.out = self.root / "out"
        self.stdout = io.StringIO()

    def tearDown(self):
        self.directory.cleanup()

    def campaignWith(self, runner, git=None, sealer=None):
        return campaign.Campaign(campaign.Config(source=ROOT, out=self.out, corpora=self.corpora,
                                                 rows=ROWS, kinds=KINDS, policy=POLICY),
                                 runner=runner, clock=FakeClock(), git=git or FakeGit(),
                                 sealer=sealer or XorSealer(), stdout=self.stdout)

    def ledger(self):
        path = self.corpora / "ledger.jsonl"
        return [json.loads(line) for line in path.read_text(encoding="utf-8").splitlines()] if path.exists() else []


class CommandLine(unittest.TestCase):
    def command(self, row, kind, jobs=4, scope="none"):
        paths = campaign.RunPaths(pathlib.Path("/w/out"), BY_NAME[row]["row"])
        return campaign.commandFor(BY_NAME[row], KINDS[kind], ROOT, pathlib.Path("/w/corpora"), paths, hours=1,
                                   jobs=jobs, scope=scope, environment={"CONTOUR_PANE": "1", "PATH": "/bin"})

    def test_command_line_is_niced_and_capped_per_build_kind(self):
        plain = self.command("interpreter-deterministic", "unsanitized")
        self.assertEqual(plain.prefix[:3], ["nice", "-n", "19"])
        self.assertEqual(plain.prefix[3:6], ["ionice", "-c", "3"])
        self.assertIn("prlimit", plain.prefix)
        self.assertIn("--as=12884901888", plain.prefix)
        self.assertTrue(plain.argv[0].endswith("out/clang-fuzz/tests/fuzz/isoline_differential_fuzzer"))
        for flag in ("-fork=4", "-ignore_crashes=1", "-ignore_timeouts=1", "-ignore_ooms=1", "-rss_limit_mb=2048",
                     "-timeout=10", "-max_total_time=3600", "-max_len=8192",
                     "-isoline_participants=reference,interpreter", "-isoline_lane=deterministic",
                     "-isoline_features=m-contour"):
            self.assertIn(flag, plain.argv)
        self.assertNotIn("CONTOUR_PANE", plain.environment)
        self.assertNotIn("ASAN_OPTIONS", plain.environment)

        sanitized = self.command("interpreter-deterministic", "asan")
        self.assertNotIn("prlimit", sanitized.prefix)
        self.assertRegex(sanitized.environment["ASAN_OPTIONS"], r"hard_rss_limit_mb=4096")
        self.assertIn("malloc_context_size=12", sanitized.environment["ASAN_OPTIONS"])
        self.assertTrue(sanitized.argv[0].endswith("out/clang-fuzz-asan/tests/fuzz/isoline_differential_fuzzer"))

        # The timeout scales with the kind's factor (coverage: 2).
        coverage = self.command("interpreter-deterministic", "coverage")
        self.assertIn(f"-timeout={10 * int(KINDS['coverage']['timeout-factor'])}", coverage.argv)

        # The guard rows leave faults to Isoline's handler.
        guard = self.command("guard-x86-64-deterministic", "unsanitized")
        self.assertIn("-handle_segv=0", guard.argv)

        # An outer memory scope of jobs x rss-mb + the kind's headroom.
        scoped = self.command("interpreter-deterministic", "unsanitized", scope="user")
        self.assertIn("systemd-run", scoped.prefix)
        self.assertIn(f"MemoryMax={4 * 2048 + 2048}M", scoped.prefix)
        self.assertIn("MemorySwapMax=0", scoped.prefix)

    def test_fork_never_exceeds_eight(self):
        self.assertIn("-fork=8", self.command("interpreter-deterministic", "asan", jobs=8).argv)
        with self.assertRaises(campaign.CampaignError) as raised:
            self.command("interpreter-deterministic", "asan", jobs=9)
        self.assertIn("8", str(raised.exception))

    def test_a_row_runs_only_in_its_build_kinds(self):
        with self.assertRaises(campaign.CampaignError):
            self.command("guard-x86-64-deterministic", "asan")


class Hours(Workspace):
    def test_cpu_seconds_come_from_rusage(self):
        # Eight processes for ten seconds of wall time, but the children's getrusage says 1234.5 CPU-seconds.
        runner = FakeRunner(cpuSeconds=1234.5, wallSeconds=10.0)
        self.campaignWith(runner).run("compiled-arm64-deterministic", "asan", hours=0.01, jobs=8, hostKind="local",
                                      scope="none", arch="arm64")
        [record] = self.ledger()
        self.assertEqual(record["cpu_seconds"], 1234.5)
        self.assertEqual(record["jobs"], 8)

        # The real runner reads the child's rusage, not the wall clock.
        busy = "import time\nend = time.process_time() + 0.2\nwhile time.process_time() < end: pass\n"
        outcome = campaign.RusageRunner().run(campaign.Command(prefix=[], argv=[sys.executable, "-c", busy],
                                                               environment=dict(os.environ)),
                                              self.root / "busy.log")
        self.assertEqual(outcome.status, 0)
        self.assertGreater(outcome.cpuSeconds, 0.1)

    def test_a_run_refuses_a_host_its_row_does_not_name(self):
        with self.assertRaises(campaign.CampaignError):
            self.campaignWith(FakeRunner()).run("interpreter-deterministic", "asan", hours=0.01, jobs=1,
                                                hostKind="local", scope="none", arch="arm64")

    def test_credit_per_pair_counts_one_pair(self):
        records = [runRecord("interpreter-deterministic", 10), runRecord("differential", 30)]
        status = statusOf(records)
        self.assertEqual(rowOf(status, "interpreter-deterministic")["cpu_hours"], 10)
        self.assertEqual(rowOf(status, "interpreter-production")["cpu_hours"], 0)
        self.assertEqual(rowOf(status, "compiled-x86-64-deterministic")["cpu_hours"], 0)
        self.assertEqual(rowOf(status, "interpreter-deterministic")["pair"], "interpreter/reference@x86-64")

        # every-pair: an hour of a three-way row counts toward each pair it holds, never per-pair.
        threeWay = dict(BY_NAME["interpreter-deterministic"], row="three-way", milestone="-",
                        participants="reference,interpreter,compiled-explicit")
        rows = [*ROWS, threeWay]
        record = dict(runRecord("interpreter-deterministic", 6), row="three-way")
        perPair = statusOf([record], rows=rows)
        everyPair = statusOf([record], rows=rows, policy=dict(POLICY, **{"hour-credit": "every-pair"}))
        self.assertEqual(rowOf(perPair, "interpreter-deterministic")["cpu_hours"], 0)
        self.assertEqual(rowOf(everyPair, "interpreter-deterministic")["cpu_hours"], 6)
        self.assertEqual(rowOf(everyPair, "compiled-x86-64-deterministic")["cpu_hours"], 6)
        self.assertEqual(rowOf(everyPair, "interpreter-production")["cpu_hours"], 0, "another lane")

    def test_asan_share_is_enforced(self):
        row = "interpreter-deterministic"
        short = [runRecord(row, 50, "unsanitized"), runRecord(row, 10, "asan"),
                 checkpointRecord(row, 50, 1000), checkpointRecord(row, 60, 1001), *replayRecords(row)]
        status = rowOf(statusOf(short), row)
        self.assertFalse(status["done"])
        self.assertIn("asan-share", status["blockers"])
        self.assertTrue(rowOf(statusOf(completeRow()), row)["done"])


class Done(unittest.TestCase):
    def test_a_complete_row_is_done(self):
        status = statusOf(completeRow())
        row = rowOf(status, "interpreter-deterministic")
        self.assertTrue(row["done"], row["blockers"])
        self.assertEqual(row["edges_last_window"], 4)
        self.assertFalse(status["done"], "the other seven rows have no hours")
        self.assertEqual(status["schema"], 1)
        self.assertEqual(status["milestone"], "m-contour")
        for key in ("row", "pair", "cpu_hours", "budget", "asan_share", "edges_last_window", "open_findings", "done",
                    "waived"):
            self.assertIn(key, row)

    def test_plateau_from_coverage_checkpoints(self):
        row = "interpreter-deterministic"
        status = rowOf(statusOf(completeRow(lastEdges=1012)), row)
        self.assertFalse(status["done"])
        self.assertFalse(status["plateaued"])
        self.assertEqual(status["edges_last_window"], 12)
        self.assertEqual(status["required_cpu_hours"], 62.5, "the budget extends by 25 %")
        # A checkpoint a window later that adds 3 edges plateaus it once the extension's hours are in.
        more = [*completeRow(lastEdges=1012), runRecord(row, 12.5, "unsanitized"),
                checkpointRecord(row, 62.5, 1015), *replayRecords(row)]
        self.assertTrue(rowOf(statusOf(more), row)["done"])
        # One checkpoint is no plateau.
        single = [runRecord(row, 37.5, "unsanitized"), runRecord(row, 12.5, "asan"), checkpointRecord(row, 50, 9),
                  *replayRecords(row)]
        self.assertFalse(rowOf(statusOf(single), row)["plateaued"])

    def test_open_finding_blocks_done(self):
        finding = {"type": "finding", "state": "open", "fingerprint": "1" * 64, "row": "interpreter-deterministic",
                   "target": "isoline_differential_fuzzer", "kind": "crash", "size": 3, "security": "no",
                   "time": "2026-12-20T00:00:00Z"}
        row = rowOf(statusOf(completeRow(), findings=[finding]), "interpreter-deterministic")
        self.assertFalse(row["done"])
        self.assertEqual(row["open_findings"], 1)

    def test_waiver_is_recorded(self):
        with tempfile.TemporaryDirectory() as directory:
            corpora = pathlib.Path(directory)
            driver = campaign.Campaign(campaign.Config(source=ROOT, out=corpora / "out", corpora=corpora, rows=ROWS,
                                                       kinds=KINDS, policy=POLICY),
                                       runner=FakeRunner(), clock=FakeClock(), git=FakeGit(), sealer=XorSealer(),
                                       stdout=io.StringIO())
            with self.assertRaises(campaign.CampaignError):
                driver.waive("interpreter-deterministic", "the owner said so")
            driver.waive("interpreter-deterministic", "https://github.com/contour-terminal/isoline/issues/186#c1")
            waivers = [json.loads(line) for line in (corpora / "ledger.jsonl").read_text().splitlines()]
        self.assertEqual(waivers[0]["type"], "waiver")
        row = rowOf(statusOf([*completeRow(lastEdges=1012), *waivers]), "interpreter-deterministic")
        self.assertTrue(row["waived"])
        self.assertTrue(row["done"], row["blockers"])
        self.assertEqual(row["required_cpu_hours"], 50)

    def test_status_requires_fixes_in_commit(self):
        fixed = {"type": "finding", "state": "fixed", "fingerprint": "2" * 64, "row": "interpreter-deterministic",
                 "target": "isoline_differential_fuzzer", "kind": "crash", "size": 3, "security": "no",
                 "fix_commit": FIX, "regression": "tests/fuzz/regressions/differential/x", "unit_test": "A.b",
                 "time": "2026-12-20T00:00:00Z"}
        records = completeRow(commit=HEAD)
        contains = FakeGit(ancestors=[(FIX, HEAD)])
        self.assertTrue(rowOf(statusOf(records, [fixed], git=contains), "interpreter-deterministic")["done"])
        # The status asked for a commit without the fix.
        stale = rowOf(statusOf(records, [fixed], git=FakeGit(ancestors=[(FIX, HEAD)]), commit=OLD),
                      "interpreter-deterministic")
        self.assertFalse(stale["done"])
        self.assertIn("fix-not-in-commit", stale["blockers"])
        # The plateau window ran on a commit without the fix.
        uncovered = rowOf(statusOf(records, [fixed], git=FakeGit(ancestors=[(FIX, OLD)]), commit=OLD),
                          "interpreter-deterministic")
        self.assertIn("fixes-not-covered", uncovered["blockers"])

    def test_a_failing_replay_blocks_done(self):
        records = [*completeRow(), *replayRecords("interpreter-deterministic", failures=1)]
        row = rowOf(statusOf(records), "interpreter-deterministic")
        self.assertIn("replay", row["blockers"])


class Findings(Workspace):
    def test_fix_needs_the_regression_and_a_unit_test(self):
        source = self.root / "source"
        regressions = source / "tests" / "fuzz" / "regressions" / "differential"
        regressions.mkdir(parents=True)
        tests = source / "src" / "isoline" / "x"
        tests.mkdir(parents=True)
        (tests / "Thing_test.cpp").write_text('TEST_CASE("Thing.handlesTheFinding")\n', encoding="utf-8")
        minimized = self.root / "minimized"
        minimized.write_bytes(b"\x00\x01minimized")
        fingerprint = hashlib.sha256(minimized.read_bytes()).hexdigest()
        driver = campaign.Campaign(campaign.Config(source=source, out=self.out, corpora=self.corpora, rows=ROWS,
                                                   kinds=KINDS, policy=POLICY),
                                   runner=FakeRunner(), clock=FakeClock(), git=FakeGit(), sealer=XorSealer(),
                                   stdout=self.stdout)
        self.assertEqual(driver.openFinding("interpreter-deterministic", minimized, "crash", security="no"),
                         fingerprint)
        regression = "tests/fuzz/regressions/differential/finding"
        with self.assertRaises(campaign.CampaignError):
            driver.fixFinding(fingerprint, FIX, regression, "Thing.handlesTheFinding")  # no regression file yet
        (source / regression).write_bytes(b"other bytes")
        with self.assertRaises(campaign.CampaignError):
            driver.fixFinding(fingerprint, FIX, regression, "Thing.handlesTheFinding")  # not the minimized input
        (source / regression).write_bytes(minimized.read_bytes())
        with self.assertRaises(campaign.CampaignError):
            driver.fixFinding(fingerprint, FIX, regression, "Thing.noSuchTest")
        driver.fixFinding(fingerprint, FIX, regression, "Thing.handlesTheFinding")
        findings = [json.loads(line) for line in (self.corpora / "findings.jsonl").read_text().splitlines()]
        self.assertEqual([finding["state"] for finding in findings], ["open", "fixed"])
        self.assertEqual(campaign.currentFindings(findings)[fingerprint]["state"], "fixed")

    def test_merge_quarantines_entries_that_fail_under_asan(self):
        paths = campaign.RunPaths(self.out, "interpreter-deterministic")
        paths.corpus.mkdir(parents=True)
        for name, content in (("good", b"good"), ("bad", b"bad"), ("known", b"known")):
            (paths.corpus / name).write_bytes(content)
        (self.corpora / "interpreter-deterministic").mkdir()
        (self.corpora / "interpreter-deterministic" / "known").write_bytes(b"known")

        def effect(command):
            if "-merge=1" in command.argv:
                destination = pathlib.Path(command.argv[command.argv.index("-merge=1") + 1])
                for entry in paths.corpus.iterdir():
                    shutil.copy(entry, destination / entry.name)
                return 0
            return 1 if command.argv[-1].endswith("/bad") else 0

        runner = FakeRunner(effect=effect)
        delta = self.root / "delta"
        self.campaignWith(runner).merge("interpreter-deterministic", delta=delta)
        replayed = [command.argv[-1] for command in runner.commands if "-merge=1" not in command.argv]
        self.assertEqual(sorted(pathlib.Path(name).name for name in replayed), ["bad", "good"], "known is skipped")
        self.assertTrue(all("clang-fuzz-asan" in command.argv[0] for command in runner.commands))
        self.assertTrue((paths.artifacts / "quarantine" / "bad").exists())
        self.assertFalse((paths.corpus / "bad").exists())
        self.assertEqual(sorted(entry.name for entry in (self.corpora / "interpreter-deterministic").iterdir()),
                         ["good", "known"])
        self.assertEqual(sorted(entry.name for entry in delta.iterdir()), ["good"])
        [record] = self.ledger()
        self.assertEqual((record["type"], record["quarantined"], record["added"]), ("merge", 1, 1))

    def test_a_guard_row_merges_through_its_asan_peer(self):
        peer = campaign.asanReplayRow(BY_NAME["guard-x86-64-production"], ROWS)
        self.assertEqual(peer["row"], "compiled-x86-64-production")
        self.assertEqual(campaign.asanReplayRow(BY_NAME["interpreter-production"], ROWS)["row"],
                         "interpreter-production")


class Custody(Workspace):
    FAKE_FUZZER = """#!{python}
import base64, os, sys
marker = {marker!r}
prefix = next(argument.split("=", 1)[1] for argument in sys.argv if argument.startswith("-artifact_prefix="))
print("==isoline== ERROR: the canary crashed on its marker, hex", marker.hex(), "Base64",
      base64.b64encode(marker).decode())
print("0x" + ",0x".join(format(byte, "x") for byte in marker) + ",", file=sys.stderr)
print("#1234: cov: 7 ft: 9 corp: 2 exec/s: 5 oom/timeout/crash: 0/0/1 time: 1s job: 1 dft_time: 0", file=sys.stderr)
with open(prefix + "crash-0123", "wb") as crash:
    crash.write(marker)
corpus = next(argument for argument in sys.argv[1:] if not argument.startswith("-"))
with open(os.path.join(corpus, "entry"), "wb") as entry:
    entry.write(b"public")
"""

    def setUpFuzzer(self):
        binary = self.out / "clang-fuzz-asan" / "tests" / "fuzz" / BY_NAME["canary"]["target"]
        binary.parent.mkdir(parents=True)
        binary.write_text(self.FAKE_FUZZER.format(python=sys.executable, marker=MARKER), encoding="utf-8")
        binary.chmod(0o755)

    def assertNoMarker(self, data, where):
        for spelling in campaign.markerSpellings(MARKER):
            self.assertNotIn(spelling, data, f"{where} holds the marker as {spelling!r}")

    def custodyRun(self, sealer):
        self.setUpFuzzer()
        recipients = self.root / "recipients.txt"
        recipients.write_text(f"# test\n{sealer.recipient}\n", encoding="utf-8")
        upload = self.root / "upload"
        upload.mkdir()
        stderr = io.StringIO()
        driver = self.campaignWith(UnwrappedRunner(), sealer=sealer)
        with contextlib.redirect_stderr(stderr):
            driver.run("canary", "asan", hours=0.001, jobs=1, hostKind="local", scope="none", arch="x86-64",
                       counts=upload / "canary-counts.jsonl")
            driver.seal(campaign.RunPaths(self.out, "canary").directory, recipients, upload / "canary.age")
        for name, data in (("stdout", self.stdout.getvalue()), ("stderr", stderr.getvalue())):
            self.assertNoMarker(data.encode(), f"the driver's {name}")
        self.assertIn("canary asan", self.stdout.getvalue(), "the counts line")
        for path in upload.rglob("*"):
            if path.is_file() and path.suffix != ".age":
                self.assertNoMarker(path.read_bytes(), str(path))
        self.assertNoMarker((self.corpora / "ledger.jsonl").read_bytes(), "the ledger")
        [counts] = [json.loads(line) for line in (upload / "canary-counts.jsonl").read_text().splitlines()]
        self.assertEqual((counts["findings"], counts["executions"]), (1, 1234))
        self.assertGreaterEqual(counts["reports"], 1)
        self.assertEqual(campaign.custodyCheck(upload, MARKER), [])
        return upload / "canary.age"

    def test_output_never_reaches_logs_or_plain_artifacts(self):
        sealer = XorSealer()
        sealer.recipient = "age1" + "q" * 58
        bundle = self.custodyRun(sealer)
        self.assertIn(MARKER, bundleContents(sealer.open(bundle)), "the bundle holds the fuzzer's output")

    def test_output_is_sealed_by_real_age(self):
        age = ageExecutable()
        if age is None:
            self.skipTest("no age executable: the custody-check job of fuzz-campaign.yml runs the real path")
        keygen = pathlib.Path(age).with_name("age-keygen")
        identity = self.root / "identity.txt"
        subprocess.run([str(keygen), "-o", str(identity)], check=True, capture_output=True)
        recipient = next(line.split(": ", 1)[1] for line in identity.read_text().splitlines()
                         if line.startswith("# public key: "))
        sealer = campaign.AgeSealer(age)
        sealer.recipient = recipient
        bundle = self.custodyRun(sealer)
        opened = subprocess.run([age, "--decrypt", "-i", str(identity), str(bundle)], check=True,
                                capture_output=True).stdout
        self.assertIn(MARKER, bundleContents(opened))

    def test_custody_check_finds_every_spelling(self):
        for spelling in campaign.markerSpellings(MARKER):
            with self.subTest(spelling=spelling):
                directory = self.root / f"check-{len(list(self.root.iterdir()))}"
                directory.mkdir()
                (directory / "job.log").write_bytes(b"2026-12-20T00:00:00Z line " + spelling + b" end")
                (directory / "sealed.age").write_bytes(MARKER)
                self.assertEqual([path.name for path in campaign.custodyCheck(directory, MARKER)], ["job.log"])
        # Base64 inside a longer input, at every alignment.
        for prefix in (b"", b"x", b"xy"):
            directory = self.root / f"aligned-{len(prefix)}"
            directory.mkdir()
            (directory / "log.txt").write_bytes(base64.b64encode(prefix + MARKER + b"tail"))
            self.assertEqual(len(campaign.custodyCheck(directory, MARKER)), 1, prefix)

    def test_seal_refuses_without_recipients(self):
        paths = campaign.RunPaths(self.out, "canary")
        paths.logs.mkdir(parents=True)
        driver = self.campaignWith(FakeRunner())
        for text in ("", "# only a comment\n", "REPLACE-WITH-AN-AGE-PUBLIC-KEY\n",
                     "age1" + "q" * 58 + "\nnot-a-key\n"):
            with self.subTest(text=text):
                recipients = self.root / "recipients.txt"
                recipients.write_text(text, encoding="utf-8")
                with self.assertRaises(campaign.CampaignError):
                    driver.seal(paths.directory, recipients, self.root / "out.age")
                self.assertFalse((self.root / "out.age").exists())

    def test_ledger_and_findings_hold_no_input_bytes(self):
        good = runRecord("interpreter-deterministic", 1)
        campaign.validateRecord(good)
        for bad in (dict(good, input=base64.b64encode(MARKER).decode()),
                    dict(good, row=base64.b64encode(MARKER * 4).decode()),
                    dict(good, commit="ISOLINE-CANARY-1"),
                    dict(good, type="report"),
                    {"type": "finding", "state": "open", "fingerprint": MARKER.hex(), "row": "canary",
                     "target": "isoline_canary_crash_fuzzer", "kind": "crash", "size": 16, "security": "no",
                     "time": "2026-12-20T00:00:00Z"}):
            with self.subTest(bad=bad):
                with self.assertRaises(campaign.CampaignError):
                    campaign.validateRecord(bad)
        # ingest appends only valid lines, all or none.
        counts = self.root / "counts.jsonl"
        counts.write_text(json.dumps(good) + "\n" + json.dumps(dict(good, input="AAAA")) + "\n", encoding="utf-8")
        driver = self.campaignWith(FakeRunner())
        with self.assertRaises(campaign.CampaignError):
            driver.ingest([counts])
        self.assertEqual(self.ledger(), [])
        counts.write_text(json.dumps(good) + "\n", encoding="utf-8")
        driver.ingest([counts])
        self.assertEqual(self.ledger(), [good])


    def test_ingest_copies_deltas_within_the_limit(self):
        deltas = self.root / "artifact" / "delta"
        (deltas / "interpreter-deterministic").mkdir(parents=True)
        entry = "0" * 40
        (deltas / "interpreter-deterministic" / entry).write_bytes(b"public entry")
        driver = self.campaignWith(FakeRunner())
        driver.ingest([], deltas=[deltas])
        self.assertEqual((self.corpora / "interpreter-deterministic" / entry).read_bytes(), b"public entry")
        for name in ("no-such-row", "interpreter-deterministic"):
            with self.subTest(name=name):
                bad = self.root / f"bad-{name}"
                (bad / name).mkdir(parents=True)
                (bad / name / ("crash-1" if name != "no-such-row" else entry)).write_bytes(b"x")
                with self.assertRaises(campaign.CampaignError):
                    driver.ingest([], deltas=[bad])
        large = self.root / "large"
        (large / "interpreter-deterministic").mkdir(parents=True)
        (large / "interpreter-deterministic" / ("1" * 40)).write_bytes(bytes(65 << 20))
        with self.assertRaises(campaign.CampaignError):
            driver.ingest([], deltas=[large])
        self.assertFalse((self.corpora / "interpreter-deterministic" / ("1" * 40)).exists())

class Matrix(unittest.TestCase):
    def matrix(self, records=(), hoursPerJob=1.0):
        status = statusOf(records)
        return campaign.matrixFor(status, ROWS, KINDS, POLICY, hoursPerJob=hoursPerJob)

    def test_matrix_shards_fit_the_job_limit(self):
        entries = self.matrix(hoursPerJob=5.0)
        for entry in entries:
            self.assertLessEqual(entry["hours"] + campaign.JOB_OVERHEAD_HOURS, campaign.JOB_WALL_LIMIT_HOURS)
            self.assertLessEqual(entry["jobs"], 8)
        with self.assertRaises(campaign.CampaignError):
            self.matrix(hoursPerJob=5.1)
        self.assertLessEqual(len(self.matrix(hoursPerJob=0.05)), 256)

    def test_matrix_covers_the_remaining_hours_and_share(self):
        entries = self.matrix(hoursPerJob=2.0)  # 8 CPU-hours a job on four cores
        fuzz = [entry for entry in entries if entry["task"] == "fuzz" and entry["row"] == "interpreter-deterministic"]
        asan = [entry for entry in fuzz if entry["build-kind"] == "asan"]
        self.assertEqual(len(asan), 2, "12.5 asan hours in jobs of 8")
        self.assertEqual(len(fuzz), 7, "50 hours in jobs of 8")
        self.assertEqual({entry["runner"] for entry in fuzz}, {"ubuntu-24.04"})
        arm = [entry for entry in entries if entry["row"] == "compiled-arm64-deterministic"]
        self.assertEqual({entry["runner"] for entry in arm}, {"ubuntu-24.04-arm"})
        guard = [entry for entry in entries if entry["row"] == "guard-x86-64-deterministic"]
        self.assertEqual({entry["build-kind"] for entry in guard}, {"unsanitized"})
        self.assertIn("clang-fuzz-asan:isoline_differential_fuzzer", guard[0]["builds"], "its ASan merge peer")
        self.assertIn("clang-fuzz-coverage:isoline_differential_guard_fuzzer", guard[0]["builds"])

    def test_canary_entry_is_always_present(self):
        everythingDone = []
        for row in ROWS:
            if row["milestone"] == "m-contour":
                everythingDone += completeRow(row["row"])
        status = statusOf(everythingDone)
        self.assertTrue(status["done"])
        entries = campaign.matrixFor(status, ROWS, KINDS, POLICY, hoursPerJob=1.0)
        self.assertEqual([entry["task"] for entry in entries], ["canary"])
        self.assertEqual(entries[0]["row"], "canary")

    def test_a_row_with_hours_but_no_clean_replay_replays(self):
        records = [record for record in completeRow() if record["type"] != "replay"]
        entries = self.matrix(records)
        replay = [entry for entry in entries if entry["row"] == "interpreter-deterministic"]
        self.assertEqual([entry["task"] for entry in replay], ["replay"])

    def test_a_row_with_an_open_finding_waits_for_its_fix(self):
        finding = {"type": "finding", "state": "open", "fingerprint": "1" * 64, "row": "interpreter-deterministic",
                   "target": "isoline_differential_fuzzer", "kind": "crash", "size": 3, "security": "no",
                   "time": "2026-12-20T00:00:00Z"}
        status = statusOf([], findings=[finding])
        entries = campaign.matrixFor(status, ROWS, KINDS, POLICY, hoursPerJob=1.0)
        self.assertFalse([entry for entry in entries if entry["row"] == "interpreter-deterministic"])


class Cli(Workspace):
    def test_status_json_is_the_contract(self):
        (self.corpora / "ledger.jsonl").write_text("".join(json.dumps(record) + "\n" for record in completeRow()),
                                                   encoding="utf-8")
        result = subprocess.run([sys.executable, "-I", str(SCRIPTS / "fuzz-campaign.py"), "status", "--json",
                                 "--milestone", "m-contour", "--corpora", str(self.corpora), "--commit", HEAD],
                                capture_output=True, text=True, cwd=ROOT)
        self.assertEqual(result.returncode, 0, result.stderr)
        status = json.loads(result.stdout)
        self.assertEqual(status["commit"], HEAD)
        self.assertFalse(status["done"])
        self.assertEqual(len(status["rows"]), 8)


if __name__ == "__main__":
    unittest.main()
