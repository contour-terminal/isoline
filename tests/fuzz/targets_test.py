#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Lint of tests/fuzz/targets.txt, the fuzz-target table (P15a D1): every harness has a row, the rows of one
target agree on what builds it, every column holds a value it may, the guard-page rows run unsanitized and leave
their faults to Isoline, the M-Contour rows compare one engine pair each, the table agrees with FuzzTools.hpp, and
the workflow's runs are what the table selects. The named errors of scripts/fuzz-tables.py are checked on fixture
tables."""

import importlib.util
import pathlib
import re
import unittest

FUZZ = pathlib.Path(__file__).resolve().parent
ROOT = FUZZ.parent.parent
SCRIPT = ROOT / "scripts" / "fuzz-tables.py"


def loadFuzzTables():
    """Loads fuzz-tables.py by path: its name is not an importable module name."""
    spec = importlib.util.spec_from_file_location("fuzz_tables", SCRIPT)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


fuzzTables = loadFuzzTables()
ROWS = fuzzTables.loadTargets()
KINDS = fuzzTables.loadBuildKinds()
POLICY = fuzzTables.loadPolicy()

# The participant that brings the compiled engine on guard pages, which only the guard-page target runs.
GUARD = "compiled-guard"
# The flags with which libFuzzer leaves the guests' faults to Isoline's handler (spec §7).
GUARD_FLAGS = ("-handle_segv=0", "-handle_bus=0")


def harnessSources():
    """The harnesses: each tests/fuzz/<Name>Fuzzer.cpp that defines a target's entry (FuzzerEntry.hpp's
    thisFuzzer, or ComponentFuzzTargets.hpp's thisTarget)."""
    return sorted(path.name for path in FUZZ.glob("*Fuzzer.cpp")
                  if re.search(r"\b(thisFuzzer|thisTarget)\s*\{", path.read_text(encoding="utf-8")))


def fixture(*rows, header=None):
    """A targets.txt of @p rows, each a dict of the columns that differ from a valid parser row."""
    base = {"row": "load", "target": "isoline_load_fuzzer", "source": "LoadFuzzer.cpp", "main": "entry",
            "depends": "isoline_fuzz", "inputs": "load", "bounds": "-", "kind": "parser", "milestone": "1.0",
            "feature-set": "-", "participants": "-", "lane": "-", "hosts": "x86-64|arm64", "build-kinds": "asan",
            "smoke": "run", "max-len": "262144", "timeout-s": "10", "rss-mb": "2048", "budget-cpu-hours": "48",
            "asan-share": "50", "plateau-edges": "5", "asan-options": "-", "flags": "-", "seeds": "-",
            "dictionary": "-"}
    columns = header or fuzzTables.TARGET_COLUMNS
    lines = ["# a fixture", " ".join(columns)]
    for row in rows:
        values = dict(base, **row)
        lines.append(" ".join(values.get(column, "-") for column in columns))
    return "\n".join(lines) + "\n"


