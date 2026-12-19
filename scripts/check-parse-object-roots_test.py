#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Self-test of check-parse-object-roots.py: feeds it fixture sources and checks its verdicts.

Usage: python3 -I scripts/check-parse-object-roots_test.py
"""

import importlib.util
import pathlib
import subprocess
import sys
import tempfile
import textwrap
import unittest

SCRIPT = pathlib.Path(__file__).resolve().parent / "check-parse-object-roots.py"


def loadChecker():
    """Loads check-parse-object-roots.py by path: its name is not an importable module name."""
    spec = importlib.util.spec_from_file_location("check_parse_object_roots", SCRIPT)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


checker = loadChecker()

# The roots as Envelope.cpp has them: the declaration, the forwarding overload, and both callers, one of them
# through a lambda and a statement's block.
Roots = textwrap.dedent("""\
    namespace isoline::cache::detail {
    std::expected<ObjectView, ObjectError> parseObject(std::span<std::byte const> bytes, ObjectLimits limits);
    std::expected<ObjectView, ObjectError> parseObject(std::span<std::byte const> bytes, ObjectLimits limits)
    {
        return parseObject(bytes, limits, IdentityDecoder { decode });
    }
    std::expected<VerifiedObject, ObjectError> verifyObject(MacKey const& key, std::vector<std::byte> bytes)
    {
        if (bytes.empty())
        {
            auto view = parseObject(bytes, limits);
        }
        return check().and_then([&](auto) { return parseObject(bytes, limits); });
    }
    }
    std::expected<TrustedChannelObject, ObjectError> acceptFromTrustedChannel(std::vector<std::byte> bytes,
                                                                             ObjectLimits limits) noexcept
    {
        auto view = detail::parseObject(bytes, limits); // parseObject(bytes) in a comment is no call
    }
    """)


class ParseObjectRoots(unittest.TestCase):
    def test_theRootsAreClean(self):
        self.assertEqual(checker.findings("isoline/cache/Envelope.cpp", Roots), [])

    def test_anotherCallerIsAFinding(self):
        source = textwrap.dedent("""\
            std::expected<Module, LoadError> Engine::loadObject(std::span<std::byte const> bytes) const noexcept
            {
                auto const parsed = cache::detail::parseObject(bytes, cache::ObjectLimits {});
            }
            """)
        found = checker.findings("isoline/api/Engine.cpp", source)
        self.assertEqual(len(found), 1)
        self.assertIn("isoline/api/Engine.cpp:3", found[0])
        self.assertIn("loadObject", found[0])

    def test_aRootNamedFunctionInAnotherFileIsAFinding(self):
        # The roots are named by file as well as by function: a wrapper of the same name elsewhere is no root.
        for name in ("verifyObject", "acceptFromTrustedChannel", "parseObject"):
            source = textwrap.dedent(f"""\
                std::expected<Module, LoadError> {name}(std::span<std::byte const> bytes)
                {{
                    auto const parsed = cache::detail::parseObject(bytes, cache::ObjectLimits {{}});
                }}
                """)
            with self.subTest(name=name):
                found = checker.findings("isoline/cli/Wrapper.cpp", source)
                self.assertEqual(len(found), 1)
                self.assertIn(name, found[0])
                self.assertEqual(checker.findings("isoline/cache/Envelope.cpp", source), [])

    def test_aLambdaOutsideTheRootsIsAFinding(self):
        source = textwrap.dedent("""\
            auto load(std::span<std::byte const> bytes) -> std::expected<int, int>
            {
                return run([&](auto x) { return parseObject(bytes, {}); });
            }
            """)
        found = checker.findings("isoline/cli/Load.cpp", source)
        self.assertEqual(len(found), 1)
        self.assertIn("from load", found[0])

    def test_aCallAtNamespaceScopeIsAFinding(self):
        source = "auto const parsed = isoline::cache::detail::parseObject(bytes, limits);\n"
        self.assertEqual(len(checker.findings("isoline/api/Global.cpp", source)), 1)

    def test_proseAndStringsAreNoCalls(self):
        source = textwrap.dedent("""\
            /// Never call parseObject() from here.
            void f()
            {
                auto const text = "parseObject(bytes)";
                /* parseObject(bytes) */
            }
            """)
        self.assertEqual(checker.findings("isoline/api/Doc.cpp", source), [])

    def test_testsAndTheLinkProbeAreExempt(self):
        source = "void f() { parseObject(bytes, limits); }\n"
        self.assertEqual(checker.findings("isoline/cache/Envelope_test.cpp", source), [])
        self.assertEqual(checker.findings("isoline/cache/testing/LinkProbe.cpp", source), [])
        self.assertEqual(len(checker.findings("isoline/cache/testing/Other.cpp", source)), 1)

    def test_theDetailSealSeamHasItsRoots(self):
        source = textwrap.dedent("""\
            VerifiedObject sealObject(MacKey const& key, ObjectContents contents)
            {
                return detail::sealObject(key, std::move(contents), buildIdentity(), ObjectLimits {});
            }
            """)
        self.assertEqual(checker.findings("src/isoline/cache/Envelope.cpp", source), [])
        helper = source.replace("VerifiedObject sealObject(", "VerifiedObject sealObjectWithBuild(")
        self.assertEqual(checker.findings("src/isoline/cache/testing/SealWithBuild.cpp", helper), [])
        found = checker.findings("src/isoline/cli/AotVerb.cpp", source)
        self.assertEqual(len(found), 1)
        self.assertIn("detail::sealObject called from sealObject", found[0])

    def test_thePublicSealIsNoCallOfTheSeam(self):
        source = "void f() { auto const sealed = cache::sealObject(key, std::move(contents)); }\n"
        self.assertEqual(checker.findings("src/isoline/cli/AotVerb.cpp", source), [])

    def test_theDetailVerifySeamHasItsRoot(self):
        source = textwrap.dedent("""\
            std::expected<VerifiedObject, ObjectError> verifyObject(MacKey const& key, std::vector<std::byte> bytes)
            {
                return detail::verifyObject(key, std::move(bytes), limits, detail::IdentityDecoder { decode });
            }
            """)
        self.assertEqual(checker.findings("src/isoline/cache/Envelope.cpp", source), [])
        found = checker.findings("src/isoline/cache/Cache.cpp", source)
        self.assertEqual(len(found), 1)
        self.assertIn("detail::verifyObject", found[0])

    def test_theTrustedChannelHasNamedCallers(self):
        source = textwrap.dedent("""\
            std::expected<api::Module, CodeError> loadAccepted(std::vector<std::byte> bytes) const
            {
                auto const accepted = cache::acceptFromTrustedChannel(std::move(bytes), cache::ObjectLimits {});
            }
            """)
        self.assertEqual(checker.findings("tests/spec/SpecRunner.cpp", source), [])
        self.assertEqual(checker.findings("src/isoline/api/Precompiled_test.cpp", source), [])
        for path in ("src/isoline/cli/RunVerb.cpp", "tests/spec/Other.cpp"):
            with self.subTest(path=path):
                found = checker.findings(path, source)
                self.assertEqual(len(found), 1)
                self.assertIn("acceptFromTrustedChannel called from loadAccepted", found[0])

    def test_theCommandLineExitsWithItsVerdict(self):
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            (root / "cache").mkdir()
            (root / "cache" / "Envelope.cpp").write_text(Roots, encoding="utf-8")
            clean = subprocess.run([sys.executable, "-I", str(SCRIPT), str(root)], capture_output=True, text=True)
            self.assertEqual(clean.returncode, 0, clean.stderr)
            (root / "Engine.cpp").write_text("void g() { parseObject(b, l); }\n", encoding="utf-8")
            dirty = subprocess.run([sys.executable, "-I", str(SCRIPT), str(root)], capture_output=True, text=True)
            self.assertEqual(dirty.returncode, 1)
            self.assertIn("Engine.cpp:1", dirty.stderr)
            (root / "Engine.cpp").unlink()
            other = pathlib.Path(directory) / "tests"
            other.mkdir()
            (other / "Spec.cpp").write_text("void g() { acceptFromTrustedChannel(b, l); }\n", encoding="utf-8")
            both = subprocess.run([sys.executable, "-I", str(SCRIPT), str(root), str(other)], capture_output=True,
                                  text=True)
            self.assertEqual(both.returncode, 1)
            self.assertIn("tests/Spec.cpp:1", both.stderr)
            usage = subprocess.run([sys.executable, "-I", str(SCRIPT)], capture_output=True, text=True)
            self.assertEqual(usage.returncode, 2)


if __name__ == "__main__":
    unittest.main()
