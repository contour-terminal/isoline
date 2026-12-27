#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Self-test of tidy-selection.py: a change selects the units that compile it, through every include level."""

import contextlib
import importlib.util
import io
import json
import pathlib
import tempfile
import unittest

SCRIPTS = pathlib.Path(__file__).resolve().parent
SCRIPT = SCRIPTS / "tidy-selection.py"


def loadTidySelection():
    """Loads tidy-selection.py by path: its name is not an importable module name."""
    spec = importlib.util.spec_from_file_location("tidy_selection", SCRIPT)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


tidySelection = loadTidySelection()
SOURCE = pathlib.Path("/src")

FILES = {
    "src/isoline/a/Base.hpp": "#pragma once\n",
    "src/isoline/a/Mid.hpp": '#include <isoline/a/Base.hpp>\n',
    "src/isoline/a/User.cpp": '#include "Mid.hpp"\n',
    "src/isoline/b/Other.cpp": "#include <vector>\n",
    "tests/a/UserTest.cpp": "  #  include <isoline/a/Mid.hpp>\n",
}
ENTRIES = [
    {"directory": "/src/out", "file": "/src/src/isoline/a/User.cpp", "output": "src/isoline/a/User.cpp.o"},
    {"directory": "/src/out", "file": "../src/isoline/b/Other.cpp", "output": "src/isoline/b/Other.cpp.o"},
    {"directory": "/src/out", "file": "/src/tests/a/UserTest.cpp", "output": "/src/out/tests/a/UserTest.cpp.o"},
    {"directory": "/src/out", "file": "/src/out/_deps/catch2/catch.cpp", "output": "_deps/catch.cpp.o"},
]
MODULE_ENTRIES = [
    {"directory": "/src/out", "file": "/src/src/isoline/isoline.cppm", "command": "clang++ -c isoline.cppm",
     "output": "src/isoline/isoline.cppm.o"},
    {"directory": "/src/out", "file": "/src/tests/modules/Import.cpp",
     "command": "clang++ @tests/modules/Import.cpp.o.modmap -c Import.cpp", "output": "tests/modules/Import.cpp.o"},
    {"directory": "/src/out", "file": "/src/tests/modules/Args.cpp",
     "arguments": ["clang++", "@tests/modules/Args.cpp.o.modmap", "-c", "Args.cpp"],
     "output": "tests/modules/Args.cpp.o"},
    {"directory": "/src/out", "file": "/src/src/isoline/a/User.cpp", "command": "clang++ -c User.cpp",
     "output": "src/isoline/a/User.cpp.o"},
    {"directory": "/src/out", "file": "/src/out/_deps/fmt/fmt.cppm", "command": "clang++ -c fmt.cppm",
     "output": "_deps/fmt.cppm.o"},
]
WINDOWS_SOURCE = "D:\\a\\isoline"
WINDOWS_ENTRIES = [
    {"directory": "D:/a/isoline/out", "file": "D:\\a\\isoline\\src\\isoline\\b\\Other.cpp",
     "output": "src\\isoline\\b\\Other.cpp.obj"},
]


