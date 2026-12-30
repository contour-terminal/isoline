#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Lint of .github/workflows/fuzz-campaign.yml (P15a Task 4, D5, D6): its matrix comes from the fuzz-target table
through scripts/fuzz-campaign.py, it uploads only sealed bundles, counts and ASan-replayed corpus deltas, the custody
check runs after every campaign job and always has the canary to find, the corpora deploy key reaches the deploy-key
and collect jobs alone, neither of which runs a fuzzer, and no fuzz step traces its commands. The custody-check job is
the primary check: it inspects what GitHub stored of the run; this lint holds the YAML to the rules that check relies
on."""

import importlib.util
import os
import pathlib
import re
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
WORKFLOW = ROOT / ".github" / "workflows" / "fuzz-campaign.yml"
RECIPIENTS = ROOT / ".github" / "fuzzing-recipients.txt"


def loadScript(name, moduleName):
    spec = importlib.util.spec_from_file_location(moduleName, ROOT / "scripts" / name)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


campaign = loadScript("fuzz-campaign.py", "fuzz_campaign")
TEXT = WORKFLOW.read_text(encoding="utf-8")


def jobs():
    """The workflow's jobs: name -> its text (the lines under `jobs:` indented by two spaces and below)."""
    body = TEXT.split("\njobs:\n", 1)[1]
    found = {}
    current = None
    for line in body.splitlines():
        header = re.match(r"^  ([a-z][a-z0-9-]*):\s*$", line)
        if header:
            current = header.group(1)
            found[current] = []
        elif current is not None:
            found[current].append(line)
    return {name: "\n".join(lines) for name, lines in found.items()}


def withoutComments(text):
    return "\n".join(line.split(" #", 1)[0] for line in text.splitlines() if not line.lstrip().startswith("#"))


def needsOf(job):
    match = re.search(r"^    needs: \[([^\]]*)\]", job, re.M) or re.search(r"^    needs: (\S+)", job, re.M)
    return [name.strip() for name in match.group(1).split(",")] if match else []


JOBS = jobs()


def steps(job):
    """A job's steps, each its text (from its `      - ` line to the next one)."""
    found = []
    for line in job.splitlines():
        if line.startswith("      - "):
            found.append([line])
        elif found and (line.startswith("        ") or not line.strip()):
            found[-1].append(line)
        elif found and not line.startswith("      "):
            break
    return ["\n".join(lines) for lines in found]


def stepNamed(job, name):
    [step] = [step for step in steps(job) if re.search(rf"name: {re.escape(name)}\b", step)]
    return step


def scriptOf(step):
    """A step's `run: |` script."""
    lines = step.split("        run: |\n", 1)[1].splitlines()
    return "\n".join(line.removeprefix(" " * 10) for line in lines) + "\n"


def bashExecutable():
    """A bash, or None: on Windows the one Git brings, never System32's, which starts WSL."""
    if os.name != "nt":
        return shutil.which("bash")
    git = shutil.which("git")
    candidates = [parent / "bin" / "bash.exe" for parent in pathlib.Path(git).parents] if git else []
    return next((str(path) for path in candidates if path.is_file()), None)


BASH = bashExecutable()
# The jobs that hold the corpora deploy key.
KEY_JOBS = ("deploy-key", "collect")


def bash(script, directory, **environment):
    """Runs @p script in @p directory with @p environment added."""
    return subprocess.run([BASH, "-c", script], cwd=directory, env={**os.environ, **environment}, timeout=60,
                          capture_output=True, text=True, stdin=subprocess.DEVNULL)


def timeoutOf(text, indent):
    match = re.search(rf"(?m)^{' ' * indent}timeout-minutes: (\d+)$", text)
    return int(match.group(1)) if match else None


def envOf(job, name):
    match = re.search(rf"(?m)^      {name}: (\d+)$", job)
    return int(match.group(1)) if match else None


def pinsOf(text):
    """The actions a workflow uses from other repositories: name -> the set of its pins, commit and version."""
    pins = {}
    for name, pin in re.findall(r"uses: ([\w.-]+/[\w./-]+)@([0-9a-f]{40} # \S+)", text):
        pins.setdefault(name, set()).add(pin)
    return pins


