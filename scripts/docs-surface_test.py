#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Tests docs-surface.py and docs-doxygen.py: what the API reference is given to document, and how its pages are
judged. The walk runs on the fixture testdata/module-surface-visitor/ with the Clang --clang names; without it the
cases that walk are skipped.

Usage: python3 -I scripts/docs-surface_test.py [--clang <clang++>] [unittest arguments]
"""

import argparse
import importlib.util
import pathlib
import shutil
import sys
import tempfile
import unittest

HERE = pathlib.Path(__file__).resolve().parent


def load(name, file):
    """The module of the script @p file."""
    spec = importlib.util.spec_from_file_location(name, HERE / file)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


surfaceScript = load("docsSurface", "docs-surface.py")
doxygenScript = load("docsDoxygen", "docs-doxygen.py")
FIXTURE = HERE / "testdata" / "module-surface-visitor"
PAGE = "# Names\n\n<!-- api-names:begin -->\nold\n<!-- api-names:end -->\n"


class Rendering(unittest.TestCase):
    """The pure parts: names, pages, the cfg, the block."""

    def test_doxygen_names(self):
        self.assertEqual(surfaceScript.doxygenName("isoline::api::Engine_Config"), "isoline_1_1api_1_1Engine__Config")
        self.assertEqual(surfaceScript.pageOf("isoline::api::Engine", "class"), "classisoline_1_1api_1_1Engine.html")
        self.assertEqual(surfaceScript.pageOf("isoline::api::load", None), "namespaceisoline_1_1api.html")

    def test_cfg(self):
        cfg = surfaceScript.renderCfg(["a.hpp", "b.hpp"], ["isoline::runtime::Hidden"])
        self.assertIn("INPUT = \\\n    a.hpp \\\n    b.hpp\n", cfg)
        self.assertEqual(doxygenScript.excludedSymbols(cfg), ["isoline::runtime::Hidden"])

    def test_block_replaced(self):
        replaced = surfaceScript.withBlock(PAGE, "api-names", ["new"])
        self.assertIn("<!-- api-names:begin -->\nnew\n<!-- api-names:end -->", replaced)
        with self.assertRaises(ValueError):
            surfaceScript.withBlock("# none\n", "api-names", ["new"])

    def test_build_tree_headers_named_by_variable(self):
        with tempfile.TemporaryDirectory() as scratch:
            root, build = pathlib.Path(scratch) / "src", pathlib.Path(scratch) / "build"
            self.assertEqual(surfaceScript.relative(build / "include/x.hpp", root, build),
                             "$(ISOLINE_DOCS_BUILD_DIR)/include/x.hpp")
            self.assertEqual(surfaceScript.relative(root / "a/x.hpp", root, build), "a/x.hpp")
            self.assertIsNone(surfaceScript.relative(pathlib.Path(scratch) / "other.hpp", root, build))


## The pages every reference must have: a reference of them alone holds.
REQUIRED = {page: "" for page in doxygenScript.REQUIRED_PAGES}


class CApi(unittest.TestCase):
    """The C API's headers in the cfg's INPUT: isoline.h and what it includes of its own directory."""

    def test_headers_followed(self):
        with tempfile.TemporaryDirectory() as scratch:
            root = pathlib.Path(scratch)
            (root / "src/isoline/c").mkdir(parents=True)
            (root / surfaceScript.C_API_HEADER).write_text(
                "#include <isoline/c/a.h>\n#include <wasm.h>\n", encoding="utf-8")
            (root / "src/isoline/c/a.h").write_text("#include <isoline/c/b.h>\n#include <stdint.h>\n",
                                                    encoding="utf-8")
            (root / "src/isoline/c/b.h").write_text("#include <isoline/c/a.h>\n", encoding="utf-8")
            (root / "src/isoline/c/unused.h").write_text("", encoding="utf-8")
            self.assertEqual(surfaceScript.cApiHeaders(root),
                             ["src/isoline/c/a.h", "src/isoline/c/b.h", "src/isoline/c/isoline.h"])

    def test_none_without_c_api(self):
        with tempfile.TemporaryDirectory() as scratch:
            self.assertEqual(surfaceScript.cApiHeaders(pathlib.Path(scratch)), [])


class Judging(unittest.TestCase):
    """docs-doxygen.py's findings on a written reference."""

    def findings(self, pages, cfg="EXCLUDE_SYMBOLS = \\\n    isoline::runtime::Hidden\n", names=""):
        """The findings on a reference of @p pages."""
        with tempfile.TemporaryDirectory() as scratch:
            api = pathlib.Path(scratch)
            for name, text in pages.items():
                (api / name).write_text(text, encoding="utf-8")
            return doxygenScript.findings(api, cfg, names)

    def test_clean(self):
        self.assertEqual(self.findings(dict(REQUIRED)), [])

    def test_linked_page_missing(self):
        names = f"[x]({doxygenScript.API_URL}classisoline_1_1api_1_1Engine.html)"
        self.assertIn("missing", self.findings(dict(REQUIRED), names=names)[0])

    def test_excluded_class_documented(self):
        pages = {**REQUIRED, "structisoline_1_1runtime_1_1Hidden.html": ""}
        self.assertIn("excludes", self.findings(pages)[0])

    def test_config_missing(self):
        self.assertIn("isoline::config", self.findings({"isoline_8h.html": ""})[0])

    def test_c_api_missing(self):
        self.assertEqual(self.findings({"namespaceisoline_1_1config.html": ""}),
                         [f"isoline_8h.html: missing ({doxygenScript.REQUIRED_PAGES['isoline_8h.html']})"])

    def test_text_named(self):
        pages = {**REQUIRED, "x.html": "isoline::text::compileText"}
        self.assertIn("isoline::text", self.findings(pages)[0])


