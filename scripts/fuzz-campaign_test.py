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
import hmac
import importlib.util
import io
import json
import os
import pathlib
import shutil
import signal
import subprocess
import sys
import tarfile
import tempfile
import time
import unittest
import unittest.mock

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
RUN_ID = "12345-1-interpreter-deterministic-asan-0"
# A corpus limit of one MiB, so a test exceeds it with small files.
SMALL_LIMIT = dict(POLICY, **{"corpus-limit-mb": "1"})
MIB = 1 << 20


class FakeGit:
    """HEAD and the ancestry the test says: @p ancestors holds (ancestor, descendant) pairs. Every binary was built
    from HEAD, or from @p built."""

    def __init__(self, head=HEAD, ancestors=(), built=None):
        self._head = head
        self._built = built or head
        self._ancestors = set(ancestors)

    def head(self):
        return self._head

    def builtFrom(self, binary):
        return self._built

    def isAncestor(self, ancestor, descendant):
        return ancestor == descendant or (ancestor, descendant) in self._ancestors


class FakeClock:
    def now(self):
        return 1_800_000_000.0


class FakeHost:
    def __init__(self, machine="x86_64", emulator=None):
        self._machine = machine
        self._emulator = emulator

    def machine(self):
        return self._machine

    def emulator(self):
        return self._emulator


def hostEnvironment():
    """This process's environment without LLVM_PROFILE_FILE, which the coverage preset sets for every test: in a
    campaign's command it marks a coverage replay."""
    return {name: value for name, value in os.environ.items() if name != "LLVM_PROFILE_FILE"}


class FakeRunner:
    """Records each command, which prints @p output (a fork-mode status line) and takes the wall time its
    -max_total_time asks for, or @p wallSeconds; @p effect(command) does what else the process would and returns its
    exit status."""

    def __init__(self, cpuSeconds=0.0, wallSeconds=None, effect=None, output=b"#1: cov: 1\n"):
        self.commands = []
        self.limits = []
        self._cpuSeconds = cpuSeconds
        self._wallSeconds = wallSeconds
        self._effect = effect
        self._output = output

    def run(self, command, outputPath, errorPath=None, limit=None):
        self.commands.append(command)
        self.limits.append(limit)
        outputPath.parent.mkdir(parents=True, exist_ok=True)
        for path in filter(None, (outputPath, errorPath)):
            with path.open("ab") as output:
                output.write(self._output)
        status = self._effect(command) if self._effect else 0
        asked = [float(argument.split("=")[1]) for argument in command.argv if argument.startswith("-max_total_time=")]
        return campaign.Outcome(status=status or 0, cpuSeconds=self._cpuSeconds,
                                wallSeconds=self._wallSeconds or (asked or [1.0])[0])


class CoverageRunner(FakeRunner):
    """The coverage build and its tools: a replay writes the names of its first directory's entries as its profile,
    llvm-profdata merges those of its inputs, and llvm-cov export covers a branch per name, or @p edges in turn;
    @p output is what every process prints."""

    def __init__(self, edges=None, output=b""):
        super().__init__(output=output)
        self._edges = iter(edges) if edges is not None else None

    def run(self, command, outputPath, errorPath=None, limit=None):
        if "export" in command.argv:
            self.commands.append(command)
            [profile] = [argument.split("=", 1)[1] for argument in command.argv
                         if argument.startswith("-instr-profile=")]
            names = pathlib.Path(profile).read_text(encoding="utf-8").split()
            covered = next(self._edges) if self._edges is not None else len(names)
            outputPath.write_text(json.dumps({"data": [{"totals": {"branches": {"covered": covered}}}]}),
                                  encoding="utf-8")
            with errorPath.open("ab") as error:
                error.write(self._output)
            return campaign.Outcome(status=0, cpuSeconds=0.0, wallSeconds=1.0)
        if "LLVM_PROFILE_FILE" in command.environment:
            directories = [argument for argument in command.argv[1:] if not argument.startswith("-")]
            pathlib.Path(command.environment["LLVM_PROFILE_FILE"].replace("%p-%m", "1-1")).write_text(
                "\n".join(path.name for path in pathlib.Path(directories[0]).iterdir()), encoding="utf-8")
        elif "-sparse" in command.argv:
            output = command.argv.index("-o")
            names = {name for path in command.argv[command.argv.index("-sparse") + 1:output]
                     for name in pathlib.Path(path).read_text(encoding="utf-8").split()}
            pathlib.Path(command.argv[output + 1]).write_text("\n".join(names), encoding="utf-8")
        return super().run(command, outputPath, errorPath, limit)


class UnwrappedRunner:
    """The real runner without the command's wrappers (nice, ionice, prlimit: Linux's), for any host. The fake fuzzer
    ends at once, so its wall time is what a run asks for."""

    def run(self, command, outputPath, errorPath=None, limit=None):
        outcome = campaign.RusageRunner().run(campaign.Command(prefix=[], argv=command.argv,
                                                              environment=command.environment), outputPath,
                                              limit=limit)
        return campaign.dataclasses.replace(outcome, wallSeconds=limit - campaign.OVERRUN_SECONDS)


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
            "findings": 0, "reports": 0, "run_id": RUN_ID, "time": "2026-12-20T00:00:00Z"}


def creditRecord(row, job=RUN_ID):
    return {"type": "credit", "row": row, "job": job, "run_id": RUN_ID, "time": "2026-12-20T00:00:00Z"}


def mergeRecord(row, added=(), **values):
    return {"type": "merge", "row": row, "commit": HEAD, "replayed": 1, "findings": 0,
            "added": len(added), "delta": campaign.namesDigest(added), "corpus_files": 1, "corpus_bytes": 1,
            "run_id": RUN_ID, "time": "2026-12-20T00:00:00Z", **values}


def quarantineRecord(row, quarantined):
    return {"type": "quarantine", "row": row, "commit": HEAD, "quarantined": quarantined, "run_id": RUN_ID,
            "time": "2026-12-20T00:00:00Z"}


def findingRecord(row, fingerprint="1" * 64):
    return {"type": "finding", "state": "open", "fingerprint": fingerprint, "row": row,
            "target": BY_NAME[row]["target"], "kind": "crash", "size": 3, "security": "no",
            "time": "2026-12-20T00:00:00Z"}


def checkpointRecord(row, hours, edges, commit=HEAD, before=0, previous=0):
    """A checkpoint at @p hours: @p before edges of the corpus of the checkpoint at @p previous hours, @p edges now."""
    return {"type": "checkpoint", "row": row, "commit": commit, "cpu_hours": float(hours), "edges_before": before,
            "edges": edges, "corpus_before": campaign.namesDigest([str(float(previous))]),
            "corpus": campaign.namesDigest([str(float(hours))]), "corpus_files": 1, "run_id": RUN_ID,
            "time": "2026-12-20T00:00:00Z"}


def replayRecords(row, commit=HEAD, failures=0):
    return [{"type": "replay", "row": row, "preset": preset, "commit": commit, "inputs": 1, "failures": failures,
             "run_id": RUN_ID, "time": "2026-12-20T00:00:00Z"} for preset in POLICY["replay-presets"].split("|")]