class Harnesses(unittest.TestCase):
    def test_every_harness_has_at_least_one_row(self):
        named = {row["source"] for row in ROWS}
        for source in harnessSources():
            with self.subTest(source=source):
                self.assertIn(source, named, f"{source} defines a fuzz target but no row of targets.txt names it")

    def test_every_row_names_an_existing_source(self):
        for row in ROWS:
            with self.subTest(row=row["row"]):
                self.assertTrue((FUZZ / row["source"]).is_file(), f"no tests/fuzz/{row['source']}")

    def test_every_row_names_existing_inputs_and_seeds(self):
        for row in ROWS:
            with self.subTest(row=row["row"]):
                for name in fuzzTables.regressionNames(row):
                    self.assertTrue((FUZZ / "regressions" / name).is_dir(), f"no tests/fuzz/regressions/{name}")
                for seed in fuzzTables.sourceSeeds(row):
                    self.assertTrue((ROOT / seed).is_dir(), f"no seed directory {seed}")

    def test_every_regression_directory_is_a_rows(self):
        # One no row names is one no campaign starts from, and no finding's regression could go there.
        named = {name for row in ROWS for name in fuzzTables.regressionNames(row)}
        self.assertEqual({path.name for path in (FUZZ / "regressions").iterdir() if path.is_dir()}, named)

    def test_gc_rows_of_a_shared_target_have_regressions_of_their_own(self):
        # differential/ replays without the GC rows' flags (FuzzTargets_test.cpp), so an input there proves nothing.
        rows = [row for row in ROWS if row["feature-set"] == "gc" and row["kind"] == "differential"]
        self.assertTrue(rows)
        for row in rows:
            with self.subTest(row=row["row"]):
                self.assertEqual(fuzzTables.regressionNames(row), ["differential", "differential-gc"])

    def test_rows_sharing_a_target_agree_on_source_and_depends(self):
        first = {}
        for row in ROWS:
            seen = first.setdefault(row["target"], row)
            for column in fuzzTables.TARGET_LEVEL_COLUMNS:
                with self.subTest(row=row["row"], column=column):
                    self.assertEqual(row[column], seen[column],
                                     f"{row['row']} and {seen['row']} build {row['target']} but differ in {column}")

    def test_no_abbreviated_paths(self):
        self.assertFalse((ROOT / "fuzz").exists(), "fuzz targets live in tests/fuzz/, never a top-level fuzz/")
        self.assertFalse((ROOT / "bench").exists(), "benchmarks live in benchmarks/, never bench/")
        for row in ROWS:
            with self.subTest(row=row["row"]):
                name = re.fullmatch(r"([A-Z][A-Za-z0-9]*)Fuzzer\.cpp", row["source"])
                self.assertIsNotNone(name, f"{row['source']} is no <Name>Fuzzer.cpp")
                snake = re.sub(r"(?<!^)(?=[A-Z])", "_", name.group(1)).lower()
                guard = "_guard" if row["bounds"] == "guard-pages" else ""
                self.assertEqual(row["target"], f"isoline_{snake}{guard}_fuzzer",
                                 f"{row['source']} builds isoline_{snake}{guard}_fuzzer, spelled out")
                # tests/differential/regressions holds modules for isoline-differential-replay, no fuzzer inputs.
                for seed in fuzzTables.sourceSeeds(row):
                    self.assertFalse(seed.startswith("tests/differential/regressions"), seed)


class Columns(unittest.TestCase):
    def assertRefused(self, text, *words):
        with self.assertRaises(fuzzTables.TableError) as raised:
            fuzzTables.loadTargets(text=text)
        for word in words:
            self.assertIn(word, str(raised.exception))

    def test_the_fixture_is_valid(self):
        self.assertEqual([row["row"] for row in fuzzTables.loadTargets(text=fixture({}))], ["load"])

    def test_columns_are_known(self):
        for column, value in (("kind", "weird"), ("milestone", "2.0"), ("feature-set", "most"),
                              ("lane", "sideways"), ("build-kinds", "asan|msan"), ("main", "custom"),
                              ("bounds", "fences"), ("hosts", "x86-64|riscv64"), ("smoke", "maybe"),
                              ("participants", "reference,oracle")):
            with self.subTest(column=column):
                self.assertRefused(fixture({column: value}), "line 3", column, value.split("|")[-1].split(",")[-1])

    def test_gc_rows_name_participants_that_run_gc(self):
        gc = {"row": "differential", "target": "isoline_differential_fuzzer", "source": "DifferentialFuzzer.cpp",
              "inputs": "differential", "bounds": "explicit", "kind": "differential", "milestone": "p20a",
              "feature-set": "gc", "participants": "reference,interpreter", "max-len": "8192"}
        self.assertEqual(len(fuzzTables.loadTargets(text=fixture(gc))), 1)
        self.assertRefused(fixture(dict(gc, participants="every")), "line 3", "gc", "every")
        # The compiled engine's explicit, guard-page and typed participants run GC since P20b.
        for participant in ("compiled-explicit", "compiled-guard", "compiled-typed"):
            with self.subTest(participant=participant):
                named = dict(gc, participants=f"reference,{participant}", milestone="p20b")
                self.assertEqual(len(fuzzTables.loadTargets(text=fixture(named))), 1)

    def test_numbers_are_numbers(self):
        for column in ("max-len", "timeout-s", "rss-mb", "budget-cpu-hours", "asan-share", "plateau-edges"):
            with self.subTest(column=column):
                self.assertRefused(fixture({column: "lots"}), "line 3", column, "lots")
        self.assertRefused(fixture({"asan-share": "101"}), "asan-share", "101")

    def test_header_is_the_column_list(self):
        self.assertRefused(fixture({}, header=fuzzTables.TARGET_COLUMNS[:-1]), "header", "seeds")

    def test_rows_are_whole_and_unique(self):
        self.assertRefused(fixture({}) + "short row\n", "line 4", "2 fields")
        self.assertRefused(fixture({}, {}), "line 4", "load", "twice")

    def test_every_table_value_is_valid(self):
        # The real tables load: every value known, every number a number.
        self.assertGreater(len(ROWS), 0)
        self.assertGreater(len(KINDS), 0)