class Walk(unittest.TestCase):
    """The surface of the fixture, from the one walk."""

    clang = None

    def setUp(self):
        if not self.clang:
            self.skipTest("no --clang")
        self.scratch = tempfile.TemporaryDirectory()
        self.root = pathlib.Path(self.scratch.name) / "case"
        shutil.copytree(FIXTURE, self.root)
        (self.root / "website/reference").mkdir(parents=True)
        (self.root / surfaceScript.API_NAMES_PAGE).write_text(PAGE, encoding="utf-8")
        self.written = surfaceScript.outputs(self.root / "surface.json", self.clang, pathlib.Path(self.scratch.name),
                                             self.root, self.root / "build")

    def tearDown(self):
        self.scratch.cleanup()

    def test_reexport_included(self):
        cfg = self.written[surfaceScript.SURFACE_CFG]
        self.assertIn("    isoline/runtime/Thing.hpp", cfg)
        self.assertIn("    isoline/api/Types.hpp", cfg)
        names = self.written[surfaceScript.API_NAMES_PAGE]
        self.assertIn("| `isoline::api::Thing` | [`isoline::runtime::Thing`]"
                      f"({surfaceScript.API_URL}structisoline_1_1runtime_1_1Thing.html) |", names)

    def test_internal_excluded(self):
        excluded = doxygenScript.excludedSymbols(self.written[surfaceScript.SURFACE_CFG])
        self.assertEqual(excluded, ["isoline::runtime::Hidden"])

    def test_own_names(self):
        self.assertIn(f"| `isoline::api::Engine` | [its own]({surfaceScript.API_URL}"
                      "structisoline_1_1api_1_1Engine.html) |", self.written[surfaceScript.API_NAMES_PAGE])

    def test_msvc_declspec_walked(self):
        # The surface of a build configured for MSVC, whose ISOLINE_COLD is __declspec(noinline).
        with (self.root / "isoline/api/Types.hpp").open("a", encoding="utf-8") as header:
            header.write("namespace isoline::api {\n__declspec(noinline) void cold();\n}\n")
        written = surfaceScript.outputs(self.root / "surface.json", self.clang, pathlib.Path(self.scratch.name),
                                        self.root, self.root / "build")
        self.assertIn("| `isoline::api::cold` |", written[surfaceScript.API_NAMES_PAGE])


def main():
    """Runs the cases; --clang enables the walk."""
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--clang")
    arguments, rest = parser.parse_known_args()
    Walk.clang = arguments.clang
    unittest.main(argv=[sys.argv[0], *rest])


if __name__ == "__main__":
    main()
