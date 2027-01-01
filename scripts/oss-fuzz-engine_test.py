#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Self-test of scripts/oss-fuzz-engine.py (docs/fuzzing.md, "OSS-Fuzz"): which of libFuzzer's sources become the
engine, with which flags, that it shares no C++ function with a fuzzer, and that an engine whose trial fails is
refused. The compiler and the binary utilities are stand-ins: no build, no network."""

import contextlib
import importlib.util
import io
import pathlib
import re
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parent.parent
SCRIPT = ROOT / "scripts" / "oss-fuzz-engine.py"
FLAGS = ["-O1", "-fsanitize=address", "-fsanitize=fuzzer-no-link", "-stdlib=libc++"]
# What nm -P lists for libFuzzer's linked objects: its interface, its own C++ functions, and libc++'s, which are weak.
INTERFACE = ["LLVMFuzzerMutate", "__sancov_lowest_stack", "__sanitizer_cov_trace_cmp4", "main"]
SLOW_PATH = "_ZNSt3__16vectorINS_12basic_stringIcEEE24__emplace_back_slow_pathIJRKS2_EEEPS2_DpOT_"
LINKED = "".join(f"{line}\n" for line in (
    "LLVMFuzzerMutate T 10 20", "__sancov_lowest_stack B 0 8", "__sanitizer_cov_trace_cmp4 T 30 8", "main T 0 10",
    "_ZN6fuzzer12FuzzerDriverEPiPPPcPFiPKhmE T 40 80", f"{SLOW_PATH} W c0 40", "_ZTVN6fuzzer7CommandE V 0 8"))
ARCHIVED = "libFuzzingEngine.a[engine.o]:\n" + "".join(f"{name} T 0 8\n" for name in INTERFACE)
PASSED = "#2\tINITED cov: 7 ft: 8 corp: 1/1b\nDone 2000 runs in 0 second(s)\n"


def loadModule():
    spec = importlib.util.spec_from_file_location("oss_fuzz_engine", SCRIPT)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


engine = loadModule()


class Engine(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.scratch = pathlib.Path(directory.name)
        self.sources = self.scratch / "fuzzer"
        (self.sources / "tests").mkdir(parents=True)
        for name in ("FuzzerMain.cpp", "FuzzerLoop.cpp", "FuzzerInterceptors.cpp", "FuzzerLoop.h",
                     "tests/FuzzerUnittest.cpp"):
            (self.sources / name).write_text("", encoding="utf-8")
        self.output = self.scratch / "out" / "libFuzzingEngine.a"
        self.commands = []

    def build(self, flags=None, failing=None, trial=(0, PASSED), archived=ARCHIVED):
        def run(command, seconds):
            self.assertGreater(seconds, 0)
            self.commands.append(command)
            if failing is not None and any(failing in word for word in command):
                return 1, "the tool's output"
            if command[0] == "ar":
                pathlib.Path(command[2]).write_bytes(b"archive")
            if command[0] == "objcopy":
                keep = next(word for word in command if word.startswith("--keep-global-symbols="))
                self.kept = pathlib.Path(keep.partition("=")[2]).read_text(encoding="utf-8").split()
            if command[0] == "nm":
                return 0, archived if command[-1].endswith(".a") else LINKED
            if engine.TRIAL_FLAGS[-1] in command:
                self.corpus = list(pathlib.Path(command[-1]).iterdir())
                return trial
            return 0, ""

        with contextlib.redirect_stdout(io.StringIO()):
            engine.build(self.sources, self.output, "clang++", FLAGS if flags is None else flags,
                         engine.Utilities(archiver="ar", lister="nm", copier="objcopy"), run=run)

    def compiled(self):
        return {pathlib.Path(word).name: command for command in self.commands if "-c" in command
                for word in command if word.endswith(".cpp")}

    def test_the_engine_is_libclang_rt_fuzzers_sources(self):
        self.build()
        # The interceptors are an archive of their own in compiler-rt, and the unit tests none.
        self.assertEqual(set(self.compiled()), {"FuzzerMain.cpp", "FuzzerLoop.cpp"})
        link = next(command for command in self.commands if "-r" in command)
        self.assertEqual({pathlib.Path(word).stem for word in link if pathlib.Path(word).stem.startswith("Fuzzer")},
                         {"FuzzerMain", "FuzzerLoop"})
        self.assertTrue(self.output.is_file())

    def test_the_engine_takes_the_fuzzers_library_and_no_sanitizer(self):
        self.build()
        for name, command in self.compiled().items():
            with self.subTest(source=name):
                self.assertIn("-stdlib=libc++", command)
                self.assertFalse([word for word in command if "sanitize" in word])

    def test_the_engine_keeps_its_copies_of_the_librarys_functions(self):
        self.build()
        # One object without section groups: the linker would take a group's sections from a fuzzer instead.
        link = next(command for command in self.commands if "-r" in command)
        self.assertIn("-Wl,--force-group-allocation", link)
        linked = link[link.index("-o") + 1]
        # Everything but the interface becomes local in it, and it alone is archived.
        self.assertEqual(self.kept, INTERFACE)
        self.assertEqual(next(command for command in self.commands if command[0] == "objcopy")[-1], linked)
        self.assertEqual(next(command for command in self.commands if command[0] == "ar")[3:], [linked])

    def test_an_archive_that_shares_a_function_with_a_fuzzer_is_refused(self):
        for line in (f"{SLOW_PATH} W c0 40", f"{SLOW_PATH} T c0 40", "_ZTVN6fuzzer7CommandE V 0 8", "someHook W 0 8",
                     "_ZGVZN6fuzzer1fEvE1x u 0 8"):
            with self.subTest(symbol=line), self.assertRaises(engine.EngineError) as raised:
                self.build(archived=f"{ARCHIVED}{line}\n")
            self.assertIn(line.split()[0], str(raised.exception))
            self.assertFalse(self.output.exists())

    def test_the_trial_links_the_engine_with_the_fuzzers_flags_and_runs(self):
        self.build()
        link, run = self.commands[-2:]
        self.assertEqual([word for word in link if word in FLAGS], FLAGS)
        self.assertIn(str(self.output), link)
        self.assertEqual(run[1:-1], list(engine.TRIAL_FLAGS))

    def test_the_trial_has_the_engine_list_a_corpus(self):
        # A std::vector<std::string> the engine fills: at the fifth file it copies four names, the last of which a
        # function shared with the fuzzer takes for poisoned.
        self.build()
        self.assertGreaterEqual(len(self.corpus), 5)
        self.assertIn("std::vector<std::string>", engine.TRIAL_SOURCE)

    def test_a_failure_is_named_and_leaves_no_engine(self):
        cases = {"compile": {"failing": "FuzzerLoop.cpp"}, "partial link": {"failing": "--force-group-allocation"},
                 "localize": {"failing": "--keep-global-symbols"}, "archive": {"failing": "libFuzzingEngine.a"},
                 "link": {"failing": "trial.cpp"}, "run": {"trial": (77, "ERROR: AddressSanitizer")},
                 "no coverage": {"trial": (0, "Done 2000 runs in 0 second(s)")}, "no runs": {"trial": (0, "cov: 7")}}
        for name, given in cases.items():
            with self.subTest(case=name), self.assertRaises(engine.EngineError) as raised:
                self.build(**given)
            self.assertTrue(str(raised.exception))
            self.assertFalse(self.output.exists(), name)

    def test_a_directory_without_the_sources_is_named(self):
        self.sources = self.scratch / "nonesuch"
        with self.assertRaises(engine.EngineError) as raised:
            self.build()
        self.assertIn("nonesuch", str(raised.exception))


class Pin(unittest.TestCase):
    def test_the_sources_are_of_the_llvm_the_jobs_install(self):
        lock = engine.fetchTools.readLock(engine.fetchTools.DEFAULT_LOCK)
        workflow = (ROOT / ".github" / "workflows" / "build.yml").read_text(encoding="utf-8")
        major = re.search(r"^  LLVM_VERSION: \"?(\d+)\"?$", workflow, re.MULTILINE)[1]
        version = lock[f"{engine.SOURCES_TOOL}.version"]
        self.assertTrue(engine.fetchTools.versionMatches(version, major), version)
        # Its directory alone of the whole LLVM project, on every host.
        self.assertTrue(lock[f"{engine.SOURCES_TOOL}.members.any"].endswith("/compiler-rt/lib/fuzzer/"))


if __name__ == "__main__":
    unittest.main()