def completeRow(row="interpreter-deterministic", lastEdges=1004, commit=HEAD):
    """A row that meets D4: 50 CPU-hours (12.5 of them asan) whose corpus went in, checkpoints that plateau, a clean
    replay."""
    return [runRecord(row, 37.5, "unsanitized", commit), runRecord(row, 12.5, "asan", commit),
            creditRecord(row), checkpointRecord(row, 45, 1000, commit),
            checkpointRecord(row, 50, lastEdges, commit, before=1000, previous=45),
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

    def campaignWith(self, runner, git=None, sealer=None, policy=POLICY, findingKey=None, source=ROOT,
                     environment=None, host=None, runId=RUN_ID, out=None):
        return campaign.Campaign(campaign.Config(source=source, out=out or self.out, corpora=self.corpora,
                                                 rows=ROWS, kinds=KINDS, policy=policy, runId=runId,
                                                 findingKey=findingKey,
                                                 environment=hostEnvironment() if environment is None else environment),
                                 runner=runner, clock=FakeClock(), git=git or FakeGit(),
                                 sealer=sealer or XorSealer(), host=host or FakeHost(), stdout=self.stdout)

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
        self.assertEqual(pathlib.Path(plain.argv[0]),
                         pathlib.Path("/w/out/clang-fuzz/tests/fuzz/isoline_differential_fuzzer"))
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
        self.assertEqual(pathlib.Path(sanitized.argv[0]),
                         pathlib.Path("/w/out/clang-fuzz-asan/tests/fuzz/isoline_differential_fuzzer"))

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
        self.assertIn(f"RuntimeMaxSec={3600 + campaign.OVERRUN_SECONDS}", scoped.prefix)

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
        # Eight processes for 36 seconds of wall time, but the children's getrusage says 1234.5 CPU-seconds.
        runner = FakeRunner(cpuSeconds=1234.5, wallSeconds=36.0)
        self.campaignWith(runner).run("compiled-arm64-deterministic", "asan", hours=0.01, jobs=8, hostKind="local",
                                      scope="none", arch="arm64")
        [record] = self.ledger()
        self.assertEqual(record["cpu_seconds"], 1234.5)
        self.assertEqual(record["jobs"], 8)

    @unittest.skipUnless(hasattr(os, "wait4"), "no wait4: campaigns run on Linux")
    def test_the_real_runner_reads_the_childs_rusage(self):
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
        records = [runRecord("interpreter-deterministic", 10), runRecord("differential", 30),
                   creditRecord("interpreter-deterministic"), creditRecord("differential")]
        status = statusOf(records)
        self.assertEqual(rowOf(status, "interpreter-deterministic")["cpu_hours"], 10)
        self.assertEqual(rowOf(status, "interpreter-production")["cpu_hours"], 0)
        self.assertEqual(rowOf(status, "compiled-x86-64-deterministic")["cpu_hours"], 0)
        self.assertEqual(rowOf(status, "interpreter-deterministic")["pair"], "interpreter/reference@x86-64")

        # every-pair: an hour of a three-way row counts toward each pair it holds, never per-pair.
        threeWay = dict(BY_NAME["interpreter-deterministic"], row="three-way", milestone="-",
                        participants="reference,interpreter,compiled-explicit")
        rows = [*ROWS, threeWay]
        records = [dict(runRecord("interpreter-deterministic", 6), row="three-way"), creditRecord("three-way")]
        perPair = statusOf(records, rows=rows)
        everyPair = statusOf(records, rows=rows, policy=dict(POLICY, **{"hour-credit": "every-pair"}))
        self.assertEqual(rowOf(perPair, "interpreter-deterministic")["cpu_hours"], 0)
        self.assertEqual(rowOf(everyPair, "interpreter-deterministic")["cpu_hours"], 6)
        self.assertEqual(rowOf(everyPair, "compiled-x86-64-deterministic")["cpu_hours"], 6)
        self.assertEqual(rowOf(everyPair, "interpreter-production")["cpu_hours"], 0, "another lane")

    def test_asan_share_is_enforced(self):
        row = "interpreter-deterministic"
        short = [runRecord(row, 50, "unsanitized"), runRecord(row, 10, "asan"), creditRecord(row),
                 checkpointRecord(row, 50, 1000), checkpointRecord(row, 60, 1001, before=1000, previous=50),
                 *replayRecords(row)]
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
                creditRecord(row), checkpointRecord(row, 62.5, 1015, before=1012, previous=50), *replayRecords(row)]
        self.assertTrue(rowOf(statusOf(more), row)["done"])
        # One checkpoint is no plateau.
        single = [runRecord(row, 37.5, "unsanitized"), runRecord(row, 12.5, "asan"), creditRecord(row),
                  checkpointRecord(row, 50, 9), *replayRecords(row)]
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
                                       host=FakeHost(), stdout=io.StringIO())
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
                                   host=FakeHost(), stdout=self.stdout)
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
            return 1 if any(pathlib.Path(argument).name == "bad" for argument in command.argv) else 0

        runner = FakeRunner(effect=effect)
        delta = self.root / "delta"
        self.campaignWith(runner).merge("interpreter-deterministic", delta=delta)
        replayed = {pathlib.Path(argument).name for command in runner.commands if "-merge=1" not in command.argv
                    for argument in command.argv[1:] if not argument.startswith("-")}
        self.assertEqual(replayed, {"bad", "good"}, "known is skipped")
        self.assertTrue(all("clang-fuzz-asan" in command.argv[0] for command in runner.commands))
        self.assertTrue((paths.artifacts / "quarantine" / "bad").exists())
        self.assertFalse((paths.corpus / "bad").exists())
        self.assertEqual(sorted(entry.name for entry in (self.corpora / "interpreter-deterministic").iterdir()),
                         ["good", "known"])
        self.assertEqual(sorted(entry.name for entry in delta.iterdir()), ["good"])
        quarantine, record = self.ledger()
        self.assertEqual((quarantine["type"], quarantine["quarantined"]), ("quarantine", 1))
        self.assertEqual((record["type"], record["replayed"], record["added"]), ("merge", 2, 1))

    def test_a_guard_row_merges_through_its_asan_peer(self):
        peer = campaign.asanReplayRow(BY_NAME["guard-x86-64-production"], ROWS)
        self.assertEqual(peer["row"], "compiled-x86-64-production")
        self.assertEqual(campaign.asanReplayRow(BY_NAME["interpreter-production"], ROWS)["row"],
                         "interpreter-production")


    def test_an_oracle_row_needs_its_oracle(self):
        # Without ISOLINE_WASMTIME the target compares nothing, so its hours and its replays would count for nothing.
        for environment in ({}, {"ISOLINE_WASMTIME": ""}):
            runner = FakeRunner()
            driver = self.campaignWith(runner, environment=environment)
            with self.assertRaisesRegex(campaign.CampaignError, "ISOLINE_WASMTIME"):
                driver.run("gc-wasmtime", "asan", hours=0.01, jobs=1, hostKind="local", scope="none", arch="x86-64")
            with self.assertRaisesRegex(campaign.CampaignError, "ISOLINE_WASMTIME"):
                driver.replay("gc-wasmtime", "clang-release")
            self.assertEqual((runner.commands, self.ledger()), ([], []))
        self.campaignWith(FakeRunner(), environment={"ISOLINE_WASMTIME": "/w/wasmtime"}).run(
            "gc-wasmtime", "asan", hours=0.01, jobs=1, hostKind="local", scope="none", arch="x86-64")
        self.assertEqual(len(self.ledger()), 1)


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

    @unittest.skipUnless(hasattr(os, "wait4"), "no wait4 and no #! scripts: campaigns run on Linux")
    def test_output_never_reaches_logs_or_plain_artifacts(self):
        sealer = XorSealer()
        sealer.recipient = "age1" + "q" * 58
        bundle = self.custodyRun(sealer)
        self.assertIn(MARKER, bundleContents(sealer.open(bundle)), "the bundle holds the fuzzer's output")

    @unittest.skipUnless(hasattr(os, "wait4"), "no wait4 and no #! scripts: campaigns run on Linux")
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
        # ingest appends only valid lines, a job's counts file all or none.
        counts = self.root / "counts.jsonl"
        counts.write_text(json.dumps(good) + "\n" + json.dumps(dict(good, input="AAAA")) + "\n", encoding="utf-8")
        driver = self.campaignWith(FakeRunner())
        self.assertEqual(len(driver.ingest([counts])), 1, "the file is refused")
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
                self.assertEqual(len(driver.ingest([], deltas=[bad])), 1, "the delta is refused")
                self.assertFalse((self.corpora / name / "crash-1").exists())
        self.assertFalse((self.corpora / "no-such-row").exists())
        large = self.root / "large"
        (large / "interpreter-deterministic").mkdir(parents=True)
        (large / "interpreter-deterministic" / ("1" * 40)).write_bytes(bytes(65 << 20))
        self.assertEqual(len(driver.ingest([], deltas=[large])), 1)
        self.assertFalse((self.corpora / "interpreter-deterministic" / ("1" * 40)).exists())


