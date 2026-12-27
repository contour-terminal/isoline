#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Tests check-site-pages.py: what a page of the website and the README may hold, and every rule it refuses with.

Each case builds a small repository in a scratch directory (Scratch) and expects exactly the rules it names.
"""

import importlib.util
import pathlib
import tempfile
import unittest

HERE = pathlib.Path(__file__).resolve().parent
SPEC = importlib.util.spec_from_file_location("checkSitePages", HERE / "check-site-pages.py")
checkSitePages = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(checkSitePages)

## The example every case starts from: a program with one section, its golden output, and a page that shows both.
EXAMPLE = "// --8<-- [start:body]\n    int x = 0;\n// --8<-- [end:body]\n#include <isoline/api/Engine.hpp>\n"
PAGE = '```cpp\n--8<-- "examples/website/a.cpp:body"\n```\n\n```text\n--8<-- "examples/website/a.expected.txt"\n```\n'
MANIFEST = ("examples/website/a.cpp\tdocs-example-a\tsource\n"
            "examples/website/a.expected.txt\tdocs-example-a\texpected\n")
PRESETS = '{"configurePresets": [{"name": "clang-asan"}]}'
CMAKE = 'isoline_option(ISOLINE_TESTING "x" ON)\nset_tests_properties(t PROPERTIES LABELS "unit;docs")\n'


class Scratch:
    """A repository in a scratch directory, with EXAMPLE, PAGE and MANIFEST unless a case replaces them."""

    def __init__(self, files=None, manifest=MANIFEST):
        self.directory = tempfile.TemporaryDirectory()
        self.root = pathlib.Path(self.directory.name)
        tree = {
            "examples/website/a.cpp": EXAMPLE,
            "examples/website/a.expected.txt": "0\n",
            "website/index.md": PAGE,
            "src/isoline/isoline.cppm": "module;\n#include <isoline/api/Engine.hpp>\nexport module isoline;\n",
            "CMakePresets.json": PRESETS,
            "CMakeLists.txt": CMAKE,
            "scripts/site-gate.sh": "commands/build.sh project/CMakeLists.txt\n",
            "scripts/exists.py": "",
        }
        tree.update(files or {})
        for name, text in tree.items():
            path = self.root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(text, encoding="utf-8")
        self.manifest = None
        if manifest is not None:
            self.manifest = self.root / "manifest.txt"
            self.manifest.write_text(manifest, encoding="utf-8")

    def rules(self):
        """The rules of the lint's findings on this repository, in order."""
        repository = checkSitePages.Repository(self.root)
        checkSitePages.readTables(repository)
        if self.manifest is not None:
            repository.tested, repository.lanes = checkSitePages.readManifest(self.manifest)
        return [item.split(": ")[1] for item in checkSitePages.check(repository)]

    def close(self):
        """Removes the scratch directory."""
        self.directory.cleanup()


