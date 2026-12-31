#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Self-test of scripts/oss-fuzz.py (docs/fuzzing.md, "OSS-Fuzz"): which rows of the fuzz-target table become a fuzzer
of each OSS-Fuzz build, what its files hold, and that `check` and `smoke` fail on what is missing or fails. The
fuzzers and the seed writers are stand-ins: no build, no network."""

import configparser
import contextlib
import importlib.util
import io
import os
import pathlib
import re
import stat
import sys
import tempfile
import unittest
import zipfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
SCRIPT = ROOT / "scripts" / "oss-fuzz.py"
BUILD_SCRIPT = ROOT / "scripts" / "oss-fuzz-build.sh"


def loadModule():
    spec = importlib.util.spec_from_file_location("oss_fuzz", SCRIPT)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


ossFuzz = loadModule()
fuzzTables = ossFuzz.fuzzTables
KINDS = fuzzTables.loadBuildKinds()
ROWS = fuzzTables.loadTargets(kinds=KINDS)
BY_NAME = {row["row"]: row for row in ROWS}


def names(sanitizer, host="x86_64"):
    return [row["row"] for row in ossFuzz.selectRows(ROWS, host, sanitizer)]


def makeExecutable(path, text):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8")
    path.chmod(path.stat().st_mode | stat.S_IXUSR)


class Selection(unittest.TestCase):
    def test_no_canary_no_oracle_and_only_the_hosts_rows(self):
        for sanitizer in ossFuzz.SANITIZERS:
            for host in ("x86_64", "aarch64"):
                with self.subTest(sanitizer=sanitizer, host=host):
                    selected = ossFuzz.selectRows(ROWS, host, sanitizer)
                    self.assertTrue(selected)
                    for row in selected:
                        self.assertNotIn(row["kind"], ("canary", "oracle"))
                        self.assertIn(fuzzTables.hostNamed(host), row["hosts"].split("|"))

    def test_every_other_row_is_fuzzed_by_some_build(self):
        fuzzed = {name for sanitizer in ossFuzz.SANITIZERS for host in ("x86_64", "aarch64")
                  for name in names(sanitizer, host)}
        left = {row["row"] for row in ROWS} - fuzzed
        self.assertEqual({name for name in left if BY_NAME[name]["kind"] not in ("canary", "oracle")},
                         {row["row"] for row in ROWS if row["build-kinds"] == "tsan"})

    def test_guard_pages_run_without_address_sanitizer(self):
        guard = {row["row"] for row in ROWS if row["bounds"] == "guard-pages"}
        self.assertFalse(guard & set(names("address")))
        self.assertTrue(guard <= set(names("undefined")))
        self.assertTrue(guard <= set(names("coverage")))

    def test_an_unknown_sanitizer_is_named(self):
        with self.assertRaises(ossFuzz.StageError) as raised:
            ossFuzz.selectRows(ROWS, "x86_64", "nonesuch")
        self.assertIn("nonesuch", str(raised.exception))

    def test_fuzzer_names_are_unique_and_plain(self):
        found = [ossFuzz.fuzzerName(row) for row in ROWS]
        self.assertEqual(len(found), len(set(found)))
        for name in found:
            self.assertRegex(name, r"^isoline_[a-z0-9_]+_fuzzer$")


class Options(unittest.TestCase):
    def read(self, name):
        # As ClusterFuzz and run_fuzzer's parse_options.py do: configparser, whose keys are lower-cased.
        parser = configparser.ConfigParser()
        parser.read_string(ossFuzz.optionsText(BY_NAME[name], KINDS))
        return {section: dict(parser.items(section)) for section in parser.sections()}

    def test_every_flag_survives_the_parser(self):
        for row in ROWS:
            with self.subTest(row=row["row"]):
                section = self.read(row["row"])["libfuzzer"]
                for flag in fuzzTables.libFuzzerFlags(row):
                    name, value = flag.removeprefix("-").split("=", 1)
                    self.assertEqual(section[name], value)
                self.assertEqual(section["max_len"], row["max-len"])

    def test_the_guard_rows_leave_the_faults_to_isoline(self):
        section = self.read("differential-guard")["libfuzzer"]
        self.assertEqual((section["handle_segv"], section["handle_bus"]), ("0", "0"))

    def test_the_threads_rows_name_their_lane(self):
        for lane in ("t1", "t2", "t2s"):
            self.assertEqual(self.read(f"threads-{lane}")["libfuzzer"]["isoline_lane"], lane)

    def test_the_memory_limit_is_the_machines(self):
        self.assertEqual(self.read("object")["libfuzzer"]["rss_limit_mb"], str(ossFuzz.MEMORY_LIMIT_MB))
        self.assertEqual(self.read("load")["libfuzzer"]["rss_limit_mb"], "2048")

    def test_every_sanitizer_gets_the_kinds_and_the_rows_options(self):
        options = self.read("differential")
        for section in ("asan", "msan", "ubsan"):
            with self.subTest(section=section):
                self.assertEqual(options[section], {"allocator_may_return_null": "1", "allow_user_segv_handler": "1",
                                                    "malloc_context_size": "12"})


class Corpus(unittest.TestCase):
    def test_archives_are_deterministic_deduplicated_and_uncut(self):
        with tempfile.TemporaryDirectory() as scratch:
            scratch = pathlib.Path(scratch)
            first, second = scratch / "a", scratch / "b"
            (first / "nested").mkdir(parents=True)
            second.mkdir()
            (first / "one").write_bytes(b"one")
            (first / "nested" / "two").write_bytes(b"two")
            (second / "again").write_bytes(b"one")
            (second / "long").write_bytes(b"x" * 9)
            written = ossFuzz.writeCorpus(scratch / "1.zip", [first, second], 8)
            for file in (*first.rglob("*"), *second.rglob("*")):
                os.utime(file, (0, 0))
            ossFuzz.writeCorpus(scratch / "2.zip", [second, first], 8)
            self.assertEqual(written, (2, 1))
            self.assertEqual((scratch / "1.zip").read_bytes(), (scratch / "2.zip").read_bytes())
            with zipfile.ZipFile(scratch / "1.zip") as archive:
                self.assertEqual({archive.read(name) for name in archive.namelist()}, {b"one", b"two"})


class Stage(unittest.TestCase):
    """stage() and check() over a build tree of stand-ins."""

    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.build = pathlib.Path(directory.name) / "build"
        self.out = pathlib.Path(directory.name) / "out"
        self.commands = []
        for row in ROWS:
            makeExecutable(self.build / "tests" / "fuzz" / row["target"], row["target"])
            for seed in row["seeds"].split("|"):
                if seed.startswith("build:"):
                    directory = self.build / "tests" / "fuzz" / seed.removeprefix("build:")
                    directory.mkdir(parents=True, exist_ok=True)
                    (directory / "written-by-the-build").write_bytes(b"built")

    def writeSeeds(self, command):
        """Stands in for a seed writer: one seed in the directory the command names."""
        self.commands.append(command)
        directory = next(pathlib.Path(word) for word in command[1:] if self.build.as_posix() in pathlib.Path(word).as_posix())
        directory.mkdir(parents=True, exist_ok=True)
        (directory / "generated").write_bytes(b"generated by " + pathlib.Path(command[0]).name.encode())

    def stage(self, sanitizer="undefined"):
        with contextlib.redirect_stdout(io.StringIO()):
            ossFuzz.stage(self.build, self.out, "x86_64", sanitizer, run=self.writeSeeds)

    def problems(self, sanitizer="undefined"):
        return ossFuzz.check(self.out, "x86_64", sanitizer)

    def test_out_holds_what_the_table_says(self):
        for sanitizer in ossFuzz.SANITIZERS:
            with self.subTest(sanitizer=sanitizer):
                self.out = self.build.parent / f"out-{sanitizer}"
                self.stage(sanitizer)
                self.assertEqual(self.problems(sanitizer), [])
                fuzzers = {path.name for path in self.out.iterdir() if path.suffix == ""}
                self.assertEqual(fuzzers, {ossFuzz.fuzzerName(BY_NAME[name]) for name in names(sanitizer)})

    def test_a_rows_fuzzer_is_its_target(self):
        self.stage()
        self.assertEqual((self.out / "isoline_threads_t2s_fuzzer").read_text(encoding="utf-8"), "isoline_threads_fuzzer")

    def test_the_generated_seeds_are_written_and_packed(self):
        self.stage()
        for name, writer in (("load", b"isoline-fuzz-seeds"), ("object", b"isoline-object-seeds")):
            with self.subTest(row=name), zipfile.ZipFile(self.out / f"isoline_{name}_fuzzer_seed_corpus.zip") as archive:
                self.assertIn(b"generated by " + writer, {archive.read(entry) for entry in archive.namelist()})
        self.assertEqual(sorted(command[1] for command in self.commands if command[0].endswith("isoline-fuzz-seeds")),
                         ["load", "text"])
        self.assertTrue(all("262144" in command for command in self.commands if len(command) == 4))

    def test_a_missing_target_is_named(self):
        (self.build / "tests" / "fuzz" / "isoline_text_fuzzer").unlink()
        with self.assertRaises(ossFuzz.StageError) as raised:
            self.stage()
        self.assertIn("isoline_text_fuzzer", str(raised.exception))

    def test_a_missing_seed_directory_is_named(self):
        directory = self.build / "tests" / "fuzz" / "seeds" / "component_text"
        (directory / "written-by-the-build").unlink()
        directory.rmdir()
        with self.assertRaises(ossFuzz.StageError) as raised:
            self.stage()
        self.assertIn("component_text", str(raised.exception))

    def test_check_names_what_is_missing_or_wrong(self):
        self.stage()
        (self.out / "isoline_load_fuzzer").unlink()
        (self.out / "isoline_text_fuzzer_seed_corpus.zip").unlink()
        (self.out / "isoline_dwarf_fuzzer.options").write_text("[libfuzzer]\ntimeout = 1\n", encoding="utf-8")
        with zipfile.ZipFile(self.out / "isoline_json_fuzzer_seed_corpus.zip", "w"):
            pass
        (self.out / "isoline_stray_fuzzer").write_text("", encoding="utf-8")
        problems = "\n".join(self.problems())
        for word in ("isoline_load_fuzzer:", "isoline_text_fuzzer_seed_corpus.zip", "isoline_dwarf_fuzzer.options",
                     "isoline_json_fuzzer_seed_corpus.zip", "isoline_stray_fuzzer"):
            with self.subTest(word=word):
                self.assertIn(word, problems)
        self.assertEqual(len(problems.splitlines()), 5)

    def test_check_fails_the_command(self):
        self.out.mkdir()
        errors = io.StringIO()
        with contextlib.redirect_stderr(errors):
            status = ossFuzz.main(["check", "--out", str(self.out), "--host", "x86_64", "--sanitizer", "address"])
        self.assertEqual(status, 1)
        self.assertIn("isoline_load_fuzzer", errors.getvalue())


class Smoke(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.out = pathlib.Path(directory.name) / "out"
        self.out.mkdir()
        self.rows = [BY_NAME["load"], BY_NAME["threads-t1"]]
        for row in self.rows:
            name = ossFuzz.fuzzerName(row)
            (self.out / name).write_text("", encoding="utf-8")
            (self.out / f"{name}.options").write_text(ossFuzz.optionsText(row, KINDS), encoding="utf-8")
            with zipfile.ZipFile(self.out / f"{name}_seed_corpus.zip", "w") as archive:
                archive.writestr("seed", b"seed")
        self.runs = []

    def smoke(self, statusOf):
        def run(command, environment, seconds):
            corpus = [pathlib.Path(word) for word in command if pathlib.Path(word).is_dir()]
            self.runs.append((command, environment, [entry.name for path in corpus for entry in path.iterdir()]))
            return statusOf(command), "the fuzzer's output"

        with contextlib.redirect_stdout(io.StringIO()) as output:
            failures = ossFuzz.smoke(self.out, self.rows, 3, 1, self.out.parent / "findings", run=run)
        return failures, output.getvalue()

    def test_each_fuzzer_starts_bare_and_then_runs_its_corpus_with_its_options(self):
        failures, _ = self.smoke(lambda command: 0)
        self.assertEqual(failures, [])
        self.assertEqual(len(self.runs), 4)
        bare = [run for run in self.runs if "-runs=4" in run[0]]
        self.assertEqual(len(bare), 2)
        for command, environment, corpus in bare:
            self.assertEqual((command[1], corpus, environment), ("--", [], dict(os.environ)))
        command, environment, corpus = next(run for run in self.runs if "-isoline_lane=t1" in run[0])
        self.assertEqual(command[1], "--")
        self.assertIn("-max_total_time=3", command)
        self.assertIn("-max_len=4096", command)
        self.assertEqual(corpus, ["seed"])
        self.assertIn(f"-artifact_prefix={self.out.parent / 'findings' / 'isoline_threads_t1_fuzzer'}-", command)
        self.assertIn("malloc_context_size=8", environment["ASAN_OPTIONS"].split(":"))

    def test_a_failing_fuzzer_is_named_with_its_output(self):
        failures, output = self.smoke(lambda command: 77 if "threads" in command[0] else 0)
        self.assertEqual(failures, ["isoline_threads_t1_fuzzer"])
        self.assertIn("the fuzzer's output", output)
        self.assertIn("77", output)


class ProcessRun(unittest.TestCase):
    def test_a_hang_is_ended_and_fails(self):
        status, output = ossFuzz.runFuzzer([sys.executable, "-c", "import time; print('started', flush=True); time.sleep(60)"],
                                           dict(os.environ), 1)
        self.assertNotEqual(status, 0)
        self.assertIn("ended after 1 s", output)

    def test_the_status_and_the_output_are_the_processes(self):
        status, output = ossFuzz.runFuzzer([sys.executable, "-c", "import sys; print('said'); sys.exit(3)"],
                                           dict(os.environ), 30)
        self.assertEqual((status, output.strip()), (3, "said"))


class BuildScript(unittest.TestCase):
    def test_it_builds_the_mode_and_stages_it(self):
        text = BUILD_SCRIPT.read_text(encoding="utf-8")
        for word in ("-DISOLINE_OSS_FUZZ=ON", "--target isoline_oss_fuzz", "oss-fuzz.py\" stage", "set -euo pipefail"):
            with self.subTest(word=word):
                self.assertIn(word, text)
        self.assertNotIn("\r", BUILD_SCRIPT.read_bytes().decode("utf-8"))

    def test_the_build_target_builds_every_seed_writer(self):
        cmake = (ROOT / "tests" / "fuzz" / "OssFuzz.cmake").read_text(encoding="utf-8")
        for writer in ossFuzz.SEED_WRITERS.values():
            with self.subTest(tool=writer.command[0]):
                self.assertIn(writer.command[0], cmake)


class Workflow(unittest.TestCase):
    """build.yml's linux-clang-oss-fuzz job, which builds in this mode."""

    def setUp(self):
        workflow = (ROOT / ".github" / "workflows" / "build.yml").read_text(encoding="utf-8")
        self.job = re.search(r"\n  linux-clang-oss-fuzz:\n(.*?)\n\n", workflow, re.DOTALL)[1]

    def test_it_builds_checks_and_runs_what_the_table_says(self):
        # The engine comes first: a wrong one fails before the long build.
        steps = [self.job.index(word) for word in ("oss-fuzz-engine.py", "scripts/oss-fuzz-build.sh", "oss-fuzz.py check",
                                                   "oss-fuzz.py smoke")]
        self.assertEqual(steps, sorted(steps))

    def test_it_links_the_engine_it_built(self):
        self.assertIn("-stdlib=libc++", self.job)
        self.assertEqual(re.findall(r"LIB_FUZZING_ENGINE=(\S+)", self.job), ['"$WORK/libFuzzingEngine.a"'])
        self.assertIn('oss-fuzz-engine.py --output "$LIB_FUZZING_ENGINE"', self.job)

    def test_its_sanitizers_are_known(self):
        named = re.findall(r"- name: (\w+)\n", self.job)
        self.assertTrue(named)
        self.assertLessEqual(set(named), set(ossFuzz.SANITIZERS))

    def test_the_configure_adds_no_flags(self):
        self.assertNotIn("CMAKE_CXX_FLAGS", self.job)
        self.assertNotIn("CMAKE_CXX_FLAGS", BUILD_SCRIPT.read_text(encoding="utf-8"))


if __name__ == "__main__":
    unittest.main()