class Earned(Workspace):
    """What `done` must rest on: hours whose corpus went in, a plateau one build measured over an unbroken window, a
    fuzzer that ran, from its row's seeds, and nothing found that nobody looked at."""

    ROW = "interpreter-deterministic"

    def runOf(self, runner, **values):
        arguments = {"hours": 0.01, "jobs": 1, "hostKind": "local", "scope": "none", "arch": "x86-64", **values}
        return self.campaignWith(runner).run(self.ROW, "asan", **arguments)

    def status(self, records, **values):
        return rowOf(statusOf(records, **values), self.ROW)

    # --- untriaged findings

    def test_what_nobody_triaged_blocks_done(self):
        for name, record in (("findings", dict(runRecord(self.ROW, 0), findings=7)),
                             ("reports", dict(runRecord(self.ROW, 0), reports=1)),
                             ("quarantined", quarantineRecord(self.ROW, 5)),
                             ("the merge pass's", mergeRecord(self.ROW, findings=1))):
            with self.subTest(name=name):
                row = self.status([record, *completeRow()])
                self.assertEqual((row["done"], row["blockers"]), (False, ["untriaged"]))
                self.assertEqual(row["untriaged_jobs"], [RUN_ID])
        triage = {"type": "triage", "row": self.ROW, "job": RUN_ID, "findings": [], "duplicates": 0,
                  "dismissed": 7, "reason": "asan-quarantine", "time": "2026-12-20T00:00:00Z"}
        campaign.validateRecord(triage)
        found = dict(runRecord(self.ROW, 0), findings=7)
        self.assertTrue(self.status([found, triage, *completeRow()])["done"])
        self.assertIn("untriaged", self.status([found, dict(triage, job="another"), *completeRow()])["blockers"])
        self.assertIn("untriaged", self.status([triage, found, *completeRow()])["blockers"], "a later line's")
        # The row goes on fuzzing.
        status = statusOf([found])
        entries = campaign.matrixFor(status, ROWS, KINDS, POLICY, hoursPerJob=5.0)
        self.assertTrue([entry for entry in entries if entry["row"] == self.ROW])

    def test_triage_accounts_for_everything_the_job_left(self):
        (self.corpora / "ledger.jsonl").write_text("".join(json.dumps(record) + "\n" for record in (
            dict(runRecord(self.ROW, 1), findings=2, reports=9), quarantineRecord(self.ROW, 1))),
            encoding="utf-8")
        driver = self.campaignWith(FakeRunner())
        with self.assertRaises(campaign.CampaignError):
            driver.triage(self.ROW, RUN_ID, [], 3)  # duplicates of nothing
        minimized = self.root / "minimized"
        minimized.write_bytes(MARKER)
        fingerprint = driver.openFinding(self.ROW, minimized, "crash", security="no")
        for job, fingerprints, duplicates in (("no-such-job", [fingerprint], 2), (RUN_ID, ["2" * 64], 2),
                                              (RUN_ID, [fingerprint], 1), (RUN_ID, [fingerprint] * 3, 0)):
            with self.subTest(job=job, fingerprints=fingerprints, duplicates=duplicates):
                with self.assertRaises(campaign.CampaignError):
                    driver.triage(self.ROW, job, fingerprints, duplicates)
        driver.triage(self.ROW, RUN_ID, [fingerprint], 2)
        record = self.ledger()[-1]
        self.assertEqual({key: record[key] for key in ("type", "row", "job", "findings", "duplicates")},
                         {"type": "triage", "row": self.ROW, "job": RUN_ID, "findings": [fingerprint],
                          "duplicates": 2})
        self.assertEqual((record["dismissed"], record["reason"]), (0, "none"))
        self.assertEqual(self.status(self.ledger())["untriaged_jobs"], [])
        for bad in ([MARKER.decode()], "1" * 64, [1]):
            with self.subTest(bad=bad), self.assertRaises(campaign.CampaignError):
                campaign.validateRecord(dict(record, findings=bad))

    def test_a_row_answers_for_the_finding_another_row_opened(self):
        # Both lanes of an engine meet one bug: the second row's triage names the first one's finding.
        first, second = self.ROW, "interpreter-production"
        source = self.root / "source"
        regression = f"tests/fuzz/regressions/{campaign.fuzzTables.regressionNames(BY_NAME[first])[-1]}/finding"
        (source / regression).parent.mkdir(parents=True)
        (source / regression).write_bytes(b"minimized")
        (source / "src").mkdir()
        (source / "src" / "Thing_test.cpp").write_text('TEST_CASE("Thing.works")\n', encoding="utf-8")
        ledger = self.corpora / "ledger.jsonl"

        def appended(records):
            with ledger.open("a", encoding="utf-8") as file:
                file.writelines(json.dumps(record) + "\n" for record in records)

        def blockers(commit=HEAD, **values):
            git = FakeGit(head=commit, **values)
            status = statusOf(self.ledger(), campaign.readRecords(self.corpora / "findings.jsonl"), git, commit)
            return {name: rowOf(status, name)["blockers"] for name in (first, second)}

        for row in (first, second):
            appended([dict(runRecord(row, 0), findings=1), *completeRow(row)])
        driver = self.campaignWith(FakeRunner(), source=source)
        fingerprint = driver.openFinding(first, source / regression, "crash", security="no")
        driver.triage(first, RUN_ID, [fingerprint], 0)
        # Its one input is a duplicate of a finding it must name.
        with self.assertRaisesRegex(campaign.CampaignError, "--finding"):
            driver.triage(second, RUN_ID, [], 1)
        driver.triage(second, RUN_ID, [fingerprint], 0)
        self.assertEqual(blockers(), {first: ["open-findings"], second: ["open-findings"]})
        # Fixed: neither row's hours, checkpoints or replays ran on the fix.
        driver.fixFinding(fingerprint, FIX, regression, "Thing.works")
        old = ["fixes-not-covered", "replay"]
        fixed = "c" * 40
        self.assertEqual(blockers(fixed, ancestors=[(FIX, fixed)]), {first: old, second: old})
        # A run of both rows on the fix: a window of their own, then their replays.
        for row in (first, second):
            appended([runRecord(row, 10, commit=fixed), creditRecord(row),
                      checkpointRecord(row, 60, 1004, fixed, before=1004, previous=50), *replayRecords(row, fixed)])
        self.assertEqual(blockers(fixed, ancestors=[(FIX, fixed)]), {first: [], second: []})

    def test_a_false_alarm_is_dismissed_for_a_reason_of_the_list(self):
        (self.corpora / "ledger.jsonl").write_text("".join(json.dumps(record) + "\n" for record in (
            dict(runRecord(self.ROW, 0), findings=2), *completeRow())), encoding="utf-8")
        driver = self.campaignWith(FakeRunner())
        for dismissed, reason in ((1, "asan-quarantine"), (2, None), (0, "asan-quarantine"), (2, "not-a-reason")):
            with self.subTest(dismissed=dismissed, reason=reason), self.assertRaises(campaign.CampaignError):
                driver.triage(self.ROW, RUN_ID, [], 0, dismissed, reason)
        driver.triage(self.ROW, RUN_ID, [], 0, 2, "asan-quarantine")
        self.assertEqual((self.ledger()[-1]["dismissed"], self.ledger()[-1]["reason"]), (2, "asan-quarantine"))
        self.assertTrue(self.status(self.ledger())["done"])
        arguments = campaign.parseArguments(["triage", "--row", self.ROW, "--job", RUN_ID, "--dismissed", "2",
                                             "--reason", "asan-quarantine"])
        self.assertEqual((arguments.dismissed, arguments.reason), (2, "asan-quarantine"))

    def test_a_merge_that_fails_still_records_its_quarantine(self):
        paths = campaign.RunPaths(self.out, self.ROW)
        paths.corpus.mkdir(parents=True)
        for name in ("good", "bad"):
            (paths.corpus / name).write_bytes(b"x")
        counts = self.root / "upload" / "job.counts.jsonl"

        def effect(command):
            # The line is there before the merge pass: a job that ends within it uploads the line too.
            if "-merge=1" in command.argv:
                self.assertEqual([record["type"] for record in campaign.readRecords(counts)], ["quarantine"])
                return 1
            return int(any(pathlib.Path(argument).name == "bad" for argument in command.argv))

        with self.assertRaises(campaign.CampaignError):
            self.campaignWith(FakeRunner(effect=effect)).merge(self.ROW, counts=counts)
        self.campaignWith(FakeRunner()).merge(self.ROW)
        self.assertEqual([record["type"] for record in self.ledger()], ["quarantine", "merge", "credit"])
        self.assertEqual(campaign.untriagedJobs(self.ledger()),
                         {RUN_ID: {"findings": 0, "reports": 0, "quarantined": 1}}, "once, not twice")
        # A job's line, which ingest takes and credits nothing for.
        (self.corpora / "ledger.jsonl").unlink()
        self.assertEqual(self.campaignWith(FakeRunner()).ingest([counts]), [])
        self.assertEqual([record["type"] for record in self.ledger()], ["quarantine"])

    def test_ingest_warns_with_counts_alone(self):
        counts = self.root / "job.counts.jsonl"
        counts.write_text(json.dumps(dict(runRecord(self.ROW, 1), findings=2, reports=3)) + "\n", encoding="utf-8")
        driver = self.campaignWith(FakeRunner())
        driver.ingest([counts], annotate=True)
        [warning] = [line for line in self.stdout.getvalue().splitlines() if line.startswith("::warning::")]
        self.assertEqual(warning, f"::warning::{self.ROW} awaits triage: jobs=1 findings=2 reports=3 quarantined=0")

    def test_findings_are_this_runs_and_no_slow_units(self):
        artifacts = campaign.RunPaths(self.out, self.ROW).artifacts
        artifacts.mkdir(parents=True)
        (artifacts / "crash-old").write_bytes(b"an earlier run's")

        def effect(command):
            (artifacts / "slow-unit-1").write_bytes(b"slow")
            (artifacts / "timeout-1").write_bytes(b"found")
            return 0

        self.assertEqual(self.runOf(FakeRunner(effect=effect))["findings"], 1)
        self.assertEqual(self.runOf(FakeRunner())["findings"], 0)

    # --- hours whose corpus went in

    def test_hours_without_their_corpus_do_not_count(self):
        records = [record for record in completeRow() if record["type"] != "credit"]
        row = self.status(records)
        self.assertEqual((row["cpu_hours"], row["uncredited_cpu_hours"]), (0, 50))
        self.assertIn("hours", row["blockers"])
        # A credit reaches the runs before it, never the ones after it.
        later = [*records[:1], creditRecord(self.ROW), *records[1:]]
        self.assertEqual(self.status(later)["cpu_hours"], 37.5)

    def test_ingest_credits_a_job_whose_delta_it_took(self):
        entry = "1" * 40
        counts = self.root / "job.counts.jsonl"
        counts.write_text("".join(json.dumps(record) + "\n" for record in (
            runRecord(self.ROW, 2), mergeRecord(self.ROW, [entry]))), encoding="utf-8")
        driver = self.campaignWith(FakeRunner(), policy=SMALL_LIMIT)
        # The delta never arrived; then it does, as another one; then past the limit; then whole.
        driver.ingest([counts])
        self.assertEqual(self.status(self.ledger())["cpu_hours"], 0)
        for name, size, hours in (("2" * 40, 1, 0), (entry, MIB + 1, 0), (entry, 1, 2)):
            delta = self.root / f"delta-{name[:1]}-{size}"
            (delta / self.ROW).mkdir(parents=True)
            (delta / self.ROW / name).write_bytes(bytes(size))
            driver.ingest([counts], deltas=[delta])
            with self.subTest(name=name, size=size):
                self.assertEqual(self.status(self.ledger())["cpu_hours"], hours)
        driver.ingest([counts], deltas=[delta])
        self.assertEqual(len([record for record in self.ledger() if record["type"] == "credit"]), 1)
        # A run whose merge failed wrote no merge line.
        lost = self.root / "lost.counts.jsonl"
        lost.write_text(json.dumps(dict(runRecord(self.ROW, 2), run_id="lost")) + "\n", encoding="utf-8")
        driver.ingest([lost], deltas=[delta])
        self.assertEqual(self.status(self.ledger())["cpu_hours"], 2)
        # A credit is ingest's own, never a job's claim.
        claim = self.root / "claim.counts.jsonl"
        claim.write_text(json.dumps(creditRecord(self.ROW, "lost")) + "\n", encoding="utf-8")
        self.assertEqual(len(driver.ingest([claim])), 1)

    def test_a_merge_credits_only_what_the_checkout_holds(self):
        self.runOf(FakeRunner(cpuSeconds=3600.0))
        self.campaignWith(FakeRunner()).merge(self.ROW, delta=self.root / "delta")
        self.assertEqual(self.status(self.ledger())["cpu_hours"], 0, "ingest's to credit")
        self.campaignWith(FakeRunner()).merge(self.ROW)
        self.assertEqual(self.status(self.ledger())["cpu_hours"], 1)

    def test_a_merge_replays_in_batches_and_splits_a_failing_one(self):
        paths = campaign.RunPaths(self.out, self.ROW)
        paths.corpus.mkdir(parents=True)
        count = 3 * campaign.REPLAY_BATCH + 1
        for index in range(count):
            (paths.corpus / f"{index:040x}").write_bytes(b"x")
        bad = {f"{index:040x}" for index in (0, 70, 71, count - 1)}

        def effect(command):
            return int(any(pathlib.Path(argument).name in bad for argument in command.argv))

        def replays(runner):
            return [command for command in runner.commands if "-merge=1" not in command.argv]

        runner = FakeRunner(effect=effect)
        self.campaignWith(runner).merge(self.ROW)
        self.assertEqual({path.name for path in (paths.artifacts / "quarantine").iterdir()}, bad)
        self.assertEqual([record["quarantined"] for record in self.ledger() if "quarantined" in record], [len(bad)])
        self.assertLess(len(replays(runner)), 50, "no process per entry")
        passed = {pathlib.Path(argument).name for command in replays(runner) if not effect(command)
                  for argument in command.argv[1:]}
        for path in paths.corpus.iterdir():
            self.assertIn(path.name, passed, "every entry that goes on passed in a batch that passed")
        # No failing batch, no split.
        clean = FakeRunner()
        self.campaignWith(clean).merge(self.ROW)
        self.assertEqual(len(replays(clean)), 3)

    def test_a_row_past_its_corpus_limit_is_not_fuzzed(self):
        size = {"type": "corpus", "row": self.ROW, "corpus_bytes": MIB + 1, "run_id": RUN_ID,
                "time": "2026-12-20T00:00:00Z"}
        entries = campaign.matrixFor(statusOf([size], policy=SMALL_LIMIT), ROWS, KINDS, SMALL_LIMIT, hoursPerJob=5.0)
        self.assertFalse([entry for entry in entries if entry["row"] == self.ROW])

    def test_a_replay_of_nothing_is_not_clean(self):
        records = [*completeRow(), *(dict(record, inputs=0) for record in replayRecords(self.ROW))]
        self.assertEqual(self.status(records)["blockers"], ["replay"])

    # --- the plateau

    def window(self, *checkpoints):
        """The row's status with @p checkpoints after one at 40 hours, each (hours, edges before, edges, previous)."""
        records = [record for record in completeRow() if record["type"] in ("run", "credit")]
        records.append(checkpointRecord(self.ROW, 40, 1000))
        records += [checkpointRecord(self.ROW, hours, edges, before=before, previous=previous)
                    for hours, before, edges, previous in checkpoints]
        return self.status([*records, *replayRecords(self.ROW)])

    def test_the_plateau_sums_what_each_build_measured(self):
        # The second build covers 600 branches fewer: no difference of one build.
        row = self.window((47, 1000, 1002, 40), (50, 400, 402, 47))
        self.assertEqual((row["edges_last_window"], row["plateaued"], row["done"]), (4, True, True))
        self.assertFalse(self.window((47, 1000, 1003, 40), (50, 400, 402, 47))["plateaued"], "3 + 2")
        self.assertFalse(self.window((50, 1000, 400, 40))["plateaued"], "a negative difference")
        self.assertFalse(self.window((47, 1000, 1003, 40), (50, 1003, 1002, 47))["plateaued"], "one of two")
        self.assertFalse(self.window((50, 1000, 1000, 45))["plateaued"], "hours nobody measured before it")

    def test_a_checkpoint_without_both_numbers_is_no_plateau(self):
        for name in ("edges_before", "edges"):
            records = completeRow()
            del records[4][name]
            with self.subTest(name=name):
                self.assertFalse(self.status(records)["plateaued"])
                with self.assertRaises(campaign.CampaignError):
                    campaign.validateRecord(records[4])

    def test_a_checkpoint_measures_both_corpora_with_one_build(self):
        before = self.root / "before"
        for root, entries in ((before, "a"), (self.corpora, "abc")):
            (root / self.ROW).mkdir(parents=True)
            for entry in entries:
                (root / self.ROW / (entry * 40)).write_bytes(b"x")
        runner = CoverageRunner()
        self.campaignWith(runner).checkpoint(self.ROW, before)
        [record] = self.ledger()
        self.assertEqual((record["edges_before"], record["edges"]), (1, 3))
        self.assertEqual(record["corpus_before"], campaign.namesDigest(["a" * 40]))
        self.assertEqual(record["corpus"], campaign.namesDigest([entry * 40 for entry in "abc"]))
        replays = [command for command in runner.commands if "LLVM_PROFILE_FILE" in command.environment]
        self.assertEqual(len({command.argv[0] for command in replays}), 1)
        # The second replay is of what was added alone, over the first one's profile: never fewer edges.
        [_, added] = replays
        directories = [pathlib.Path(argument) for argument in added.argv[1:] if not argument.startswith("-")]
        self.assertEqual([[path.name for path in campaign.filesIn(directory)] for directory in directories],
                         [["b" * 40, "c" * 40]])
        # Nothing added, nothing to replay.
        same = CoverageRunner()
        self.campaignWith(same).checkpoint(self.ROW, self.corpora)
        record = self.ledger().pop()
        self.assertEqual((record["edges_before"], record["edges"]), (3, 3))
        self.assertEqual(len([command for command in same.commands if "LLVM_PROFILE_FILE" in command.environment]), 1)
        # A corpus that lost entries since would keep their edges: no measurement.
        with self.assertRaisesRegex(campaign.CampaignError, "--before"):
            self.campaignWith(CoverageRunner()).checkpoint(self.ROW, self.shrunk())
        with self.assertRaisesRegex(campaign.CampaignError, "--before"):
            self.campaignWith(CoverageRunner()).checkpoint(self.ROW, self.root / "none")
        # A replay that failed covered only part of its corpus: no measurement.
        with self.assertRaises(campaign.CampaignError):
            self.campaignWith(FakeRunner(effect=lambda command: 1)).checkpoint(self.ROW, before)
        self.assertEqual(len(self.ledger()), 2)

    def shrunk(self):
        """A corpora checkout whose row holds an entry that the corpora no longer do."""
        root = self.root / "larger"
        shutil.copytree(self.corpora, root)
        (root / self.ROW / ("d" * 40)).write_bytes(b"x")
        return root

    # --- a fuzzer that ran, from its seeds

    def test_a_fuzzer_that_never_ran_fails_after_its_ledger_line(self):
        for name, runner in (("no input", FakeRunner(output=b"unknown flag\n", effect=lambda command: 2)),
                             ("killed early", FakeRunner(wallSeconds=0.4 * 3600))):
            with self.subTest(name=name):
                before = len(self.ledger())
                with self.assertRaisesRegex(campaign.CampaignError, self.ROW):
                    self.runOf(runner, hours=1)
                self.assertEqual(len(self.ledger()), before + 1, "what it did is recorded")
        # A non-zero exit alone is an ignored crash's.
        self.runOf(FakeRunner(effect=lambda command: 77), hours=1)

    def test_a_missing_seed_directory_is_named(self):
        for row, seeds in (("object", "object-seeds"), ("component-text", "component_text")):
            driver = self.campaignWith(FakeRunner())
            with self.subTest(row=row):
                with self.assertRaisesRegex(campaign.CampaignError, seeds):
                    driver.run(row, "asan", hours=0.01, jobs=1, hostKind="local", scope="none", arch="x86-64")
                self.assertEqual(self.ledger(), [])
        runner = FakeRunner()
        directory = self.out / KINDS["asan"]["preset"] / "tests" / "fuzz" / "object-seeds"
        directory.mkdir(parents=True)
        self.campaignWith(runner).run("object", "asan", hours=0.01, jobs=1, hostKind="local", scope="none",
                                      arch="x86-64")
        self.assertIn(str(directory), runner.commands[-1].argv)

    # --- a GC finding's regression

    def test_a_gc_finding_closes_with_its_own_regression(self):
        source = self.root / "source"
        for name in ("differential", "differential-gc"):
            (source / "tests" / "fuzz" / "regressions" / name).mkdir(parents=True)
            (source / "tests" / "fuzz" / "regressions" / name / "finding").write_bytes(b"gc")
        (source / "src").mkdir()
        (source / "src" / "Thing_test.cpp").write_text('TEST_CASE("Thing.fixed")\n', encoding="utf-8")
        minimized = self.root / "minimized"
        minimized.write_bytes(b"gc")
        runner = FakeRunner()
        driver = self.campaignWith(runner, source=source)
        fingerprint = driver.openFinding("gc-compiled-x86-64", minimized, "crash", security="no")
        with self.assertRaises(campaign.CampaignError):
            driver.fixFinding(fingerprint, FIX, "tests/fuzz/regressions/differential/finding", "Thing.fixed")
        driver.fixFinding(fingerprint, FIX, "tests/fuzz/regressions/differential-gc/finding", "Thing.fixed")
        self.assertEqual(campaign.readRecords(self.corpora / "findings.jsonl")[-1]["state"], "fixed")
        # The row starts from it and replays it.
        driver.run("gc-compiled-x86-64", "asan", hours=0.01, jobs=1, hostKind="local", scope="none", arch="x86-64")
        self.assertIn(str(source / "tests" / "fuzz" / "regressions" / "differential-gc"), runner.commands[-1].argv)
        driver.replay("gc-compiled-x86-64", "clang-release")
        self.assertEqual(self.ledger()[-1]["inputs"], 2)

    # --- custody beyond run and seal

    def test_merge_checkpoint_and_replay_print_no_output(self):
        # Every process prints the marker and fails where it may: neither what the driver prints, nor an error it
        # raises, nor its ledger holds it, and every libFuzzer process writes its artifacts beside the run's.
        row = "guard-x86-64-deterministic"
        paths = campaign.RunPaths(self.out, row)
        paths.corpus.mkdir(parents=True)
        for name in ("good", "bad"):
            (paths.corpus / name).write_bytes(b"x")
        before = self.root / "before"
        before.mkdir()
        spellings = b"\n".join(campaign.markerSpellings(MARKER)) + b"\n"

        def quarantines(command):
            return int(any(pathlib.Path(argument).name == "bad" for argument in command.argv))

        def fails(command):
            return 1

        def driven(runner, call):
            stderr = io.StringIO()
            with contextlib.redirect_stderr(stderr), contextlib.redirect_stdout(stderr):
                try:
                    call(self.campaignWith(runner))
                    raised = ""
                except campaign.CampaignError as error:
                    raised = str(error)
            for text in (self.stdout.getvalue(), stderr.getvalue(), raised):
                for spelling in campaign.markerSpellings(MARKER):
                    self.assertNotIn(spelling.decode(), text)
            self.assertTrue(runner.commands)
            for command in runner.commands:
                if any(argument.startswith("-rss_limit_mb=") for argument in command.argv):
                    self.assertIn(f"-artifact_prefix={paths.artifacts}/", command.argv)
            return raised

        def merging(driver):
            driver.merge(row, delta=self.root / "delta")

        def checking(driver):
            driver.checkpoint(row, before)

        def replaying(driver):
            for preset in POLICY["replay-presets"].split("|"):
                driver.replay(row, preset)

        self.assertEqual(driven(FakeRunner(effect=quarantines, output=spellings), merging), "")
        self.assertTrue(driven(FakeRunner(effect=lambda command: int("-merge=1" in command.argv), output=spellings),
                               merging))
        self.assertEqual(driven(CoverageRunner(output=spellings), checking), "")
        self.assertTrue(driven(FakeRunner(effect=fails, output=spellings), checking))
        self.assertTrue(driven(FakeRunner(output=spellings), checking), "no profile")
        self.assertEqual(driven(FakeRunner(effect=fails, output=spellings), replaying), "")
        self.assertEqual(campaign.custodyCheck(self.corpora, MARKER), [])
        self.assertTrue(campaign.custodyCheck(paths.logs, MARKER), "the logs hold it, for the bundle")


