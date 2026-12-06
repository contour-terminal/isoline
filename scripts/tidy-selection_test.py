#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Self-test of tidy-selection.py: a change selects the units that compile it, through every include level."""

import importlib.util
import pathlib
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

    def test_aSystemIncludeOfTheSameTailIsNotAFirstPartyFile(self):
        graph = tidySelection.includeGraph(FILES)
        self.assertEqual(graph["src/isoline/b/Other.cpp"], [])
        self.assertEqual(graph["src/isoline/a/User.cpp"], ["src/isoline/a/Mid.hpp"])


if __name__ == "__main__":
    unittest.main()