class Rules(unittest.TestCase):
    def test_guard_rows_are_unsanitized(self):
        for row in ROWS:
            if GUARD not in row["participants"].split(",") and row["bounds"] != "guard-pages":
                continue
            with self.subTest(row=row["row"]):
                self.assertEqual(row["bounds"], "guard-pages", "guard-page code runs in the guard-page target alone")
                self.assertEqual(row["build-kinds"], "unsanitized", "spec §7: guard pages run without a sanitizer")
                self.assertIn(row["asan-share"], ("0", "-"))
                for flag in GUARD_FLAGS:
                    self.assertIn(flag, row["flags"].split(","), "libFuzzer must leave the faults to Isoline")

    def test_the_canary_is_never_campaigned(self):
        # The canary crashes on purpose (CanaryCrashFuzzer.cpp): the custody check's, never a smoke run or a gate's.
        canaries = [row for row in ROWS if row["kind"] == "canary"]
        self.assertEqual(len(canaries), 1)
        for row in canaries:
            self.assertEqual((row["milestone"], row["smoke"], row["budget-cpu-hours"]), ("-", "skip", "-"))
            self.assertIn("tests/fuzz/seeds/canary", fuzzTables.sourceSeeds(row))
            self.assertEqual((ROOT / "tests/fuzz/seeds/canary/marker").read_bytes()[:16], b"ISOLINE-CANARY-1")

    def test_m_contour_rows_have_two_participants(self):
        self.assertEqual(POLICY["hour-credit"], "per-pair", "an hour counts toward the one pair its row compares")
        mContour = [row for row in ROWS if row["milestone"] == "m-contour"]
        self.assertEqual(len(mContour), 8, "P15a D1: eight differential rows, four engine pairs in two lanes")
        for row in mContour:
            with self.subTest(row=row["row"]):
                participants = row["participants"].split(",")
                self.assertEqual(len(participants), 2)
                self.assertEqual(participants[0], "reference", "the reference interpreter is the expected side")
                self.assertEqual(row["feature-set"], "m-contour")
                self.assertIn(row["lane"], ("deterministic", "production"))
                self.assertNotEqual(row["budget-cpu-hours"], "-")

    def test_every_engine_pair_has_its_hours(self):
        # Spec §2: at least 100 CPU-hours per engine pair; each pair is one participant against the reference,
        # on one host (the compiled engine's code is its architecture's).
        hours = {}
        for row in ROWS:
            if row["milestone"] == "m-contour":
                pair = (row["participants"], row["hosts"])
                hours[pair] = hours.get(pair, 0) + int(row["budget-cpu-hours"])
        self.assertEqual(len(hours), 4, hours)
        for pair, total in hours.items():
            with self.subTest(pair=pair):
                self.assertGreaterEqual(total, 100)

    def test_p20a_pairs_have_their_hours(self):
        # P20 D17: at least 100 CPU-hours each of the reference against the fast interpreter (its participant runs
        # every dispatch) and against Wasmtime, and 25 of the stress lane, all on GC modules.
        hours = {}
        for row in ROWS:
            if row["milestone"] != "p20a":
                continue
            with self.subTest(row=row["row"]):
                self.assertEqual(row["feature-set"], "gc")
                self.assertEqual(row["smoke"], "skip", "a gate's hours are dispatched, never the smoke run's")
            stress = "-isoline_collector=stress" in row["flags"].split(",")
            pair = "stress" if stress else ("wasmtime" if row["kind"] == "oracle" else row["participants"])
            hours[pair] = hours.get(pair, 0) + int(row["budget-cpu-hours"])
        self.assertEqual(set(hours), {"reference,interpreter", "wasmtime", "stress"}, hours)
        self.assertGreaterEqual(hours["reference,interpreter"], 100)
        self.assertGreaterEqual(hours["wasmtime"], 100)
        self.assertGreaterEqual(hours["stress"], 25)

    def test_p20b_pairs_have_their_hours(self):
        # P20 D17: at least 100 CPU-hours each of the reference against the compiled engine on x86-64 (lanes 1 and
        # 2) and on arm64 (lane 1), plus the stress lane's 25, all on GC modules.
        hours = {}
        for row in ROWS:
            if row["milestone"] != "p20b":
                continue
            with self.subTest(row=row["row"]):
                self.assertEqual(row["feature-set"], "gc")
                self.assertEqual(row["participants"], "reference,compiled-explicit")
                self.assertEqual(row["smoke"], "skip", "a gate's hours are dispatched, never the smoke run's")
            stress = "-isoline_collector=stress" in row["flags"].split(",")
            pair = "stress" if stress else f"{row['hosts']}/{row['lane']}"
            hours[pair] = hours.get(pair, 0) + int(row["budget-cpu-hours"])
        self.assertEqual(set(hours), {"x86-64/-", "arm64/deterministic", "stress"}, hours)
        self.assertGreaterEqual(hours["x86-64/-"], 100)
        self.assertGreaterEqual(hours["arm64/deterministic"], 100)
        self.assertGreaterEqual(hours["stress"], 25)

    def test_selectable_participants_only_on_differential_targets(self):
        for row in ROWS:
            with self.subTest(row=row["row"]):
                differential = row["bounds"] != "-"
                self.assertEqual(row["participants"] != "-", differential,
                                 "participants are a differential target's (bounds explicit or guard-pages)")
                # An oracle target generates its modules too: its feature set says from what.
                self.assertEqual(row["feature-set"] != "-", differential or row["kind"] == "oracle")

    def test_budgeted_rows_have_a_plateau_and_an_asan_share(self):
        for row in ROWS:
            if row["budget-cpu-hours"] == "-":
                continue
            with self.subTest(row=row["row"]):
                self.assertNotEqual(row["milestone"], "-", "a budget is a milestone's")
                self.assertNotEqual(row["plateau-edges"], "-")
                self.assertNotEqual(row["asan-share"], "-")
                if row["asan-share"] != "0":
                    self.assertIn("asan", row["build-kinds"].split("|"), "an ASan share needs an asan build kind")

    def test_rows_agree_with_fuzz_tools(self):
        # FuzzTools.hpp's rows: each entry target's committed inputs, -max_len and -timeout, as its usage says.
        text = (FUZZ / "FuzzTools.hpp").read_text(encoding="utf-8")
        tools = {}
        table = text.split("inline constexpr auto FuzzTools = ", 1)[1].split("});", 1)[0]
        for block in table.split("{ .tool = FuzzTool::")[1:]:
            if ".kind = FuzzToolKind::Fuzzer" not in block:
                continue
            name = re.search(r'\.name = "(\w+)"', block).group(1)
            timeout = re.search(r"\.libFuzzerTimeout = std::chrono::seconds \{ (\d+) \}", block)
            tools[name] = {"inputs": re.search(r'\.inputs = "(\w+)"', block).group(1),
                           "max-len": re.search(r"\.maxLength = (\d+)", block).group(1),
                           "timeout-s": timeout.group(1) if timeout else "10"}
        entries = {row["target"]: row for row in ROWS if row["main"] == "entry"}
        # The guard-page target is the differential target's build with guard pages: the same tool row.
        for target, row in entries.items():
            tool = tools[target.replace("_guard_fuzzer", "_fuzzer")]
            for column in ("inputs", "max-len", "timeout-s"):
                with self.subTest(target=target, column=column):
                    self.assertEqual(row[column], tool[column])
        self.assertEqual(set(tools), {target.replace("_guard_fuzzer", "_fuzzer") for target in entries})

    def test_linked_pairs_run_as_the_differential_target_does(self):
        # The linked target's rows are the differential target's, lane by lane, but for whose inputs they are.
        rows = {row["row"]: row for row in ROWS}
        for lone in ("differential", "differential-production"):
            linked = dict(rows[lone.replace("differential", "differential-linked", 1)])
            with self.subTest(row=linked["row"]):
                self.assertEqual((linked["target"], linked["source"], linked["inputs"]),
                                 ("isoline_differential_linked_fuzzer", "DifferentialLinkedFuzzer.cpp",
                                  "differential_linked"))
                own = ("row", "target", "source", "inputs", "line")
                self.assertEqual({column: value for column, value in linked.items() if column not in own},
                                 {column: value for column, value in rows[lone].items() if column not in own})


