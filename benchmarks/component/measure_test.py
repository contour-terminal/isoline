#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Self-test of measure.py's pinned counts (`check`): which cells moved, when a tree is skipped, and what a tree
names as its compiler and build type."""

import importlib.util
import pathlib
import tempfile
import unittest

HERE = pathlib.Path(__file__).resolve().parent
SPEC = importlib.util.spec_from_file_location("measure", HERE / "measure.py")
measure = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(measure)


def baselineOf(cells, tolerance=0.002, compiler="Clang 22"):
    return {"compiler": compiler, "tolerance": tolerance,
            "bar": {"path": "typed", "over": "hand-written", "limit": 0.99}, "instructions": cells}


# (pinned count, measured count, moved): the tolerance is 0.2 % of the pinned count, either way.
MOVES = [
    (1000, 1000, False),
    (1000, 1002, False),
    (1000, 998, False),
    (1000, 1002.5, True),
    (1000, 997.5, True),
    (3668.3, 3584.4, True),
]

# (typed, hand-written, missed): the bar is typed / hand-written at most 0.99.
BARS = [
    (990, 1000, False),
    (989, 1000, False),
    (991, 1000, True),
    (3584.3, 3649.7, False),
    (3668.3, 3649.7, True),
]

# (compiler, build type, valgrind, cross build, skipped): the baseline is Clang 22's, Release, native.
SKIPS = [
    ("Clang 22", "Release", "/usr/bin/valgrind", False, False),
    ("Clang 22", "Release", "/usr/bin/valgrind", True, True),
    ("Clang 21", "Release", "/usr/bin/valgrind", False, True),
    ("GNU 22", "Release", "/usr/bin/valgrind", False, True),
    ("Clang 22", "Debug", "/usr/bin/valgrind", False, True),
    ("Clang 22", "RelWithDebInfo", "/usr/bin/valgrind", False, True),
    ("Clang 22", "", "/usr/bin/valgrind", False, True),
    ("Clang 22", "Release", None, False, True),
]


class MovedCellsTest(unittest.TestCase):
    def testTheToleranceIsRelativeAndTwoSided(self):
        for pinned, count, moved in MOVES:
            with self.subTest(pinned=pinned, count=count):
                baseline = baselineOf({"interpreter": {"render": {"typed": pinned}}})
                found = measure.movedCells(baseline, {"interpreter": {"render": {"typed": count}}})
                self.assertEqual(found, [("interpreter", "render", "typed", pinned, count)] if moved else [])

    def testEveryCellIsCompared(self):
        cells = {"interpreter": {"load": {"typed": 10, "hand-written": 20}, "render": {"typed": 30}},
                 "reference": {"update": {"typed": 40}}}
        measured = {"interpreter": {"load": {"typed": 10, "hand-written": 25}, "render": {"typed": 31}},
                    "reference": {"update": {"typed": 40}}}
        self.assertEqual(measure.movedCells(baselineOf(cells), measured),
                         [("interpreter", "load", "hand-written", 20, 25), ("interpreter", "render", "typed", 30, 31)])


class BarTest(unittest.TestCase):
    def testTypedOverHandWrittenAtMostTheLimit(self):
        for typed, handWritten, missed in BARS:
            with self.subTest(typed=typed, handWritten=handWritten):
                cells = {"interpreter": {"render": {"typed": typed, "hand-written": handWritten}}}
                found = measure.barFindings(baselineOf(cells), cells)
                self.assertEqual([(engine, phase) for engine, phase, _ in found],
                                 [("interpreter", "render")] if missed else [])

    def testOnlyPhasesPinningBothPaths(self):
        cells = {"interpreter": {"load": {"typed": 2000}, "render": {"typed": 1, "hand-written": 1}},
                 "reference": {"update": {"hand-written": 1}}}
        self.assertEqual(measure.barFindings(baselineOf(cells), cells), [("interpreter", "render", 1.0)])


class SkipTest(unittest.TestCase):
    def testOnlyTheBaselinesCompilerInARelease(self):
        for compiler, buildType, valgrind, cross, skipped in SKIPS:
            with self.subTest(compiler=compiler, buildType=buildType, valgrind=valgrind, cross=cross):
                reason = measure.skipReason(baselineOf({}), compiler, buildType, valgrind, cross)
                self.assertEqual(reason is not None, skipped, reason)


class TreeTest(unittest.TestCase):
    def tree(self, compilerFile, cache, cross="FALSE"):
        directory = pathlib.Path(self.enterContext(tempfile.TemporaryDirectory()))
        (directory / "CMakeFiles" / "4.1.2").mkdir(parents=True)
        (directory / "CMakeFiles" / "4.1.2" / "CMakeCXXCompiler.cmake").write_text(compilerFile)
        (directory / "CMakeFiles" / "4.1.2" / "CMakeSystem.cmake").write_text(
            f'set(CMAKE_SYSTEM_NAME "Linux")\nset(CMAKE_CROSSCOMPILING "{cross}")\n')
        (directory / "CMakeCache.txt").write_text(cache)
        return directory

    def testCompilerAndBuildType(self):
        tree = self.tree('set(CMAKE_CXX_COMPILER "/usr/bin/clang++")\nset(CMAKE_CXX_COMPILER_ID "Clang")\n'
                         'set(CMAKE_CXX_COMPILER_VERSION "22.1.3")\n',
                         "CMAKE_AR:FILEPATH=/usr/bin/ar\nCMAKE_BUILD_TYPE:STRING=Release\n")
        self.assertEqual(measure.compilerOf(tree), "Clang 22")
        self.assertEqual(measure.buildTypeOf(tree), "Release")
        self.assertFalse(measure.crossCompiled(tree))

    def testCrossBuild(self):
        tree = self.tree('set(CMAKE_CXX_COMPILER_ID "Clang")\nset(CMAKE_CXX_COMPILER_VERSION "22.1.3")\n',
                         "CMAKE_BUILD_TYPE:STRING=Release\n", cross="TRUE")
        self.assertTrue(measure.crossCompiled(tree))

    def testNoBuildType(self):
        tree = self.tree('set(CMAKE_CXX_COMPILER_ID "GNU")\nset(CMAKE_CXX_COMPILER_VERSION "16.2.1")\n',
                         "CMAKE_BUILD_TYPE:STRING=\n")
        self.assertEqual(measure.compilerOf(tree), "GNU 16")
        self.assertEqual(measure.buildTypeOf(tree), "")

    def testNoCompilerIsRefused(self):
        tree = self.tree("", "")
        with self.assertRaises(measure.Refused):
            measure.compilerOf(tree)


if __name__ == "__main__":
    unittest.main()
