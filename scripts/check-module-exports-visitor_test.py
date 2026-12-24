#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Tests walkSurface() of check-module-exports.py, the one walk P18's lint and the docs' tools share (D5 of the
P16 plan), on the fixture testdata/module-surface-visitor/: what it tells a SurfaceVisitor, and its AstIndex.

Usage: python3 -I scripts/check-module-exports-visitor_test.py --clang <clang++> [unittest arguments]
Without --clang it exits 77, CTest's SKIP_RETURN_CODE.
"""

import argparse
import importlib.util
import pathlib
import shutil
import sys
import tempfile
import unittest

HERE = pathlib.Path(__file__).resolve().parent
SPEC = importlib.util.spec_from_file_location("checkModuleExports", HERE / "check-module-exports.py")
lint = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(lint)

FIXTURE = HERE / "testdata" / "module-surface-visitor"
EXIT_SKIP = 77


class Recorder(lint.SurfaceVisitor):
    """Records what the walk tells it."""

    def __init__(self):
        self.declarations = []
        self.internal = []
        self.usingTargets = []

    def onDeclaration(self, node, qualifiedName, header, isDefinition):
        self.declarations.append((qualifiedName, pathlib.Path(header).name if header else None, isDefinition))

    def onInternalDeclaration(self, node, qualifiedName, file):
        self.internal.append(qualifiedName)

    def onUsingTarget(self, usingNode, qualifiedName, target):
        self.usingTargets.append((qualifiedName, target))


class Walk(unittest.TestCase):
    """One walk of the fixture, shared by the cases."""

    clang = None

    @classmethod
    def setUpClass(cls):
        cls.scratch = tempfile.TemporaryDirectory()
        case = pathlib.Path(cls.scratch.name) / "visitor"
        shutil.copytree(FIXTURE, case)
        manifest = lint.readManifest(case / "surface.json")
        cls.recorder = Recorder()
        cls.surface, cls.index = lint.walkSurface(manifest, cls.clang, pathlib.Path(cls.scratch.name),
                                                  lint.DUMP_SIZE_LIMIT_BYTES, cls.recorder)

    @classmethod
    def tearDownClass(cls):
        cls.scratch.cleanup()

    def test_surface_is_the_collected_one(self):
        self.assertEqual(sorted(self.surface.names),
                         ["isoline::api::Engine", "isoline::api::Thing", "isoline::api::use"])

    def test_public_declarations_visited(self):
        self.assertIn(("isoline::api::Engine", "Types.hpp", True), self.recorder.declarations)

    def test_internal_declarations_visited(self):
        self.assertEqual(sorted(set(self.recorder.internal)),
                         ["isoline::runtime::Hidden", "isoline::runtime::Thing", "isoline::runtime::use"])

    def test_using_targets_resolved(self):
        targets = [(name, target.qualifiedName, pathlib.Path(target.file).name)
                   for name, target in self.recorder.usingTargets]
        self.assertIn(("isoline::api::Thing", "isoline::runtime::Thing", "Thing.hpp"), targets)
        # One shadow per declaration of the overload set.
        self.assertEqual([target for target in targets if target[0] == "isoline::api::use"],
                         [("isoline::api::use", "isoline::runtime::use", "Thing.hpp")] * 2)

    def test_redeclaration_chain(self):
        thing = next(target for name, target in self.recorder.usingTargets if name == "isoline::api::Thing")
        chain = self.index.redeclarations(thing.id)
        self.assertEqual(len(chain), 2)
        self.assertTrue(chain[0].hasComment)
        self.assertFalse(chain[0].isDefinition)
        self.assertTrue(chain[1].isDefinition)
        self.assertEqual(self.index.first(chain[1].id).id, chain[0].id)

    def test_unknown_id(self):
        self.assertIsNone(self.index.get("0xnothing"))
        self.assertEqual(self.index.redeclarations("0xnothing"), [])


def main():
    """Runs the cases with the Clang --clang names."""
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--clang")
    arguments, rest = parser.parse_known_args()
    if not arguments.clang:
        print("check-module-exports-visitor_test: no --clang; skipped", file=sys.stderr)
        return EXIT_SKIP
    Walk.clang = arguments.clang
    program = unittest.main(argv=[sys.argv[0], *rest], exit=False)
    return 0 if program.result.wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main())