class TidySelectionTest(unittest.TestCase):
    def test_aChangedSourceSelectsItself(self):
        self.assertEqual(tidySelection.selection({"src/isoline/b/Other.cpp"}, FILES, ENTRIES, SOURCE),
                         ["src/isoline/b/Other.cpp.o"])

    def test_aChangedHeaderSelectsEveryUnitIncludingItTransitively(self):
        self.assertEqual(tidySelection.selection({"src/isoline/a/Base.hpp"}, FILES, ENTRIES, SOURCE),
                         ["src/isoline/a/User.cpp.o", "tests/a/UserTest.cpp.o"])

    def test_aChangeOutsideTheSourcesSelectsNothing(self):
        self.assertEqual(tidySelection.selection({"docs/ci.md", "scripts/x.py"}, FILES, ENTRIES, SOURCE), [])

    def test_theCheckSetOrTheFlagsSelectEverything(self):
        for path in (".clang-tidy", "CMakePresets.json", "cmake/IsolinePedantic.cmake"):
            with self.subTest(path=path):
                self.assertEqual(tidySelection.selection({path}, FILES, ENTRIES, SOURCE), "ALL")

    def test_windowsPathsSelectAsPosixOnes(self):
        self.assertEqual(tidySelection.selection({"src/isoline/b/Other.cpp"}, FILES, WINDOWS_ENTRIES, WINDOWS_SOURCE),
                         ["src/isoline/b/Other.cpp.obj"])

    def test_modulesSelectTheInterfaceUnitsAndTheImporters(self):
        self.assertEqual(tidySelection.moduleUnits(MODULE_ENTRIES, SOURCE),
                         ["src/isoline/isoline.cppm.o", "tests/modules/Args.cpp.o", "tests/modules/Import.cpp.o"])

    def test_thePlanCountsTheUnitsAChangeSelects(self):
        for changed, units in (({"src/isoline/a/Base.hpp"}, 2), ({"src/isoline/b/Other.cpp"}, 1), ({"docs/ci.md"}, 0),
                               ({"docs/ci.md", ".clang-tidy"}, None)):
            with self.subTest(changed=changed):
                self.assertEqual(tidySelection.affectedUnits(changed, FILES), units)

    def test_theShardsPartitionTheUnits(self):
        # Every unit is in exactly one shard for any number of them, their costs are even and the tests spread.
        units = {f"o/{index}.o": f"src/{index}{'_test' if index % 3 == 0 else ''}.cpp" for index in range(300)}
        sizes = {source: (index * 7919) % 400_000 for index, source in enumerate(units.values()) if index % 50}
        for shards in (1, 2, 6, 7, 400):
            with self.subTest(shards=shards):
                parts = tidySelection.partition(units, sizes, shards)
                self.assertEqual(len(parts), shards)
                self.assertEqual(sorted(output for part in parts for output in part), sorted(units))
                self.assertEqual(parts, tidySelection.partition(dict(reversed(units.items())), sizes, shards))
        parts = tidySelection.partition(units, sizes, 6)
        costs = [sum(tidySelection.UNIT_BASE_BYTES + sizes.get(units[output], 0) for output in part) for part in parts]
        self.assertLess(max(costs), 1.05 * min(costs))
        tests = [sum(units[output].endswith("_test.cpp") for output in part) for part in parts]
        self.assertLessEqual(max(tests) - min(tests), 6)

    def test_theBuiltUnitsAreWhatTheBuildBuilds(self):
        built = ["CMakeCache.txt", "src/isoline/a/User.cpp.o", "tests/a/UserTest.cpp.o", "_deps/catch.cpp.o",
                 "_deps/asm.S.o"]
        # b/Other.cpp's object is in no target of the build's (a case that must not compile), so no shard takes it.
        self.assertEqual(tidySelection.builtUnits(ENTRIES, SOURCE, built),
                         {"src/isoline/a/User.cpp.o": "src/isoline/a/User.cpp",
                          "tests/a/UserTest.cpp.o": "tests/a/UserTest.cpp"})
        self.assertEqual(list(tidySelection.builtUnits(ENTRIES, SOURCE, built, {"tests/a/UserTest.cpp.o"})),
                         ["tests/a/UserTest.cpp.o"])
        with self.assertRaisesRegex(ValueError, "1 objects of the build are in no compile command: src/lost.cpp.o"):
            tidySelection.builtUnits(ENTRIES, SOURCE, [*built, "src/lost.cpp.o"])

    def test_theCommandPrintsEachShardsShare(self):
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory).resolve()
            build = root / "out"
            names = [f"src/{index}.cpp" for index in range(9)]
            (root / "src").mkdir()
            for name in names:
                (root / name).write_text('#include "Shared.hpp"\n')
            (root / "src" / "Shared.hpp").write_text("#pragma once\n")
            build.mkdir()
            (build / "compile_commands.json").write_text(json.dumps(
                [{"directory": build.as_posix(), "file": (root / name).as_posix(), "output": f"{name}.o"}
                 for name in [*names, "src/refused.cpp"]]))
            (build / "built.txt").write_text("".join(f"{name}.o\n" for name in names))

            def run(*arguments):
                output = io.StringIO()
                with contextlib.redirect_stdout(output), contextlib.redirect_stderr(io.StringIO()):
                    self.assertEqual(tidySelection.main(["--compile-commands", str(build / "compile_commands.json"),
                                                         "--source-dir", str(root), *arguments]), 0)
                return output.getvalue().split()

            (build / "changed.txt").write_text("CMakePresets.json\n")
            (build / "header.txt").write_text("src/Shared.hpp\n")
            (build / "one.txt").write_text("src/3.cpp\n")
            changed = lambda name: ("--changed", str(build / name))
            for scope, expected in ((("--all",), names), (changed("changed.txt"), names),
                                    (changed("header.txt"), names), (changed("one.txt"), ["src/3.cpp"])):
                with self.subTest(scope=scope):
                    shares = [run(*scope, "--built", str(build / "built.txt"), "--shard", str(shard), "--shards", "4")
                              for shard in range(1, 5)]
                    self.assertEqual(sorted(output for share in shares for output in share),
                                     [f"{name}.o" for name in expected])
            for refused in (("--all",), ("--all", "--shard", "1", "--shards", "2"),
                            ("--all", "--built", "x", "--shard", "3", "--shards", "2")):
                with self.subTest(refused=refused), self.assertRaises(SystemExit):
                    run(*refused)

    def test_aSystemIncludeOfTheSameTailIsNotAFirstPartyFile(self):
        graph = tidySelection.includeGraph(FILES)
        self.assertEqual(graph["src/isoline/b/Other.cpp"], [])
        self.assertEqual(graph["src/isoline/a/User.cpp"], ["src/isoline/a/Mid.hpp"])


if __name__ == "__main__":
    unittest.main()