class BuildPresets(unittest.TestCase):
    def test_every_target_of_a_kind_is_in_its_build_preset(self):
        presets = fuzzTables.buildPresetTargets()
        for row in ROWS:
            for kind in row["build-kinds"].split("|"):
                preset = KINDS[kind]["preset"]
                with self.subTest(row=row["row"], kind=kind):
                    self.assertIn(row["target"], presets[preset],
                                  f"cmake --build --preset {preset} must build {row['target']}")


class Workflow(unittest.TestCase):
    def runs(self, host, runs="all", trees="all"):
        return [line.split("|") for line in fuzzTables.runLines(ROWS, KINDS, host, runs, trees)]

    def test_smoke_is_every_smoke_row_of_the_host(self):
        for host, alias in (("x86-64", "x86_64"), ("arm64", "aarch64")):
            with self.subTest(host=host):
                expected = [row["row"] for row in ROWS if row["smoke"] == "run" and host in row["hosts"].split("|")]
                self.assertEqual([run[0] for run in self.runs(alias)], expected)

    def test_run_lines_carry_the_row(self):
        runs = {run[0]: run for run in self.runs("x86_64")}
        name, target, inputs, maxLength, lane, asan, tree, flags, seeds = runs["differential-guard"]
        self.assertEqual((target, inputs, maxLength, lane, tree),
                         ("isoline_differential_guard_fuzzer", "differential", "8192", "deterministic", "clang-fuzz"))
        self.assertEqual(flags.split(), ["-timeout=10", *GUARD_FLAGS, "-isoline_participants=every",
                                         "-isoline_lane=deterministic", "-isoline_features=full"])
        self.assertEqual(runs["threads-t1"][5], "malloc_context_size=8")
        self.assertEqual(runs["threads-t1"][7].split(), ["-timeout=30", "-isoline_lane=t1"])
        self.assertEqual(runs["text"][8], "tests/differential/edges")
        self.assertEqual(runs["threads-t2-tsan"][6], "clang-fuzz-tsan")
        self.assertEqual(runs["text"][7].split(), ["-timeout=10", "-dict=tests/fuzz/dictionaries/wasm-text.dict"])

    def test_differential_rows_pass_their_selection(self):
        # A differential row's participants, lane and feature set reach its target as row flags
        # (FuzzRowOptions.hpp); the threads target reads its lane alone, from the flag or ISOLINE_FUZZ_LANE.
        runs = {run[0]: run for run in self.runs("aarch64", runs="compiled-arm64-production,threads-t2")}
        self.assertEqual(runs["compiled-arm64-production"][7].split(),
                         ["-timeout=10", "-isoline_participants=reference,compiled-explicit",
                          "-isoline_lane=production", "-isoline_features=m-contour"])
        self.assertEqual(runs["threads-t2"][7].split(), ["-timeout=30", "-isoline_lane=t2"])
        self.assertEqual(runs["threads-t2"][4], "t2")

    def test_named_runs_and_trees_select(self):
        self.assertEqual([run[0] for run in self.runs("x86_64", runs="load,text")], ["load", "text"])
        self.assertEqual({run[6] for run in self.runs("x86_64", trees="clang-fuzz")}, {"clang-fuzz"})
        with self.assertRaises(fuzzTables.TableError) as raised:
            self.runs("x86_64", runs="nonesuch")
        self.assertIn("nonesuch", str(raised.exception))
        with self.assertRaises(fuzzTables.TableError) as raised:
            self.runs("aarch64", runs="compiled-x86-64-deterministic")
        self.assertIn("x86-64", str(raised.exception))

    def test_workflow_reads_the_table(self):
        workflow = (ROOT / ".github" / "workflows" / "fuzz.yml").read_text(encoding="utf-8")
        self.assertTrue("scripts/fuzz-tables.py runs" in workflow, "fuzz.yml plans its runs from the table")
        self.assertNotRegex(workflow, r"table=\(", "no hand-listed run table in the workflow")