class Rules(unittest.TestCase):
    """One case per rule (test_every_rule_is_tested holds the list to RULES), and the shapes of block it reads."""

    def rules(self, files=None, manifest=MANIFEST):
        """The rules the lint finds in a scratch repository holding @p files."""
        scratch = Scratch(files, manifest)
        try:
            return scratch.rules()
        finally:
            scratch.close()

    def page(self, extra):
        """PAGE with @p extra after it."""
        return {"website/index.md": PAGE + "\n" + extra}

    def command(self, line):
        """The rules of a command file holding @p line in a section a page shows."""
        files = self.page('```sh\n--8<-- "examples/website/commands/c.sh:c"\n```\n')
        files["examples/website/commands/c.sh"] = f"#!/bin/sh\n# --8<-- [start:c]\n{line}\n# --8<-- [end:c]\n"
        return self.rules(files)

    def test_clean(self):
        self.assertEqual(self.rules(), [])

    def test_every_rule_is_tested(self):
        tested = {name[len("test_"):].replace("_", "-") for name in dir(self) if name.startswith("test_")}
        self.assertEqual(set(checkSitePages.RULES) - tested, set())

    def test_fence_not_included(self):
        self.assertEqual(self.rules(self.page("```cpp\nint y;\n```\n")), ["fence-not-included"])

    def test_empty_block(self):
        self.assertEqual(self.rules(self.page("```cpp\n```\n")), ["fence-not-included"])

    def test_fence_unterminated(self):
        self.assertEqual(self.rules(self.page('```cpp\n--8<-- "examples/website/a.cpp:body"\n')),
                         ["fence-unterminated"])

    def test_fence_language_missing(self):
        self.assertEqual(self.rules(self.page('```\n--8<-- "examples/website/a.cpp:body"\n```\n')),
                         ["fence-language-missing"])

    def test_fence_language_unknown(self):
        self.assertEqual(self.rules(self.page('```c++\n--8<-- "examples/website/a.cpp:body"\n```\n')),
                         ["fence-language-unknown"])

    def test_fence_kind_mismatch(self):
        self.assertEqual(self.rules(self.page('```cpp\n--8<-- "examples/website/a.expected.txt"\n```\n')),
                         ["fence-kind-mismatch"])

    def test_include_untested(self):
        files = self.page('```cpp\n--8<-- "examples/website/b.cpp"\n```\n')
        files["examples/website/b.cpp"] = "int main() {}\n"
        self.assertEqual(self.rules(files), ["include-untested"])

    def test_include_of_missing_file(self):
        self.assertEqual(self.rules(self.page('```cpp\n--8<-- "examples/website/none.cpp"\n```\n')),
                         ["include-untested"])

    def test_without_manifest_untested_is_not_judged(self):
        files = self.page('```cpp\n--8<-- "examples/website/b.cpp"\n```\n')
        files["examples/website/b.cpp"] = "int main() {}\n"
        self.assertEqual(self.rules(files, manifest=None), [])

    def test_section_missing(self):
        renamed = EXAMPLE.replace("[start:body]", "[start:bodies]").replace("[end:body]", "[end:bodies]")
        self.assertEqual(self.rules({"examples/website/a.cpp": renamed}), ["section-missing", "orphan-example"])

    def test_section_empty(self):
        self.assertEqual(self.rules({"examples/website/a.cpp": "// --8<-- [start:body]\n// --8<-- [end:body]\n"}),
                         ["section-empty"])

    def test_section_unterminated(self):
        self.assertEqual(self.rules({"examples/website/a.cpp": "// --8<-- [start:body]\nint x;\n"}),
                         ["section-unterminated"])

    def test_orphan_example(self):
        files = {"examples/website/a.cpp": EXAMPLE + "// --8<-- [start:more]\nint y;\n// --8<-- [end:more]\n"}
        self.assertEqual(self.rules(files), ["orphan-example"])

    def test_non_public_include(self):
        files = {"examples/website/a.cpp": EXAMPLE + "#include <isoline/runtime/testing/Helpers.hpp>\n"}
        self.assertEqual(self.rules(files), ["non-public-include"])

    def test_readme_fence_unpaired(self):
        self.assertEqual(self.rules({"README.md": "# R\n\n```cpp\nint x = 0;\n```\n"}), ["readme-fence-unpaired"])

    def test_readme_pair(self):
        readme = "# R\n\n<!-- example: examples/website/a.cpp#body -->\n```cpp\nint x = 0;\n```\n"
        self.assertEqual(self.rules({"README.md": readme}), [])

    def test_readme_drift(self):
        readme = "# R\n\n<!-- example: examples/website/a.cpp#body -->\n```cpp\nint x = 1;\n```\n"
        self.assertEqual(self.rules({"README.md": readme}), ["readme-drift"])

    def test_readme_pair_of_a_whole_file(self):
        files = {"examples/website/a.expected.txt": "0\n1\n"}
        manifest = MANIFEST + "examples/website/a.expected.txt\tdocs-example-a\texpected\t-\n"
        pair = "# R\n\n<!-- example: examples/website/a.expected.txt -->\n```text\n0\n{}\n```\n"
        self.assertEqual(self.rules({"README.md": pair.format(1), **files}, manifest), [])
        self.assertEqual(self.rules({"README.md": pair.format(2), **files}, manifest), ["readme-drift"])

    def test_doc_source_lane_missing(self):
        workflow = "name: Build\non: push\njobs:\n  docs:\n    runs-on: x\n  linux-gcc:\n    steps: []\n"
        conditional = MANIFEST + "examples/website/a.cpp\tdocs-example-a\tregistered\t{}\n"
        files = {".github/workflows/build.yml": workflow}
        self.assertEqual(self.rules(files, conditional.format("docs")), [])
        self.assertEqual(self.rules(files, conditional.format("no-such-job")), ["doc-source-lane-missing"])
        self.assertEqual(self.rules(files, conditional.format("runs-on")), ["doc-source-lane-missing"])

    def test_manifest_of_three_columns_read(self):
        self.assertEqual(self.rules(manifest=MANIFEST.replace("\tsource\n", "\tsource\t-\n")), [])

    def test_site_document_judged_as_readme(self):
        hook = 'DOCUMENTS = {"reference/guide.md": "docs/guide.md"}\n'
        unpaired = {"website/hooks/isoline.py": hook, "docs/guide.md": "# G\n\n```cpp\nint x = 0;\n```\n"}
        self.assertEqual(self.rules(unpaired), ["readme-fence-unpaired"])
        drifted = {"website/hooks/isoline.py": hook,
                   "docs/guide.md": "<!-- example: examples/website/a.cpp#body -->\n```cpp\nint x = 1;\n```\n"}
        self.assertEqual(self.rules(drifted), ["readme-drift"])
        paired = {"website/hooks/isoline.py": hook,
                  "docs/guide.md": "<!-- example: examples/website/a.cpp#body -->\n```cpp\nint x = 0;\n```\n"}
        self.assertEqual(self.rules(paired), [])

    def test_document_outside_documents_not_judged(self):
        self.assertEqual(self.rules({"docs/other.md": "# O\n\n```cpp\nint x = 0;\n```\n"}), [])

    def test_site_document_generated_block_exempt(self):
        files = {"website/hooks/isoline.py": 'DOCUMENTS = {"reference/guide.md": "docs/guide.md"}\n',
                 "docs/guide.md": "<!-- table:begin -->\n```text\nmade by a program\n```\n<!-- table:end -->\n",
                 "scripts/generated-blocks.txt": "table docs/guide.md owner -\n"}
        self.assertEqual(self.rules(files), [])

    def test_readme_block_in_a_list_item(self):
        readme = "1. Step:\n\n   <!-- example: examples/website/a.cpp#body -->\n   ```cpp\n   int x = 0;\n   ```\n"
        self.assertEqual(self.rules({"README.md": readme}), [])
        self.assertEqual(self.rules({"README.md": readme.replace("x = 0", "x = 1")}), ["readme-drift"])

    def test_readme_sections_joined_by_a_blank_line(self):
        source = EXAMPLE + "// --8<-- [start:two]\n        y();\n// --8<-- [end:two]\n"
        readme = "<!-- example: examples/website/a.cpp#body,two -->\n```cpp\nint x = 0;\n\ny();\n```\n"
        self.assertEqual(self.rules({"README.md": readme, "examples/website/a.cpp": source}), [])

    def test_readme_section_shown_counts(self):
        source = EXAMPLE + "// --8<-- [start:more]\nint y;\n// --8<-- [end:more]\n"
        readme = "<!-- example: examples/website/a.cpp#more -->\n```cpp\nint y;\n```\n"
        self.assertEqual(self.rules({"README.md": readme, "examples/website/a.cpp": source}), [])

    def test_command_clean(self):
        self.assertEqual(self.command("cmake --preset clang-asan -DISOLINE_TESTING=ON -DCMAKE_BUILD_TYPE=Release && "
                                      "python3 scripts/exists.py && ctest -L docs -LE unit"), [])

    def test_command_unknown_preset(self):
        self.assertEqual(self.command("cmake --preset clang-nope"), ["command-unknown-preset"])

    def test_command_unknown_script(self):
        self.assertEqual(self.command("python3 scripts/missing.py"), ["command-unknown-script"])

    def test_command_unknown_option(self):
        self.assertEqual(self.command("cmake -DISOLINE_NOPE=ON ."), ["command-unknown-option"])

    def test_command_core_cpp_option_of_the_install_test(self):
        core = {"tests/cmake/check-install.cmake": "# -DCORE_CPP_COMMENTED=ON\nset(args\n    -DCORE_CPP_INSTALL=ON)\n",
                "vendor/other/CMakeLists.txt": 'option(OTHER_INSTALL "x" OFF)\n'}
        files = self.page('```sh\n--8<-- "examples/website/commands/c.sh:c"\n```\n')
        files.update(core)
        files["examples/website/commands/c.sh"] = "# --8<-- [start:c]\ncmake -DCORE_CPP_INSTALL=ON\n# --8<-- [end:c]\n"
        self.assertEqual(self.rules(files), [])
        for option in ("OTHER_INSTALL", "CORE_CPP_COMMENTED", "CORE_CPP_NOPE"):
            files["examples/website/commands/c.sh"] = f"# --8<-- [start:c]\ncmake -D{option}=ON\n# --8<-- [end:c]\n"
            self.assertEqual(self.rules(files), ["command-unknown-option"], option)

    def test_command_variable_of_a_cmake_script(self):
        files = self.page('```sh\n--8<-- "examples/website/commands/c.sh:c"\n```\n')
        files["cmake/Fetch.cmake"] = "if(NOT TARGET_DIR)\nendif()\n"
        for variable, findings in (("TARGET_DIR", []), ("NOPE_DIR", ["command-unknown-option"])):
            files["examples/website/commands/c.sh"] = ("# --8<-- [start:c]\n"
                                                       f"cmake -D{variable}=x -P cmake/Fetch.cmake\n# --8<-- [end:c]\n")
            self.assertEqual(self.rules(files), findings, variable)

    def test_command_unknown_label(self):
        self.assertEqual(self.command("ctest -L '^nope$'"), ["command-unknown-label"])

    def test_gated_file_unchecked(self):
        self.assertEqual(self.rules({"scripts/site-gate.sh": "commands/build.sh\n"}), ["gated-file-unchecked"])

    def test_nested_admonition_fence(self):
        self.assertEqual(self.rules(self.page("!!! note\n\n    ```cpp\n    int typed;\n    ```\n")),
                         ["fence-not-included"])

    def test_tabbed_fence(self):
        tabbed = '=== "One"\n\n    ```cpp\n    --8<-- "examples/website/a.cpp:body"\n    ```\n'
        self.assertEqual(self.rules(self.page(tabbed)), [])

    def test_tilde_fence(self):
        self.assertEqual(self.rules(self.page("~~~cpp\nint y;\n~~~\n")), ["fence-not-included"])

    def test_indented_fence(self):
        self.assertEqual(self.rules(self.page("    ```cpp\n    int y;\n    ```\n")), ["fence-not-included"])

    def test_generated_block_exempt(self):
        files = self.page("<!-- table:begin -->\n```text\nmade by a program\n```\n<!-- table:end -->\n")
        files["scripts/generated-blocks.txt"] = "table website/index.md owner -\n"
        self.assertEqual(self.rules(files), [])

    def test_unregistered_block_not_exempt(self):
        files = self.page("<!-- table:begin -->\n```text\nmade by a program\n```\n<!-- table:end -->\n")
        self.assertEqual(self.rules(files), ["fence-not-included"])

    def news(self, page=True, nav=True, announcement="# Isoline 1.0\n\nReleased.\n"):
        """The rules of a repository holding the announcement docs/announcements/1.0.md, with or without its news page
        and its nav row."""
        row = "      - Isoline 1.0: news/1.0.md\n" if nav else ""
        files = {"docs/announcements/1.0.md": announcement,
                 "mkdocs.yml": "nav:\n  - News:\n      - news/index.md\n" + row}
        if page:
            files["website/news/1.0.md"] = '--8<-- "docs/announcements/1.0.md"\n'
        return self.rules(files)

    def test_news_unlisted(self):
        self.assertEqual(self.news(page=False, nav=False), ["news-unlisted"])
        self.assertEqual(self.news(page=False), ["news-unlisted"])
        self.assertEqual(self.news(nav=False), ["news-unlisted"])
        self.assertEqual(self.news(), [])

    def test_news_unlisted_names_the_page_and_the_nav_row(self):
        scratch = Scratch({"docs/announcements/1.0.md": "# Isoline 1.0\n", "mkdocs.yml": "nav:\n  - Home: index.md\n"})
        try:
            repository = checkSitePages.Repository(scratch.root)
            checkSitePages.readTables(repository)
            repository.tested, repository.lanes = checkSitePages.readManifest(scratch.manifest)
            [item] = checkSitePages.check(repository)
        finally:
            scratch.close()
        self.assertIn('website/news/1.0.md, holding --8<-- "docs/announcements/1.0.md"', item)
        self.assertIn("news/1.0.md", item.split("mkdocs.yml")[1])

    def test_news_page_including_another_announcement(self):
        files = {"docs/announcements/1.0.md": "# 1.0\n", "docs/announcements/0.9.md": "# 0.9\n",
                 "mkdocs.yml": "nav:\n  - News:\n      - news/1.0.md\n",
                 "website/news/1.0.md": '--8<-- "docs/announcements/0.9.md"\n'}
        self.assertEqual(self.rules(files), ["news-unlisted", "news-unlisted"])

    def test_announcement_judged_as_page(self):
        self.assertEqual(self.news(announcement="# 1.0\n\n```cpp\nint typed;\n```\n"), ["fence-not-included"])

    def documents(self, offSite, documents='{"reference/guide.md": "docs/guide.md"}'):
        """The rules of a repository whose hook has DOCUMENTS @p documents and OFF_SITE @p offSite, beside docs/guide.md
        and docs/notes.md."""
        hook = f"DOCUMENTS = {documents}\nOFF_SITE = {offSite}\n"
        return self.rules({"website/hooks/isoline.py": hook, "docs/guide.md": "# G\n", "docs/notes.md": "# N\n"})

    def test_document_unplaced(self):
        self.assertEqual(self.documents("{}"), ["document-unplaced"])
        self.assertEqual(self.documents('{"docs/notes.md": "for contributors"}'), [])

    def test_document_row_stale(self):
        self.assertEqual(self.documents('{"docs/notes.md": "x", "docs/gone.md": "x"}'), ["document-row-stale"])
        self.assertEqual(self.documents('{"docs/notes.md": "x", "docs/guide.md": "x"}'), ["document-row-stale"])
        self.assertEqual(self.documents('{"docs/notes.md": ""}'), ["document-row-stale"])


class Repository(unittest.TestCase):
    """main() on this repository, without a build tree."""

    def test_this_repository_holds(self):
        self.assertEqual(checkSitePages.main([]), 0)


if __name__ == "__main__":
    unittest.main()