class Start(Workspace):
    """What a campaign checks before its hours are spent, and what ends them: the host, the commit, the job's name,
    the recipients, the milestone, the time limit."""

    ROW = "interpreter-deterministic"

    def commandLine(self, *arguments):
        environment = {name: value for name, value in os.environ.items() if not name.startswith("ISOLINE_")}
        return subprocess.run([sys.executable, "-I", str(SCRIPTS / "fuzz-campaign.py"), *map(str, arguments)],
                              capture_output=True, text=True, cwd=ROOT, env=environment, timeout=60)

    # --- recipients

    def test_the_placeholder_has_an_exit_status_of_its_own(self):
        recipients = self.root / "recipients.txt"
        placeholder = campaign.PLACEHOLDER_RECIPIENT + "\n"
        real = "age1" + "q" * 58 + "\n"
        for text, status in (("# a comment\n" + placeholder, campaign.PLACEHOLDER_STATUS), (real, 0),
                             ("", 1), ("# only a comment\n", 1), ("age1typo\n", 1), (placeholder + real, 1)):
            with self.subTest(text=text):
                recipients.write_text(text, encoding="utf-8")
                self.assertEqual(self.commandLine("check-recipients", recipients).returncode, status)
        self.assertEqual(self.commandLine("check-recipients", self.root / "missing").returncode, 1)
        self.assertNotIn(campaign.PLACEHOLDER_STATUS, (0, 1, 2), "an error's or argparse's")

    def test_a_probe_goes_to_every_recipient(self):
        class PickySealer:
            """Refuses the recipient `typo`, and `classic` together with `hybrid`."""

            def __init__(self):
                self.outputs = []

            def seal(self, payload, recipients, output):
                self.outputs.append(output)
                if "typo" in recipients or {"classic", "hybrid"} <= set(recipients):
                    raise campaign.CampaignError("age failed with exit status 1")
                output.write_bytes(payload)

        sealer = PickySealer()
        campaign.probeRecipients(sealer, ["classic", "other"])
        self.assertEqual(len(sealer.outputs), 1)
        self.assertFalse(sealer.outputs[0].exists(), "the result is discarded")
        with self.assertRaisesRegex(campaign.CampaignError, "recipient 2 of 3"):
            campaign.probeRecipients(sealer, ["classic", "typo", "other"])
        with self.assertRaisesRegex(campaign.CampaignError, "recipients together of 2"):
            campaign.probeRecipients(sealer, ["classic", "hybrid"])

    def test_check_recipients_runs_the_age_it_is_given(self):
        recipients = self.root / "recipients.txt"
        recipients.write_text("age1" + "q" * 58 + "\n", encoding="utf-8")  # no valid checksum
        for age in filter(None, (str(self.root / "no-such-age"), ageExecutable())):
            with self.subTest(age=age):
                result = self.commandLine("check-recipients", recipients, "--age", age)
                self.assertEqual(result.returncode, 1, result.stderr)
                self.assertIn("nothing could be sealed", result.stderr)

    # --- milestone

    def test_an_unknown_milestone_names_the_known_ones(self):
        for command in (["status"], ["matrix", "--hours-per-job", "1"]):
            for milestone in ("m-contuor", "-"):
                with self.subTest(command=command[0], milestone=milestone):
                    result = self.commandLine(*command, f"--milestone={milestone}", "--corpora", self.corpora)
                    self.assertEqual(result.returncode, 1)
                    self.assertIn("m-contour, 1.0, p20a, p20b", result.stderr)

    # --- the commit a binary was built from

    @unittest.skipUnless(shutil.which("git"), "no git")
    def test_a_binary_is_of_the_commit_checked_out_when_it_was_written(self):
        source = self.root / "source"

        def git(*arguments, when=0):
            environment = dict(os.environ, GIT_COMMITTER_DATE=f"@{when} +0000", GIT_AUTHOR_DATE=f"@{when} +0000")
            return subprocess.run(["git", "-c", "user.name=t", "-c", "user.email=t@invalid", *arguments], check=True,
                                  capture_output=True, text=True, env=environment, timeout=60).stdout.strip()

        git("init", str(source))
        commits = []
        for when in (1_700_000_000, 1_700_001_000):
            git("-C", str(source), "commit", "--allow-empty", "-m", "c", when=when)
            commits.append(git("-C", str(source), "rev-parse", "HEAD"))
        binary = self.root / "fuzzer"
        binary.write_bytes(b"")
        reader = campaign.Git(source)
        for written, commit in ((1_700_000_500, commits[0]), (1_700_001_000, commits[1]),
                                (1_700_002_000, commits[1])):
            os.utime(binary, (written, written))
            self.assertEqual(reader.builtFrom(binary), commit)
        os.utime(binary, (1_600_000_000, 1_600_000_000))
        with self.assertRaisesRegex(campaign.CampaignError, "rebuild"):
            reader.builtFrom(binary)
        with self.assertRaisesRegex(campaign.CampaignError, "build it first"):
            reader.builtFrom(self.root / "none")

    def test_every_line_names_the_commit_its_binary_was_built_from(self):
        git = FakeGit(built=OLD)
        paths = campaign.RunPaths(self.out, self.ROW)
        paths.corpus.mkdir(parents=True)
        (paths.corpus / "entry").write_bytes(b"x")
        self.campaignWith(FakeRunner(), git=git).run(self.ROW, "asan", hours=0.01, jobs=1, hostKind="local",
                                                     scope="none")
        self.assertIn(f"built from {OLD}", self.stdout.getvalue())
        self.campaignWith(FakeRunner(), git=git).merge(self.ROW)
        self.campaignWith(CoverageRunner(), git=git).checkpoint(self.ROW, self.corpora)
        self.campaignWith(FakeRunner(), git=git).replay(self.ROW, "clang-release")
        self.assertEqual({record["type"]: record["commit"] for record in self.ledger() if "commit" in record},
                         dict.fromkeys(("run", "merge", "checkpoint", "replay"), OLD))

    # --- emulated hosts

    def test_an_emulated_host_is_refused(self):
        driver = self.campaignWith(FakeRunner(), host=FakeHost("aarch64", "qemu-aarch64-static"))
        with self.assertRaisesRegex(campaign.CampaignError, "emulate"):
            driver.run("compiled-arm64-deterministic", "asan", hours=0.01, jobs=1, hostKind="local", scope="none")
        self.assertEqual(self.ledger(), [])
        self.campaignWith(FakeRunner(), host=FakeHost("aarch64")).run(
            "compiled-arm64-deterministic", "asan", hours=0.01, jobs=1, hostKind="local", scope="none")
        for executable, name in (("/usr/bin/qemu-aarch64-static", "qemu-aarch64-static"),
                                 ("/usr/bin/qemu-aarch64", "qemu-aarch64"), ("/usr/bin/cat", None),
                                 ("/opt/qemu-9/bin/cat", None)):
            self.assertEqual(campaign.emulatorNamed(executable), name)

    # --- the job's name

    def test_two_workstations_name_their_jobs_apart(self):
        trees = (self.root / "one", self.root / "two")
        for out in trees:
            self.campaignWith(FakeRunner(), out=out, runId=None).run(self.ROW, "asan", hours=0.01, jobs=1,
                                                                     hostKind="local", scope="none")
        self.campaignWith(FakeRunner(), out=trees[0], runId=None).merge(self.ROW)
        runs = [record["run_id"] for record in self.ledger() if record["type"] == "run"]
        self.assertEqual(len(set(runs)), 2)
        self.assertEqual([record["run_id"] for record in campaign.creditedRuns(self.ledger())], runs[:1],
                         "a merge credits its own tree's run alone")
        # The name goes with the corpus it stands for.
        shutil.rmtree(campaign.RunPaths(trees[0], self.ROW).directory)
        self.campaignWith(FakeRunner(), out=trees[0], runId=None).run(self.ROW, "asan", hours=0.01, jobs=1,
                                                                      hostKind="local", scope="none")
        self.assertNotIn(self.ledger()[-1]["run_id"], runs)

    # --- the time limit

    def test_a_fuzzer_that_does_not_end_is_ended_and_recorded(self):
        limit = 3600 + campaign.OVERRUN_SECONDS
        runner = FakeRunner(wallSeconds=limit)
        with self.assertRaisesRegex(campaign.CampaignError, "did not end"):
            self.campaignWith(runner).run(self.ROW, "asan", hours=1, jobs=1, hostKind="local", scope="none")
        self.assertEqual(runner.limits, [limit])
        self.assertEqual([record["wall_seconds"] for record in self.ledger()], [limit])
        # A child may still be in its last input when the time is up.
        for row in ROWS:
            factor = max(int(KINDS[kind]["timeout-factor"]) for kind in campaign.kindsOf(row))
            self.assertLess(int(row["timeout-s"]) * factor, campaign.OVERRUN_SECONDS, row["row"])

    def endedRun(self, killed, **options):
        """A sleeping process under a limit of 0.2 seconds, on any host: without wait4 and killpg (Windows), through
        stand-ins over the same child. @p killed says what killpg does to it."""
        children = []
        popen = subprocess.Popen

        def start(*arguments, **values):
            children.append(popen(*arguments, **values))
            self.assertTrue(values["start_new_session"])
            return children[-1]

        def wait4(pid, flags):
            usage = unittest.mock.Mock(ru_utime=1.0, ru_stime=0.5)
            if children[0].poll() is None:
                return 0, 0, usage
            reaped.append(pid)
            return pid, 9, usage

        reaped = []
        fakes = unittest.mock.patch.multiple(campaign.os, create=True, wait4=wait4, WNOHANG=1,
                                             waitstatus_to_exitcode=lambda status: -status,
                                             killpg=lambda pid, number: killed(children[0]))
        with fakes, unittest.mock.patch.object(campaign.subprocess, "Popen", start), \
                unittest.mock.patch.object(campaign.signal, "SIGKILL", 9, create=True):
            try:
                return campaign.RusageRunner(poll=0.02, **options).run(
                    campaign.Command(prefix=[], argv=[sys.executable, "-c", "import time; time.sleep(30)"],
                                     environment=dict(os.environ)), self.root / "sleep.log", limit=0.2)
            finally:
                if not reaped:
                    children[0].returncode = None  # what the runner made up: it still runs
                    children[0].kill()
                    children[0].wait(timeout=30)

    def test_the_runner_ends_the_group_at_its_limit(self):
        outcome = self.endedRun(lambda child: child.kill())
        self.assertEqual((outcome.status, outcome.cpuSeconds), (-9, 1.5))
        self.assertGreaterEqual(outcome.wallSeconds, 0.2)
        self.assertLess(outcome.wallSeconds, 20)

        def refuses(child):
            raise PermissionError

        # One it may not kill: it goes on without it, so the ledger line is written and the job seals.
        outcome = self.endedRun(refuses, stopGrace=0.2)
        self.assertEqual((outcome.status, outcome.cpuSeconds), (-9, 0.0))
        self.assertLess(outcome.wallSeconds, 20)

    @unittest.skipUnless(hasattr(os, "wait4"), "no wait4: campaigns run on Linux")
    def test_the_limit_ends_the_children_too(self):
        # The child holds the pipe the parent inherited: it reads as closed only once both are gone.
        script = "import subprocess, sys\nsubprocess.run([sys.executable, '-c', 'import time; time.sleep(30)'],"\
                 " close_fds=False)\n"
        reader, writer = os.pipe()
        os.set_inheritable(writer, True)
        popen = subprocess.Popen
        with unittest.mock.patch.object(campaign.subprocess, "Popen",
                                        lambda *arguments, **values: popen(*arguments, close_fds=False, **values)):
            outcome = campaign.RusageRunner(poll=0.02).run(
                campaign.Command(prefix=[], argv=[sys.executable, "-c", script],
                                 environment=dict(os.environ)), self.root / "group.log", limit=1)
        os.close(writer)
        self.assertEqual(outcome.status, -signal.SIGKILL)
        os.set_blocking(reader, False)
        deadline = time.monotonic() + 10
        closed = None
        while closed is None and time.monotonic() < deadline:
            try:
                closed = os.read(reader, 1)
            except BlockingIOError:
                time.sleep(0.05)
        os.close(reader)
        self.assertEqual(closed, b"", "the grandchild still runs")