class Workflow(unittest.TestCase):
    def test_every_job_that_configures_fetches_the_unicode_data_first(self):
        # docs/ci.md, "libunicode's Unicode data": the action before the first configure, and a configure that would
        # still download the data fails.
        self.assertIn('\n  ISOLINE_REQUIRE_UNICODE_DATA: "1"\n', TEXT.split("\njobs:\n", 1)[0])
        configuring = [name for name, job in JOBS.items() if "cmake --preset" in withoutComments(job)]
        self.assertEqual(configuring, ["campaign", "checkpoint"])
        for name in configuring:
            with self.subTest(job=name):
                code = withoutComments(JOBS[name])
                self.assertIn("uses: ./.github/actions/unicode-data", code)
                self.assertLess(code.index("uses: ./.github/actions/unicode-data"), code.index("cmake --preset"))

    def test_every_build_makes_room_on_its_runner(self):
        # docs/ci.md, "Room for a hosted build": a runner out of memory is lost, and runs no later step.
        for name in ("campaign", "checkpoint"):
            builds = [line.strip() for line in withoutComments(JOBS[name]).splitlines() if "cmake --build" in line]
            self.assertTrue(builds)
            for build in builds:
                self.assertRegex(build, r"^scripts/hosted-build\.sh cmake --build ", name)

    def test_every_job_has_a_limit(self):
        # docs/ci.md, "Twice the slowest": at most 350 minutes, ten below GitHub's own.
        for name, job in JOBS.items():
            with self.subTest(job=name):
                limit = timeoutOf(job, 4)
                self.assertIsNotNone(limit)
                self.assertLessEqual(limit, 350)
        # A step's limit is no use past its job's.
        checkpoint = JOBS["checkpoint"]
        bounds = [timeoutOf(step, 8) or 0 for step in steps(checkpoint)]
        self.assertGreaterEqual(timeoutOf(checkpoint, 4), sum(bounds))

    def test_actions_and_llvm_are_the_build_workflows(self):
        build = (WORKFLOW.parent / "build.yml").read_text(encoding="utf-8")
        used = pinsOf(TEXT)
        self.assertTrue(used)
        for name, pins in used.items():
            self.assertEqual(pins, pinsOf(build)[name], name)
        version = re.compile(r'(?m)^  LLVM_VERSION: "(\d+)"$')
        self.assertEqual(version.findall(TEXT), version.findall(build))

    def test_the_oracle_rows_have_their_wasmtime(self):
        # As fuzz.yml: without ISOLINE_WASMTIME the oracle target compares nothing.
        code = withoutComments(JOBS["campaign"])
        self.assertIn("fetch-tools.py --tool wasmtime", code)
        self.assertIn('echo "ISOLINE_WASMTIME=$wasmtime" >> "$GITHUB_ENV"', code)

    def test_matrix_comes_from_the_table(self):
        self.assertIn("scripts/fuzz-campaign.py matrix", JOBS["matrix"])
        self.assertIn("fromJSON(needs.matrix.outputs.matrix)", JOBS["campaign"])
        rows = campaign.fuzzTables.loadTargets()
        # The campaign rows (the differential ones, whose names are no common word: `load` is also json.load).
        for row in rows:
            if row["milestone"] != "-" and row["kind"] == "differential":
                self.assertNotRegex(withoutComments(TEXT), rf"\b{re.escape(row['row'])}\b",
                                    f"row {row['row']} is hand-listed in the workflow")

    def test_uploads_are_age_or_counts_only(self):
        lines = TEXT.splitlines()
        uploads = [index for index, line in enumerate(lines) if "uses: actions/upload-artifact@" in line]
        self.assertTrue(uploads, "the campaign jobs upload their bundles")
        for index in uploads:
            paths = []
            for line in lines[index + 1:]:
                if re.match(r"^\s*- ", line) or re.match(r"^  \S", line):
                    break
                paths.append(line)
            block = "\n".join(paths)
            listed = re.search(r"path: \|\n((?:\s{12,}\S.*\n?)+)", block)
            self.assertIsNotNone(listed, "each upload lists its paths")
            for path in [line.strip() for line in listed.group(1).splitlines() if line.strip()]:
                with self.subTest(path=path):
                    self.assertRegex(path, r"^\$\{\{ env\.UPLOAD \}\}/(\*\.age|\*\.counts\.jsonl|delta/)$")

    def test_custody_check_runs_after_every_campaign_job(self):
        custody = JOBS["custody-check"]
        self.assertEqual(set(needsOf(custody)), {"matrix", "campaign", "checkpoint", "collect"})
        self.assertRegex(custody, r"(?m)^    if: always\(\)", "it runs when a campaign job fails too")
        self.assertIn("actions/jobs/", custody, "it reads the job logs GitHub stored")
        self.assertIn("actions/download-artifact", custody, "and every artifact")
        self.assertIn("fuzz-campaign.py custody-check", custody)
        self.assertIn("tests/fuzz/seeds/canary/marker", custody)
        self.assertIn("--canary-counts", custody)
        for name, job in JOBS.items():
            if name != "custody-check":
                self.assertNotIn("custody-check", needsOf(job), f"{name} runs after the custody check")

    def test_canary_entry_is_always_present(self):
        rows = campaign.fuzzTables.loadTargets()
        kinds = campaign.fuzzTables.loadBuildKinds()
        policy = campaign.fuzzTables.loadPolicy()
        status = {"rows": []}
        entries = campaign.matrixFor(status, rows, kinds, policy, hoursPerJob=1.0)
        self.assertEqual([entry["task"] for entry in entries], ["canary"])
        self.assertIn("matrix.task", JOBS["campaign"], "the campaign job runs each entry's task")
        self.assertIn("canary", JOBS["campaign"])

    def test_collect_pushes_with_a_bounded_rebase_retry(self):
        # Every milestone pushes to one corpora repository; a concurrent push is retried, never lost.
        collect = withoutComments(JOBS["collect"])
        self.assertRegex(collect, r"for attempt in (\d+ ){2,}\d+; do", "a bounded retry")
        self.assertRegex(collect, r"push --quiet; then\n(.*\n){1,6}.*pull --rebase", "rebase, then push again")
        self.assertRegex(collect, r"sleep \$\(\(", "with a growing backoff")
        self.assertIn("'*.jsonl merge=union'", collect)
        self.assertIn(".git/info/attributes", collect, "the union merge, whatever the corpora repository holds")

    @unittest.skipUnless(BASH, "no bash")
    def test_a_failed_pull_is_one_failed_attempt(self):
        # The step's own loop over a git that fails as told: its pushes and pulls in turn, 0 or 1 each.
        script = scriptOf(stepNamed(JOBS["collect"], "Push the ledger and the corpora"))
        loop = script[script.index("for attempt in"):]
        stub = """set -euo pipefail
        corpora=corpora refused=0
        sleep() { :; }
        git() {
          case "$*" in
            *" push "*) echo push >> calls; results=PUSHES ;;
            *" pull --rebase "*) echo pull >> calls; results=PULLS ;;
            *" rebase --abort") echo abort >> calls; return 128 ;;
            *) echo "unexpected: $*" >> calls; return 1 ;;
          esac
          local count; count=$(grep -c "^${results:0:4}" <<< "$(tr a-z A-Z < calls)")
          return "$(cut -d' ' -f"$count" <<< "${!results}")"
        }
        """
        for name, pushes, pulls, status, calls in (
                ("a failed pull, then a good one", "1 1 0 0 0", "1 0 0 0 0", 0, "push pull abort push pull push"),
                ("no push ever", "1 1 1 1 1", "1 1 1 1 1", 1, " ".join(["push pull abort"] * 5))):
            with self.subTest(name=name), tempfile.TemporaryDirectory() as directory:
                result = bash(stub + loop, directory, PUSHES=pushes, PULLS=pulls)
                self.assertEqual(result.returncode, status, result.stderr)
                self.assertEqual((pathlib.Path(directory) / "calls").read_text().split(), calls.split())

    @unittest.skipUnless(BASH, "no bash")
    def test_only_the_placeholder_leaves_a_scheduled_run_quiet(self):
        script = "python3() { return \"$STATUS\"; }\ngit() { echo cloned; exit 9; }\n" + scriptOf(
            stepNamed(JOBS["matrix"], "Plan"))
        placeholder = campaign.PLACEHOLDER_STATUS
        for event, status, expected, output in (("schedule", placeholder, 0, "enabled=false\n"),
                                                ("workflow_dispatch", placeholder, 1, ""), ("schedule", 1, 1, ""),
                                                ("workflow_dispatch", 1, 1, ""), ("schedule", 0, 9, "")):
            with self.subTest(event=event, status=status), tempfile.TemporaryDirectory() as directory:
                outputs = pathlib.Path(directory) / "outputs"
                outputs.touch()
                result = bash(script, directory, STATUS=str(status), GITHUB_EVENT_NAME=event, GITHUB_OUTPUT="outputs",
                              CORPORA_REPOSITORY="o/r", RUNNER_TEMP=".", MILESTONE="m-contour")
                self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
                self.assertEqual(outputs.read_text(), output)
                self.assertEqual("::error::" in result.stdout, expected == 1)

    @unittest.skipUnless(shutil.which("git"), "no git")
    def test_ledger_appends_rebase_cleanly(self):
        # Two collect jobs append to the ledger at once: the second rebases onto the first and keeps both lines.
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)

            def git(*arguments, cwd=root):
                subprocess.run(["git", "-c", "user.name=t", "-c", "user.email=t@invalid", "-c", "init.defaultBranch=m",
                                *arguments], cwd=cwd, check=True, capture_output=True)

            git("init", "--bare", "origin.git")
            git("clone", "origin.git", "seed")
            (root / "seed" / "ledger.jsonl").write_text('{"line": 0}\n', encoding="utf-8")
            git("add", "ledger.jsonl", cwd=root / "seed")
            git("commit", "-m", "seed", cwd=root / "seed")
            git("push", "origin", "HEAD", cwd=root / "seed")
            for name in ("first", "second"):
                git("clone", "origin.git", name)
                with open(root / name / ".git" / "info" / "attributes", "a", encoding="utf-8") as attributes:
                    attributes.write("*.jsonl merge=union\n")
                with open(root / name / "ledger.jsonl", "a", encoding="utf-8") as ledger:
                    ledger.write(f'{{"line": "{name}"}}\n')
                git("commit", "-am", name, cwd=root / name)
            git("push", "origin", "HEAD", cwd=root / "first")
            git("pull", "--rebase", cwd=root / "second")
            git("push", "origin", "HEAD", cwd=root / "second")
            lines = (root / "second" / "ledger.jsonl").read_text(encoding="utf-8").splitlines()
        self.assertEqual(sorted(lines), sorted(['{"line": 0}', '{"line": "first"}', '{"line": "second"}']))

    def test_checkpoints_run_once_per_row_on_every_shards_counts(self):
        self.assertNotIn("fuzz-campaign.py checkpoint", JOBS["campaign"], "a shard sees only its own hours")
        checkpoint = JOBS["checkpoint"]
        self.assertEqual(set(needsOf(checkpoint)), {"matrix", "campaign"})
        self.assertIn("fromJSON(needs.matrix.outputs.checkpoints)", checkpoint)
        code = withoutComments(checkpoint)
        ingest = code.index("fuzz-campaign.py ingest")
        self.assertLess(ingest, code.index("fuzz-campaign.py checkpoint"), "it ingests every shard first")
        # Against the corpora as they were before the run, in every run: an unmeasured increment is no plateau's.
        self.assertLess(code.index('cp -r "$CORPORA" "$RUNNER_TEMP/before"'), ingest)
        self.assertIn('--before "$RUNNER_TEMP/before"', code)
        self.assertIn("checkpoint", needsOf(JOBS["collect"]))
        collect = withoutComments(JOBS["collect"])
        self.assertRegex(collect, r'ingest "\$\{counts\[@\]\}" "\$\{checkpoints\[@\]\}"',
                         "the checkpoints after the runs they measure")

    def test_campaign_job_fits_its_deadline(self):
        campaign_ = JOBS["campaign"]
        limit = timeoutOf(campaign_, 4)
        self.assertIsNotNone(limit)
        self.assertLessEqual(limit, 345, "below the hosted six hours")
        self.assertEqual(envOf(campaign_, "JOB_MINUTES"), limit)
        self.assertIn('--deadline "$DEADLINE"', stepNamed(campaign_, "Fuzz"))
        tail = sum(timeoutOf(stepNamed(campaign_, name), 8) for name in ("Merge", "Seal", "Upload"))
        self.assertGreater(envOf(campaign_, "TAIL_MINUTES") * 60, tail * 60 + campaign.OVERRUN_SECONDS,
                           "what runs after the fuzzer fits")
        self.assertGreaterEqual(timeoutOf(stepNamed(campaign_, "Merge"), 8), 75, "docs/fuzzing.md's estimate")
        # One the driver had to end may take the grace too; its job merges nothing.
        ended = sum(timeoutOf(stepNamed(campaign_, name), 8) for name in ("Seal", "Upload"))
        self.assertGreater(envOf(campaign_, "TAIL_MINUTES") * 60,
                           ended * 60 + campaign.OVERRUN_SECONDS + campaign.STOP_GRACE_SECONDS)
        for name in ("Build", "Merge", "Replay"):
            self.assertIsNotNone(timeoutOf(stepNamed(campaign_, name), 8), name)
        checkpoint = JOBS["checkpoint"]
        self.assertIsNotNone(timeoutOf(checkpoint, 4))
        for name in ("Build", "Checkpoint"):
            self.assertIsNotNone(timeoutOf(stepNamed(checkpoint, name), 8), name)

    def test_a_failed_fuzzer_is_still_sealed_and_uploaded(self):
        # The driver fails the Fuzz step when the fuzzer never ran: its log is in the bundle.
        for name in ("Seal", "Upload"):
            self.assertRegex(stepNamed(JOBS["campaign"], name), r"(?m)^        if: always\(\)$", name)

    def test_a_failed_checkpoint_is_sealed_and_uploaded(self):
        # Its error names a log, and its replay may write a crash input: both leave the runner in a bundle.
        checkpoint = JOBS["checkpoint"]
        for name in ("Seal", "Upload"):
            self.assertRegex(stepNamed(checkpoint, name), r"(?m)^        if: always\(\)$", name)
        self.assertIn('fuzz-campaign.py seal "out/fuzz/campaign/$ROW"', stepNamed(checkpoint, "Seal"))
        self.assertIn('--output "$UPLOAD/$NAME.age" --age "$ISOLINE_AGE"', stepNamed(checkpoint, "Seal"))
        self.assertIn("${{ env.UPLOAD }}/*.age", stepNamed(checkpoint, "Upload"))
        code = withoutComments(checkpoint)
        self.assertLess(code.index("ISOLINE_AGE=$age"), code.index("name: Build"))
        self.assertLess(code.index("name: Checkpoint"), code.index("name: Seal"))

    def test_every_recipient_is_probed_before_the_build(self):
        code = withoutComments(JOBS["campaign"])
        probe = code.index('check-recipients .github/fuzzing-recipients.txt --age "$age"')
        self.assertLess(code.index("fetch-tools.py --tool age"), probe)
        self.assertLess(probe, code.index("name: Build"))

    def test_the_deploy_key_is_tried_before_any_fuzzing(self):
        job = JOBS["deploy-key"]
        self.assertLessEqual(timeoutOf(job, 4), 10, "a short job")
        self.assertIn("push --quiet --dry-run", withoutComments(job), "a key that only reads would pass an ls-remote")
        self.assertIn("deploy-key", needsOf(JOBS["campaign"]))
        self.assertNotRegex(JOBS["campaign"], r"(?m)^    if: .*always\(\)", "a failed key skips it")
        for name in ("checkpoint", "collect", "custody-check"):
            self.assertIn("needs.campaign.result != 'skipped'", JOBS[name], f"{name} has nothing to do then")

    def test_only_collect_warns_of_what_awaits_triage(self):
        for name, job in JOBS.items():
            with self.subTest(job=name):
                self.assertEqual("--annotate" in withoutComments(job), name == "collect")

    def test_the_fuzzed_binaries_run_without_credentials(self):
        for name in ("campaign", "checkpoint", "collect"):
            checkouts = [step for step in steps(JOBS[name]) if "actions/checkout@" in step]
            self.assertTrue(checkouts)
            for step in checkouts:
                self.assertIn("persist-credentials: false", step, name)

    def test_custody_check_counts_the_logs_and_names_the_canary(self):
        custody = JOBS["custody-check"]
        self.assertIn("needs.matrix.outputs.expected-logs", custody)
        self.assertIn("--expected-logs", custody)
        self.assertIn('.conclusion != "skipped"', custody, "a skipped job has no log")
        self.assertIn("expected-logs:", JOBS["matrix"])

    def test_deploy_key_lives_in_an_environment_and_leaves_no_file(self):
        for name, job in JOBS.items():
            with self.subTest(job=name):
                environment = re.search(r"(?m)^    environment: (\S+)$", job)
                self.assertEqual(environment.group(1) if environment else None,
                                 "fuzz-corpora" if name in KEY_JOBS else None)
        for name in KEY_JOBS:
            self.assertIn("trap 'rm -f \"$key\"' EXIT", JOBS[name])

    def test_only_the_key_jobs_name_the_key_and_they_run_no_fuzzer(self):
        for name, job in JOBS.items():
            with self.subTest(job=name):
                uses = "ISOLINE_FUZZ_CORPORA_DEPLOY_KEY" in job or "secrets." in job
                self.assertEqual(uses, name in KEY_JOBS, f"{name}: the deploy key belongs to {KEY_JOBS} alone")
        for name in KEY_JOBS:
            code = withoutComments(JOBS[name])
            self.assertNotRegex(code, r"cmake|fuzz-campaign\.py (run|merge|checkpoint|replay)\b", name)
            # The key goes from the variable into its file, and nowhere else.
            self.assertEqual(re.findall(r'.*"\$DEPLOY_KEY".*', code),
                             ['          if [ -z "$DEPLOY_KEY" ]; then',
                              "          (umask 077 && printf '%s\\n' \"$DEPLOY_KEY\" > \"$key\")"], name)
        header = TEXT.split("\njobs:\n", 1)[0]
        self.assertNotIn("secrets.", header)

    def test_no_set_x_in_fuzz_steps(self):
        code = withoutComments(TEXT)
        for pattern in (r"set -[a-wyz]*x", r"set -o xtrace", r"bash -x", r"shell: bash -\w*x"):
            self.assertNotRegex(code, pattern)

    def test_permissions_are_read_only_by_default(self):
        header = TEXT.split("\njobs:\n", 1)[0]
        self.assertRegex(header, r"\npermissions:\n  contents: read\n")
        for name, job in JOBS.items():
            with self.subTest(job=name):
                self.assertNotRegex(job, r"(contents|actions|packages|id-token): write")

    def test_the_committed_recipients_refuse_until_the_owner_adds_keys(self):
        # The placeholder makes seal refuse; the owner's keys replace it (#186's owner input 2). A file that is
        # neither, a mistyped key's, fails here by readRecipients' own error.
        try:
            self.assertTrue(campaign.readRecipients(RECIPIENTS))
        except campaign.PlaceholderRecipient:
            self.assertIn(campaign.PLACEHOLDER_RECIPIENT, RECIPIENTS.read_text(encoding="utf-8").splitlines())

    def test_triggers_are_dispatch_and_schedule(self):
        header = TEXT.split("\njobs:\n", 1)[0]
        self.assertIn("workflow_dispatch:", header)
        self.assertIn("schedule:", header)
        self.assertNotRegex(header, r"\n  (push|pull_request|pull_request_target):", "never on a push or a PR")


if __name__ == "__main__":
    unittest.main()
