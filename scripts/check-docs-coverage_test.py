#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Tests check-docs-coverage.py: one case per rule, each a header of its own walked with the Clang --clang names.

Usage: python3 -I scripts/check-docs-coverage_test.py --clang <clang++> [unittest arguments]
Without --clang it exits 77, CTest's SKIP_RETURN_CODE.
"""

import argparse
import importlib.util
import json
import pathlib
import sys
import tempfile
import unittest

HERE = pathlib.Path(__file__).resolve().parent
SPEC = importlib.util.spec_from_file_location("checkDocsCoverage", HERE / "check-docs-coverage.py")
coverage = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(coverage)
EXIT_SKIP = 77

## The manifest of every case: one public header, isoline/api/Api.hpp, and one internal one it includes.
MANIFEST = {
    "name": "isoline", "source": "module.cppm", "headerSet": ["isoline/api/Api.hpp", "isoline/runtime/Inner.hpp"],
    "headerBaseDirectories": ["."], "namespaces": ["isoline", "isoline::api"],
    "internalNamespaces": ["isoline::runtime"], "imports": [], "foreignNames": [], "includeDirectories": ["."],
    "systemIncludeDirectories": [], "compileDefinitions": [], "cxxStandard": "23",
}


def undocumented(api, inner="namespace isoline::runtime {}\n"):
    """The names check-docs-coverage.py finds undocumented in a set of @p api and the internal @p inner."""
    with tempfile.TemporaryDirectory() as scratch:
        root = pathlib.Path(scratch)
        (root / "isoline/api").mkdir(parents=True)
        (root / "isoline/runtime").mkdir(parents=True)
        (root / "isoline/api/Api.hpp").write_text(
            "#pragma once\n#include <isoline/runtime/Inner.hpp>\n" + api, encoding="utf-8")
        (root / "isoline/runtime/Inner.hpp").write_text("#pragma once\n" + inner, encoding="utf-8")
        (root / "surface.json").write_text(json.dumps(MANIFEST), encoding="utf-8")
        visitor = coverage.CoverageVisitor()
        _, index = coverage.lint.walkSurface(coverage.lint.readManifest(root / "surface.json"), Cases.clang, root,
                                             coverage.lint.DUMP_SIZE_LIMIT_BYTES, visitor)
        return [line.split()[1] if line.startswith("undocumented") else line.split(" (")[0]
                for line in coverage.findings(visitor, index)]


class Cases(unittest.TestCase):
    """One case per rule of the check."""

    clang = None

    def test_documented(self):
        self.assertEqual(undocumented("namespace isoline::api {\n/// F.\nvoid f();\n/// S.\nstruct S {\n"
                                      "    /// x.\n    int x;\n};\n}\n"), [])

    def test_undocumented_function(self):
        self.assertEqual(undocumented("namespace isoline::api {\nvoid f();\n}\n"), ["isoline::api::f"])

    def test_undocumented_member(self):
        self.assertEqual(undocumented("namespace isoline::api {\n/// S.\nstruct S {\n    int x;\n    void m();\n"
                                      "private:\n    int hidden;\n};\n}\n"),
                         ["isoline::api::S::m", "isoline::api::S::x"])

    def test_undocumented_enumerator(self):
        self.assertEqual(undocumented("namespace isoline::api {\n/// E.\nenum class E { A, /** B. */ B };\n}\n"),
                         ["isoline::api::E::A"])
        # Clang hands C the comment of B before it, at B's place: still undocumented.
        self.assertEqual(undocumented("namespace isoline::api {\n/// E.\nenum class E {\n    /// B.\n    B,\n"
                                      "    // plain\n    C,\n};\n}\n"), ["isoline::api::E::C"])

    def test_forward_declaration_satisfied_by_definition(self):
        self.assertEqual(undocumented("namespace isoline::api {\nstruct S;\n/// S.\nstruct S {};\n}\n"), [])

    def test_each_overload_documented(self):
        self.assertEqual(undocumented("namespace isoline::api {\n/// One.\nvoid f(int);\nvoid f(double);\n}\n"),
                         ["isoline::api::f"])

    def test_hidden_friend_needs_comment(self):
        friend = "    friend bool operator==(S const&, S const&) { return true; }\n"
        self.assertEqual(undocumented(f"namespace isoline::api {{\n/// S.\nstruct S {{\n{friend}}};\n}}\n"),
                         ["isoline::api::S::operator=="])

    def test_nested_record_members(self):
        self.assertEqual(undocumented("namespace isoline::api {\n/// S.\nstruct S {\n    /// N.\n    struct N {\n"
                                      "        int y;\n    };\n};\n}\n"), ["isoline::api::S::N::y"])

    def test_defaulted_member_exempt(self):
        self.assertEqual(undocumented("namespace isoline::api {\n/// S.\nstruct S {\n    S() = default;\n"
                                      "    S(S const&) = delete;\n};\n}\n"), [])

    def test_override_exempt(self):
        self.assertEqual(undocumented("namespace isoline::api {\n/// B.\nstruct B {\n    /// m.\n"
                                      "    virtual void m();\n};\n/// D.\nstruct D : B {\n"
                                      "    void m() override;\n};\n}\n"), [])

    def test_using_target_commented(self):
        api = "namespace isoline::api {\nusing runtime::Thing;\n}\n"
        self.assertEqual(undocumented(api, "namespace isoline::runtime {\n/// T.\nstruct Thing {\n    /// v.\n"
                                           "    int v;\n};\n}\n"), [])
        self.assertEqual(undocumented(api, "namespace isoline::runtime {\nstruct Thing {\n    int v;\n};\n}\n"),
                         ["isoline::runtime::Thing", "isoline::runtime::Thing::v"])

    def test_unknown_member_kind_refused(self):
        saved = coverage.MEMBER_KINDS.pop("FieldDecl")
        try:
            self.assertEqual(undocumented("namespace isoline::api {\n/// S.\nstruct S {\n    int x;\n};\n}\n"),
                             ["unknown member kind FieldDecl: isoline::api::S::x"])
        finally:
            coverage.MEMBER_KINDS["FieldDecl"] = saved

    def test_internal_namespace_ignored(self):
        self.assertEqual(undocumented("namespace isoline::api {\n/// F.\nvoid f();\n}\n",
                                      "namespace isoline::runtime {\nstruct Helper { int x; };\n}\n"), [])


def main():
    """Runs the cases with the Clang --clang names."""
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--clang")
    arguments, rest = parser.parse_known_args()
    if not arguments.clang:
        print("check-docs-coverage_test: no --clang; skipped", file=sys.stderr)
        return EXIT_SKIP
    Cases.clang = arguments.clang
    program = unittest.main(argv=[sys.argv[0], *rest], exit=False)
    return 0 if program.result.wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main())