class ReviewFixes(Workspace):
    """The review findings of #444: the corpus limit, ingest's idempotence and allowlist, the counts' range, the
    keyed fingerprints, the custody check's evidence and the run's deadline."""

    def deltaOf(self, name, row, entries):
        """A job's corpus delta: DIR/<row>/<sha1> per (sha1, size) of @p entries."""
        directory = self.root / name / "delta"
        (directory / row).mkdir(parents=True)
        for sha1, size in entries:
            (directory / row / sha1).write_bytes(bytes(size))
        return directory

    def countsOf(self, name, records):
        path = self.root / f"{name}.counts.jsonl"
        path.write_text("".join(json.dumps(record) + "\n" for record in records), encoding="utf-8")
        return path

    def test_merge_over_the_limit_writes_no_delta_but_its_record(self):
        row = "interpreter-deterministic"
        paths = campaign.RunPaths(self.out, row)
        paths.corpus.mkdir(parents=True)
        (paths.corpus / ("a" * 40)).write_bytes(bytes(MIB + 1))

        def effect(command):
            if "-merge=1" in command.argv:
                destination = pathlib.Path(command.argv[command.argv.index("-merge=1") + 1])
                for entry in paths.corpus.iterdir():
                    shutil.copy(entry, destination / entry.name)
            return 0

        delta = self.root / "delta" / row
        with self.assertRaises(campaign.CampaignError):
            self.campaignWith(FakeRunner(effect=effect), policy=SMALL_LIMIT).merge(row, delta=delta)
        self.assertEqual(list(delta.iterdir()) if delta.exists() else [], [], "no delta past the limit")
        [record] = self.ledger()
        self.assertEqual((record["type"], record["corpus_bytes"]), ("merge", MIB + 1))
        self.assertIn("corpus-limit", rowOf(statusOf(self.ledger(), policy=SMALL_LIMIT), row)["blockers"])

    def test_ingest_refuses_one_rows_delta_alone(self):
        # Three shards each under the limit, together past it: the first goes in and earns its hours, whatever the
        # order they are named in. Another row's delta and the counts still go in.
        over, other = "interpreter-deterministic", "interpreter-production"
        first = self.deltaOf("shard-0", over, [("1" * 40, MIB // 2 + 1)])
        second = self.deltaOf("shard-1", over, [("2" * 40, MIB // 2 + 1)])
        third = self.deltaOf("shard-2", other, [("3" * 40, 16)])
        last = self.deltaOf("shard-3", over, [("4" * 40, 16)])
        counts = self.countsOf("shard-0", [
            dict(record, run_id=f"shard-{shard}") for shard, digit, hours in ((0, "1", 1), (1, "2", 2), (3, "4", 4))
            for record in (runRecord(over, hours), mergeRecord(over, [digit * 40]))])
        driver = self.campaignWith(FakeRunner(), policy=SMALL_LIMIT)
        refusals = driver.ingest([counts], deltas=[last, second, third, first])
        self.assertEqual(len(refusals), 1)
        self.assertIn(over, refusals[0])
        self.assertIn("2 of its 3 deltas", refusals[0])
        self.assertEqual([path.name for path in (self.corpora / over).iterdir()], ["1" * 40])
        self.assertEqual([record["job"] for record in self.ledger() if record["type"] == "credit"], ["shard-0"])
        # A collect run again takes and credits the same.
        driver.ingest([counts], deltas=[first, second, third, last])
        self.assertEqual([path.name for path in (self.corpora / over).iterdir()], ["1" * 40])
        self.assertEqual(rowOf(statusOf(self.ledger(), policy=SMALL_LIMIT), over)["cpu_hours"], 1)
        self.assertTrue((self.corpora / other / ("3" * 40)).exists())
        ledger = self.ledger()
        self.assertEqual(len([record for record in ledger if record["type"] == "run"]), 3, "the counts are kept")
        sizes = {record["row"]: record["corpus_bytes"] for record in ledger if record["type"] == "corpus"}
        self.assertEqual(sizes, {over: 2 * (MIB // 2 + 1) + 16, other: 16})
        status = statusOf(ledger, policy=SMALL_LIMIT)
        self.assertIn("corpus-limit", rowOf(status, over)["blockers"])
        self.assertNotIn("corpus-limit", rowOf(status, other)["blockers"])
        # Minimized below the limit, the row's measured size clears the blocker.
        driver.measure(over)
        self.assertNotIn("corpus-limit", rowOf(statusOf(self.ledger(), policy=SMALL_LIMIT), over)["blockers"])

    def test_a_shard_over_the_limit_blocks_its_row(self):
        row = "interpreter-deterministic"
        merge = mergeRecord(row, ["1" * 40], corpus_bytes=MIB + 1)
        self.campaignWith(FakeRunner(), policy=SMALL_LIMIT).ingest([self.countsOf("shard", [merge])])
        self.assertIn("corpus-limit", rowOf(statusOf(self.ledger(), policy=SMALL_LIMIT), row)["blockers"])

    def test_ingest_is_idempotent(self):
        row = "interpreter-deterministic"
        counts = self.countsOf("shard", [runRecord(row, 2), mergeRecord(row), checkpointRecord(row, 2, 10)])
        driver = self.campaignWith(FakeRunner())
        driver.ingest([counts])
        driver.ingest([counts])
        self.assertEqual([record["type"] for record in self.ledger()],
                         ["run", "merge", "checkpoint", "corpus", "credit"])
        self.assertEqual(rowOf(statusOf(self.ledger()), row)["cpu_hours"], 2)
        # Another job's identical counts are its own lines.
        driver.ingest([self.countsOf("other", [dict(record, run_id="12345-1-other-shard")
                                               for record in (runRecord(row, 2), mergeRecord(row))])])
        self.assertEqual(rowOf(statusOf(self.ledger()), row)["cpu_hours"], 4)
        # A run_id is required, and holds no other text.
        for bad in ({key: value for key, value in runRecord(row, 1).items() if key != "run_id"},
                    dict(runRecord(row, 1), run_id="a b")):
            with self.subTest(bad=bad), self.assertRaises(campaign.CampaignError):
                campaign.validateRecord(bad)
        # The driver stamps every record with its run id.
        self.campaignWith(FakeRunner()).run(row, "asan", hours=0.01, jobs=1, hostKind="local", scope="none",
                                            arch="x86-64")
        self.assertEqual(self.ledger()[-1]["run_id"], RUN_ID)

    def test_ingest_takes_only_a_jobs_records(self):
        row = "interpreter-deterministic"
        waiver = {"type": "waiver", "row": row, "reference": "https://example.invalid/x",
                  "time": "2026-12-20T00:00:00Z"}
        finding = {"type": "finding", "state": "open", "fingerprint": "1" * 64, "row": row,
                   "target": "isoline_differential_fuzzer", "kind": "crash", "size": 3, "security": "no",
                   "time": "2026-12-20T00:00:00Z"}
        driver = self.campaignWith(FakeRunner())
        for record in (waiver, finding):
            with self.subTest(type=record["type"]):
                self.assertEqual(len(driver.ingest([self.countsOf(record["type"], [runRecord(row, 1), record])])), 1)
        self.assertEqual(self.ledger(), [])
        self.assertFalse((self.corpora / "findings.jsonl").exists())
        good = self.countsOf("good", [runRecord(row, 1), *replayRecords(row)])
        self.assertEqual(driver.ingest([good]), [])
        self.assertEqual(len(self.ledger()), 3)

    def test_counts_are_finite_and_below_two_to_the_53(self):
        good = runRecord("interpreter-deterministic", 1)
        campaign.validateRecord(dict(good, executions=2 ** 53 - 1))
        for value in (2 ** 53, float("nan"), float("inf"), 1e300):
            with self.subTest(value=value), self.assertRaises(campaign.CampaignError):
                campaign.validateRecord(dict(good, executions=value))
        # NaN as JSON text, too.
        counts = self.root / "nan.counts.jsonl"
        counts.write_text(json.dumps(good).replace('"executions": 1', '"executions": NaN') + "\n", encoding="utf-8")
        self.assertEqual(len(self.campaignWith(FakeRunner()).ingest([counts])), 1)

        # A fuzzer-printed count past 2^53 is no count; the run's record stays valid.
        def effect(command):
            log = pathlib.Path(self.out / "fuzz" / "campaign" / "interpreter-deterministic" / "logs")
            for path in log.glob("run-*.log"):
                path.write_bytes(b"#99999999999999999999: cov: 1\n#77: cov: 2\n")  # over the runner's own line
            return 0

        record = self.campaignWith(FakeRunner(effect=effect)).run("interpreter-deterministic", "asan", hours=0.01,
                                                                  jobs=1, hostKind="local", scope="none",
                                                                  arch="x86-64")
        self.assertLess(record["executions"], 2 ** 53)

    def test_security_findings_use_a_keyed_digest(self):
        source = self.root / "source"
        (source / "tests" / "fuzz" / "regressions" / "differential").mkdir(parents=True)
        (source / "src").mkdir()
        (source / "src" / "Thing_test.cpp").write_text('TEST_CASE("Thing.fixed")\n', encoding="utf-8")
        minimized = self.root / "minimized"
        minimized.write_bytes(b"\x01")
        row = "interpreter-deterministic"
        with self.assertRaises(campaign.CampaignError):
            self.campaignWith(FakeRunner(), source=source).openFinding(row, minimized, "crash", security="yes")
        key = b"the owner's finding key"
        driver = self.campaignWith(FakeRunner(), findingKey=key, source=source)
        fingerprint = driver.openFinding(row, minimized, "crash", security="yes")
        self.assertEqual(fingerprint, hmac.new(key, b"\x01", hashlib.sha256).hexdigest())
        self.assertNotEqual(fingerprint, hashlib.sha256(b"\x01").hexdigest())
        [record] = [json.loads(line) for line in (self.corpora / "findings.jsonl").read_text().splitlines()]
        self.assertNotIn("size", record, "a security finding's size would narrow a brute force")
        regression = "tests/fuzz/regressions/differential/finding"
        (source / regression).write_bytes(b"\x01")
        driver.fixFinding(fingerprint, FIX, regression, "Thing.fixed")
        # A finding that is no security one keeps the plain digest and its size.
        other = self.root / "other"
        other.write_bytes(b"\x02\x03")
        self.assertEqual(driver.openFinding(row, other, "crash", security="no"),
                         hashlib.sha256(b"\x02\x03").hexdigest())

    def custody(self, directory, *extra):
        marker = self.root / "marker"
        marker.write_bytes(MARKER)
        return subprocess.run([sys.executable, "-I", str(SCRIPTS / "fuzz-campaign.py"), "custody-check",
                               str(directory), "--marker-file", str(marker), *extra],
                              capture_output=True, text=True, cwd=ROOT)

    def test_custody_check_needs_every_log_and_the_canarys_bundle(self):
        stored = self.root / "stored"
        logs = stored / "logs"
        logs.mkdir(parents=True)
        (stored / "artifacts" / "campaign-other").mkdir(parents=True)
        (stored / "artifacts" / "campaign-other" / "other.age").write_bytes(b"sealed")
        self.assertNotEqual(self.custody(stored, "--logs", str(logs), "--expected-logs", "3").returncode, 0,
                            "no canary bundle, no logs")
        (stored / "artifacts" / "campaign-canary").mkdir()
        (stored / "artifacts" / "campaign-canary" / "canary.age").write_bytes(b"sealed")
        result = self.custody(stored, "--logs", str(logs), "--expected-logs", "3")
        self.assertNotEqual(result.returncode, 0, "zero logs of three")
        self.assertIn("logs", result.stdout)
        for index in range(3):
            (logs / f"{index}.log").write_text("counts only\n", encoding="utf-8")
        result = self.custody(stored, "--logs", str(logs), "--expected-logs", "3")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_a_run_ends_before_the_deadline(self):
        now = FakeClock().now()
        runner = FakeRunner()
        driver = self.campaignWith(runner)
        driver.run("interpreter-deterministic", "asan", hours=5, jobs=1, hostKind="local", scope="none",
                   arch="x86-64", deadline=now + 1800)
        self.assertIn("-max_total_time=1800", runner.commands[-1].argv)
        driver.run("interpreter-deterministic", "asan", hours=0.25, jobs=1, hostKind="local", scope="none",
                   arch="x86-64", deadline=now + 7200)
        self.assertIn("-max_total_time=900", runner.commands[-1].argv)
        with self.assertRaises(campaign.CampaignError):
            driver.run("interpreter-deterministic", "asan", hours=5, jobs=1, hostKind="local", scope="none",
                       arch="x86-64", deadline=now - 1)

    def test_checkpoints_run_once_per_fuzzed_row(self):
        status = statusOf([])
        entries = campaign.matrixFor(status, ROWS, KINDS, POLICY, hoursPerJob=1.0)
        checkpoints = campaign.checkpointMatrix(entries, ROWS, KINDS)
        fuzzed = sorted({entry["row"] for entry in entries if entry["task"] == "fuzz"})
        self.assertEqual(sorted(entry["row"] for entry in checkpoints), fuzzed)
        for entry in checkpoints:
            row = BY_NAME[entry["row"]]
            self.assertEqual(entry["builds"], [f"{KINDS['coverage']['preset']}:{row['target']}"])
            self.assertEqual(entry["runner"], campaign.HOSTED_RUNNERS[row["hosts"].split("|")[0]][0])
        plan = campaign.campaignPlan(entries, checkpoints)
        self.assertEqual(plan["fuzz"], {"include": entries})
        self.assertEqual(plan["checkpoints"], {"include": checkpoints})
        self.assertEqual(plan["expected_logs"], len(entries) + len(checkpoints) + 3,
                         "and matrix, deploy-key and collect")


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
        # Its own tree and its ASan merge peer's; the coverage build is the checkpoint job's alone.
        self.assertEqual(guard[0]["builds"], ["clang-fuzz:isoline_differential_guard_fuzzer",
                                              "clang-fuzz-asan:isoline_differential_fuzzer"])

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
