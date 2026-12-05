#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Self-test of check-engine-free.py: feeds it fixture symbol lists, nm's and dumpbin's, and checks its
verdicts.

Usage: python3 -I scripts/check-engine-free_test.py
"""

import importlib.util
import pathlib
import subprocess
import sys
import tempfile
import textwrap
import unittest

SCRIPT = pathlib.Path(__file__).resolve().parent / "check-engine-free.py"


def loadCheckEngineFree():
    """Loads check-engine-free.py by path: its name is not an importable module name."""
    spec = importlib.util.spec_from_file_location("check_engine_free", SCRIPT)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


checkEngineFree = loadCheckEngineFree()

# What nm -C prints for a clean probe: the cache's own symbols, an engine type in a cache template's
# arguments and return type, the allowed probes and layouts, and the C library's harmless functions.
CleanNm = textwrap.dedent("""\
    0000000000401000 T main
    0000000000402000 T isoline::cache::deriveKey(std::array<std::byte, 8ul>, std::variant<isoline::cache::CoreModuleSource, isoline::cache::EmbeddedCoreModuleSource> const&, isoline::cache::BuildIdentity const&, isoline::api::EngineIdentity const&)
    0000000000403000 t void isoline::cache::(anonymous namespace)::encodeEnumerator<isoline::cache::(anonymous namespace)::$_0{}, (isoline::runtime::ExecutionEngine)2>(isoline::api::EngineIdentity const&, isoline::cache::(anonymous namespace)::IdentityWriter&)
    0000000000404000 t std::expected<void, isoline::cache::ObjectError> isoline::cache::(anonymous namespace)::decodeDispatch(isoline::cache::(anonymous namespace)::IdentityReader&, isoline::api::EngineIdentity&)
    0000000000405000 T isoline::execution::HostCpuFeatureProbe::features() const
    0000000000405100 V vtable for isoline::execution::HostPageSizeProbe
    0000000000405200 V typeinfo for isoline::execution::IPageSizeProbe
    0000000000406000 T isoline::runtime::layoutOf(isoline::runtime::LayoutRow, unsigned long, unsigned long)
    0000000000406100 W isoline::compiler::machine::CpuFeatures::with(isoline::compiler::machine::CpuFeature) const
    0000000000406200 W isoline::compiler::CompileLimits::operator==(isoline::compiler::CompileLimits const&) const
    0000000000406300 W isoline::runtime::isWellFormed(isoline::runtime::MemoryLayout const&)
    0000000000407000 T isoline::api::identityOf(isoline::api::IdentityInputs const&)
                     U memcpy@GLIBC_2.14
                     U sysconf@GLIBC_2.2.5
                     U mprotected_helper
    """)


class Verdicts(unittest.TestCase):
    """What the check finds in each fixture."""

    def run_check(self, text, *extra):
        with tempfile.TemporaryDirectory() as directory:
            symbols = pathlib.Path(directory) / "symbols.txt"
            symbols.write_text(text, encoding="utf-8")
            return subprocess.run([sys.executable, "-I", str(SCRIPT), "--symbols", str(symbols), *extra],
                                  capture_output=True, text=True, check=False)

    def test_cleanProbePasses(self):
        result = self.run_check(CleanNm, "--library", "core::base=STATIC_LIBRARY")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("none of the engine's", result.stdout)

    def test_eachForbiddenFunctionIsAFinding(self):
        for function in checkEngineFree.ForbiddenFunctions:
            for spelling in (f"                 U {function}@GLIBC_2.2.5",
                             f"                 U _{function}",
                             f"0000000000401000 T __imp_{function}"):
                with self.subTest(spelling=spelling):
                    result = self.run_check(CleanNm + spelling + "\n")
                    self.assertEqual(result.returncode, 1, result.stdout)
                    self.assertIn(function, result.stderr)

    def test_aSanitizersInterceptorsAreNoFinding(self):
        # ASan defines mprotect, sigaction and signal weakly beside their interceptors; one without its
        # interceptor is still a finding.
        interceptors = "".join(f"0000000000473670 W __interceptor_{function}\n0000000000473680 W {function}\n"
                               for function in ("mprotect", "sigaction", "signal"))
        result = self.run_check(CleanNm + interceptors)
        # Blind to three of the seven functions and nothing else found: ctest's SKIP_RETURN_CODE, not a pass.
        self.assertEqual(result.returncode, checkEngineFree.BlindExitCode, result.stderr)
        self.assertIn("sanitizer's interceptors", result.stdout)
        # What the symbol half does find stays a failure, blind or not.
        result = self.run_check(CleanNm + interceptors + "0000000000408000 T isoline::compiler::X::run()\n")
        self.assertEqual(result.returncode, 1)
        result = self.run_check(CleanNm + interceptors + "                 U VirtualProtect\n")
        self.assertEqual(result.returncode, 1)
        self.assertIn("VirtualProtect", result.stderr)

    def test_operatorsWithSpacesInTheirNamesAreFindings(self):
        for line in ("0000000000408000 T isoline::compiler::X::operator unsigned long() const",
                     "0000000000408000 T isoline::execution::Y::operator new(unsigned long)",
                     "0000000000408000 T isoline::platform::W::operator bool() const",
                     "0000000000408000 T isoline::runtime::V::operator\"\" _x(char const*)"):
            with self.subTest(line=line):
                self.assertEqual(self.run_check(CleanNm + line + "\n").returncode, 1)
        # An allowed owner's conversion operator stays allowed.
        line = "0000000000408000 T isoline::execution::HostCpuFeatureProbe::operator bool() const\n"
        self.assertEqual(self.run_check(CleanNm + line).returncode, 0)

    def test_eachEngineNamespaceIsAFinding(self):
        for namespace in checkEngineFree.ForbiddenNamespaces:
            line = f"0000000000408000 T isoline::{namespace}::Something::run(int)\n"
            with self.subTest(namespace=namespace):
                result = self.run_check(CleanNm + line)
                self.assertEqual(result.returncode, 1, result.stdout)
                self.assertIn(f"isoline::{namespace}::Something::run", result.stderr)

    def test_engineSymbolsBehindAReturnTypeOrAPrefix(self):
        for line in ("0000000000408000 t std::expected<void, int> isoline::compiler::compile(int)",
                     "0000000000408000 V vtable for isoline::execution::CompiledExecutor",
                     "0000000000408000 W isoline::runtime::(anonymous namespace)::helper()",
                     "0000000000408000 B guard variable for isoline::platform::table"):
            with self.subTest(line=line):
                self.assertEqual(self.run_check(CleanNm + line + "\n").returncode, 1)

    def test_anAllowedRowCoversItsNameOnly(self):
        # HostCpuFeatureProbe is allowed; HostCpuFeatureProbeX, sharing its prefix, is not.
        line = "0000000000408000 T isoline::execution::HostCpuFeatureProbeX::features() const\n"
        self.assertEqual(self.run_check(CleanNm + line).returncode, 1)

    def test_aSharedBuildIsRefused(self):
        for kind in checkEngineFree.SharedLibraryTypes:
            with self.subTest(kind=kind):
                result = self.run_check(CleanNm, "--library", "isoline_cache=STATIC_LIBRARY",
                                        "--library", f"core::base={kind}")
                self.assertEqual(result.returncode, 2)
                self.assertIn("core::base", result.stderr)

    def test_noSymbolsIsRefused(self):
        self.assertEqual(self.run_check("").returncode, 2)

    def run_tool(self, script, *extra):
        """Runs the check with a fake symbol tool, a shell script, so that the command line it builds shows."""
        with tempfile.TemporaryDirectory() as directory:
            tool = pathlib.Path(directory) / "fake-tool"
            tool.write_text("#!/bin/sh\n" + script, encoding="utf-8")
            tool.chmod(0o755)
            return subprocess.run([sys.executable, "-I", str(SCRIPT), "--tool", str(tool), *extra, "probe"],
                                  capture_output=True, text=True, check=False)

    @unittest.skipIf(sys.platform == "win32", "the fake tool is a shell script")
    def test_aLinkedPeImageWithNoSymbolsIsSkippedNeverPassed(self):
        with tempfile.TemporaryDirectory() as directory:
            for name, content, expected in (("probe.exe", b"MZ\x90\x00", checkEngineFree.SkipExitCode), ("probe", b"\x7fELF", 2)):
                program = pathlib.Path(directory) / name
                program.write_bytes(content)
                tool = pathlib.Path(directory) / "fake-tool"
                tool.write_text("#!/bin/sh\nexit 0\n", encoding="utf-8")
                tool.chmod(0o755)
                result = subprocess.run([sys.executable, "-I", str(SCRIPT), "--tool", str(tool), str(program)],
                                        capture_output=True, text=True, check=False)
                self.assertEqual(result.returncode, expected, result.stderr)

    @unittest.skipIf(sys.platform == "win32", "the fake tool is a shell script")
    def test_aPeImageSkipsWithEitherToolFormat(self):
        # A linked PE image carries no COFF symbol table, so dumpbin /symbols reads nothing from it either:
        # the run skips for both formats and never reaches the tool. An ELF with no symbols still fails.
        with tempfile.TemporaryDirectory() as directory:
            tool = pathlib.Path(directory) / "fake-tool"
            tool.write_text("#!/bin/sh\nexit 0\n", encoding="utf-8")
            tool.chmod(0o755)
            for name, content, format, expected in (("probe.exe", b"MZ\x90\x00", "dumpbin", checkEngineFree.SkipExitCode),
                                                    ("probe.exe", b"MZ\x90\x00", "nm", checkEngineFree.SkipExitCode),
                                                    ("probe", b"\x7fELF", "dumpbin", 2)):
                program = pathlib.Path(directory) / name
                program.write_bytes(content)
                result = subprocess.run([sys.executable, "-I", str(SCRIPT), "--tool", str(tool), "--format", format,
                                         str(program)], capture_output=True, text=True, check=False)
                self.assertEqual(result.returncode, expected, result.stderr)

    @unittest.skipIf(sys.platform == "win32", "the fake tool is a shell script")
    def test_aFailingToolIsRefused(self):
        result = self.run_tool("echo broken >&2\nexit 1\n")
        self.assertEqual(result.returncode, 2)
        self.assertIn("broken", result.stderr)

    @unittest.skipIf(sys.platform == "win32", "the fake tool is a shell script")
    def test_theToolIsAskedInItsFormatsOwnWords(self):
        # nm is run as `nm -C program`, dumpbin as `dumpbin /symbols program`: the fake answers only those.
        nm = self.run_tool('[ "$1 $2" = "-C probe" ] || exit 1\nprintf "0000000000401000 T main\\n"\n')
        self.assertEqual(nm.returncode, 0, nm.stderr)
        dumpbin = self.run_tool(
            '[ "$1 $2" = "/symbols probe" ] || exit 1\nprintf "008 00000000 SECT3  notype ()    External     | main\\n"\n',
            "--format", "dumpbin")
        self.assertEqual(dumpbin.returncode, 0, dumpbin.stderr)

    def test_dumpbinSymbols(self):
        clean = textwrap.dedent("""\
            008 00000000 SECT3  notype ()    External     | main
            009 00000000 SECT4  notype ()    External     | ?pageSize@HostPageSizeProbe@execution@isoline@@UEBA_KXZ (public: virtual unsigned __int64 __cdecl isoline::execution::HostPageSizeProbe::pageSize(void)const )
            00A 00000000 UNDEF  notype ()    External     | __imp_GetSystemInfo
            """)
        self.assertEqual(self.run_check(clean, "--format", "dumpbin").returncode, 0)
        for line in ("00B 00000000 UNDEF  notype ()    External     | __imp_VirtualProtect\n",
                     "00B 00000000 SECT5  notype ()    External     | ?compile@compiler@isoline@@YAHH@Z (int __cdecl isoline::compiler::compile(int))\n"):
            with self.subTest(line=line):
                self.assertEqual(self.run_check(clean + line, "--format", "dumpbin").returncode, 1)


class OwnName(unittest.TestCase):
    """The name a symbol is declared with."""

    def test_rows(self):
        rows = (
            ("isoline::cache::toHex(isoline::cache::CacheKey const&)", "isoline::cache::toHex"),
            ("void isoline::cache::f<isoline::compiler::X>(int)", "isoline::cache::f"),
            ("vtable for isoline::execution::HostCpuFeatureProbe", "isoline::execution::HostCpuFeatureProbe"),
            ("isoline::cache::(anonymous namespace)::g()::{lambda(auto:1&)#1}::operator()(int) const",
             "isoline::cache::@anonymous::g"),
            ("isoline::compiler::X::operator unsigned long() const", "isoline::compiler::X"),
            ("isoline::execution::Y::operator new(unsigned long)", "isoline::execution::Y"),
            ("isoline::platform::W::operator bool() const", "isoline::platform::W"),
            ("isoline::runtime::V::operator\"\" _x(char const*)", "isoline::runtime::V"),
            ("bool isoline::runtime::V::operator==(isoline::runtime::V const&) const", "isoline::runtime::V"),
            ("public: virtual unsigned __int64 __cdecl isoline::execution::HostPageSizeProbe::pageSize(void)const ",
             "isoline::execution::HostPageSizeProbe::pageSize"),
        )
        for symbol, expected in rows:
            with self.subTest(symbol=symbol):
                self.assertEqual(checkEngineFree.ownName(symbol), expected)


if __name__ == "__main__":
    unittest.main()