class Dictionaries(unittest.TestCase):
    def test_every_dictionary_is_a_rows_and_every_rows_is_there(self):
        named = {row["dictionary"] for row in ROWS} - {"-"}
        self.assertEqual(named, {path.stem for path in (FUZZ / "dictionaries").glob("*.dict")})

    def test_the_readers_of_a_format_have_its_words(self):
        expected = {"load": "wasm-binary", "compile": "wasm-binary", "component-decode": "wasm-binary",
                    "text": "wasm-text", "component-text": "component-text", "wit-reader": "wit", "wit-generator": "wit"}
        self.assertEqual({row["row"]: row["dictionary"] for row in ROWS if row["dictionary"] != "-"}, expected)


class DebugGuests(unittest.TestCase):
    # libFuzzer cuts a seed to its row's max-len, without a word. This one is cut: it has every container of the
    # library, and other guests stand in for it.
    CUT = {"containers-o0-v4.wasm"}

    def test_seeds_are_not_cut(self):
        for row in ROWS:
            if row["row"] not in ("dwarf", "symbols", "formatter-rules"):
                continue
            seeds = [path for directory in row["seeds"].split("|") for path in (ROOT / directory).iterdir()
                     if path.suffix in ("", ".wasm")]
            self.assertTrue(seeds)
            for seed in seeds:
                if seed.name not in self.CUT:
                    with self.subTest(row=row["row"], seed=seed.name):
                        self.assertLessEqual(seed.stat().st_size, int(row["max-len"]))


class Policy(unittest.TestCase):
    def test_policy_keys_are_known(self):
        self.assertEqual(set(POLICY), set(fuzzTables.POLICY_KEYS))
        with self.assertRaises(fuzzTables.TableError) as raised:
            fuzzTables.loadPolicy(text="hour-credit every-other\n")
        self.assertIn("every-other", str(raised.exception))


if __name__ == "__main__":
    unittest.main()
