#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Self-test of windows-affected.py: which changed paths and lines affect Windows, each row of its rule tables
matching what it names and nothing a portable change routinely holds, the diff parser, and the exit codes against
a repository of its own."""

import contextlib
import importlib.util
import io
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile
import unittest

SCRIPTS = pathlib.Path(__file__).resolve().parent
SCRIPT = SCRIPTS / "windows-affected.py"


def load():
    spec = importlib.util.spec_from_file_location("windows_affected", SCRIPT)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


wa = load()


def change(path, added=(), removed=(), context=()):
    return wa.FileChange(path, tuple(added), tuple(removed), (*context, *added, *removed))


def ruleNames(changes):
    """The rules that match @p changes: `path <pattern>`, `content <name>`, `workflow` or `broad`."""
    return {reason.split(":")[0] for reason in wa.reasons(changes)}


class PathRulesTest(unittest.TestCase):
    def test_eachPathRow(self):
        rows = {
            "src/isoline/platform/VirtualMemoryWindows.cpp": "path src/*Windows*",
            "src/isoline/cache/windows/KeyCustodyWindows_test.cpp": "path src/*Windows*",
            "tests/faults/FaultProbeWindows.cpp": "path tests/*Windows*",
            "vendor/core-cpp/src/core/fs/windows/Ancestry.cpp": "path vendor/*windows*",
            "src/isoline/execution/CpuidMsvc.cpp": "path src/*Msvc*",
            "scripts/msvc-x64-test-times.txt": "path scripts/msvc-*",
            "cmake/toolchains/windows-msvc-wine-cross.cmake": "path cmake/*windows*",
            "CMakeLists.txt": "path CMakeLists.txt",
            "cmake/IsolinePedantic.cmake": "path cmake/*",
            "CMakePresets.json": "path CMakePresets.json",
            "vendor/core-cpp/src/core/net/EventLoop.cpp": "path vendor/core-cpp/*",
            "src/isoline/c/isoline.h": "path src/isoline/c/*.h",
            "src/isoline/c/isoline_c.map": "path src/isoline/c/isoline_c.map",
            "src/isoline/c/exported-symbols.txt": "path src/isoline/c/exported-symbols.txt",
        }
        for path, name in rows.items():
            with self.subTest(path=path):
                self.assertIn(name, ruleNames([change(path)]))

    def test_portableFilesMatchNoPathRow(self):
        for path in ("src/isoline/interpreter/Interpreter.cpp", "src/isoline/compiler/arm64/Emitter.cpp",
                     "src/isoline/compiler/CMakeLists.txt", "tests/threads/CMakeLists.txt", "docs/ci.md",
                     "scripts/benchmark.py", "src/isoline/c/Error.cpp", "README.md",
                     # About Windows, but no Windows code: the gate's own document and scripts.
                     "docs/windows-gate.md", "scripts/windows-affected.py", "scripts/windows-gate.sh",
                     "scripts/install-msvc-wine.sh"):
            with self.subTest(path=path):
                self.assertEqual(ruleNames([change(path)]), set())

    def test_theWindowsGroupsPathRulesAreAmongThem(self):
        # One truth: a file CI's windows group runs on is one the local gate runs on.
        patterns = {pathRule.pattern for pathRule in wa.PATH_RULES}
        self.assertLessEqual(set(wa.windowsGroupPaths()), patterns)


# One row per content rule: a line it must match, and a portable line beside it that it must not.
CONTENT_ROWS = {
    "windows-macro": ("#if defined(_WIN32)", "#if defined(__linux__)"),
    "msvc-macro": ("#if defined(_MSC_VER) && !defined(__clang__)", "#if defined(__GNUC__)"),
    "msvc-architecture": ("#elif defined(_M_ARM64)", "#elif defined(__aarch64__)"),
    "windows-header": ("#include <windows.h>", "#include <vector>"),
    "windows-defines": ("#define NOMINMAX", "#define ISOLINE_EXPORT"),
    "x86-intrinsics": ("auto const sum = _mm256_add_epi32(a, b);", "auto const sum = add(a, b);"),
    "msvc-keyword": ("__declspec(dllexport) void f();", "[[nodiscard]] int f();"),
    "msvc-pragma": ("#pragma warning(disable : 4324)", "#pragma once"),
    "seh": ("__try { probe(); } __except (filter()) {}", "try { probe(); } catch (...) {}"),
    "msvc-flag": ("    target_compile_options(isoline PRIVATE /W4 /WX)", "    target_compile_options(isoline PRIVATE -Wall)"),
    "windows-toolchain": ("if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL \"MSVC\" OR clang-cl)", "if(APPLE)"),
    "gnu-extension": ("__attribute__((noinline)) void f();", "[[gnu::noinline]] [[msvc::noinline]] void f();"),
    "posix-interface": ("void* page = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, -1, 0);",
                        "void* page = virtualMemory.reserve(size);"),
    "consteval": ("consteval bool everyRowIsNamed()", "constexpr bool everyRowIsNamed()"),
    "alignas": ("struct alignas(64) Granule {", "struct Granule {"),
    "variant-visit": ("return std::visit(Describe{}, error);", "return describe(error);"),
    "deduced-spaceship": ("friend auto operator<=>(Name const&, NameView) = default;",
                          "friend std::strong_ordering operator<=>(Name const&, NameView);"),
    "raw-string-in-macro": ('CHECK(read(R"wat((module $"\\ef"))wat") == expected);',
                            'auto const text = R"wat((module $"\\ef"))wat";'),
    "constant-condition": ("if (sizeof(T) == 1 && offset == 2)", "if constexpr (sizeof(T) == 1)"),
}


class ContentRulesTest(unittest.TestCase):
    def test_eachRuleHasARow(self):
        self.assertEqual(set(CONTENT_ROWS), {contentRule.name for contentRule in wa.CONTENT_RULES})

    def test_eachRowMatchesItsLineAndNotThePortableOne(self):
        for name, (line, portable) in CONTENT_ROWS.items():
            with self.subTest(rule=name, side="added"):
                self.assertIn(f"content {name}", ruleNames([change("src/isoline/x/X.cpp", added=[line])]))
            with self.subTest(rule=name, side="removed"):
                self.assertIn(f"content {name}", ruleNames([change("src/isoline/x/X.cpp", removed=[line])]))
            with self.subTest(rule=name, side="portable"):
                self.assertEqual(ruleNames([change("src/isoline/x/X.cpp", added=[portable])]), set())

    def test_contextLinesAreNotTheChange(self):
        # A hunk next to an #ifdef _WIN32 changes portable code: only added and removed lines count.
        self.assertEqual(ruleNames([change("src/isoline/x/X.cpp", added=["int x = 1;"], context=["#ifdef _WIN32"])]),
                         set())

    def test_onlyCodeAndCMakeFilesAreRead(self):
        line = "#if defined(_WIN32)"
        for path in ("src/isoline/x/X.hpp", "src/isoline/x/X.cppm", "src/isoline/binary/Opcodes.def",
                     "cmake/Probe.cmake.in", "src/isoline/x/CMakeLists.txt", "src/isoline/x/Copy.asm"):
            with self.subTest(path=path):
                self.assertIn("content windows-macro", ruleNames([change(path, added=[line])]))
        for path in ("docs/platform.md", "scripts/windows-affected.py", "README.md"):
            with self.subTest(path=path):
                self.assertNotIn("content windows-macro", ruleNames([change(path, added=[line])]))

    def test_flagPatternsAreNotPathsOrDivisions(self):
        for line in ('add_executable(x "${dir}/Opcodes.def")', "auto const ratio = total /Ofs;",
                     "return a / MDb;", "set(dir /usr/lib)"):
            with self.subTest(line=line):
                self.assertNotIn("content msvc-flag", ruleNames([change("CMakeLists.txt", added=[line])]))


class WorkflowAndBroadTest(unittest.TestCase):
    def test_aWorkflowHunkNamingWindowsIsAffected(self):
        hunk = change(".github/workflows/build.yml", added=["    timeout-minutes: 90"],
                      context=["  windows-msvc-build:", "    runs-on: ${{ matrix.runner }}"])
        self.assertEqual(ruleNames([hunk]), {"workflow"})
        linux = change(".github/workflows/build.yml", added=["    timeout-minutes: 90"],
                       context=["  linux-gcc-build:"])
        self.assertEqual(ruleNames([linux]), set())

    def test_aWorkflowAloneAsksForTheLabelNotTheGate(self):
        # The local gate builds the tree; it runs no workflow. ci:windows runs the Windows jobs of the change.
        hunk = change(".github/workflows/build.yml", added=["    timeout-minutes: 90"], context=["  windows-msvc:"])
        self.assertEqual(wa.verdict([hunk]), (wa.LABEL_ONLY, wa.reasons([hunk])))
        both = [hunk, change("src/isoline/platform/VirtualMemoryWindows.cpp")]
        self.assertEqual(wa.verdict(both)[0], wa.AFFECTED)
        self.assertEqual(wa.verdict([change("src/isoline/x/X.cpp", added=["int x;"])]), (wa.NOT_AFFECTED, []))

    def test_aBroadChangeOfLibraryCodeIsAffected(self):
        lines = [f"int value{index} = {index};" for index in range(wa.BROAD_CHANGE_LINES)]
        self.assertEqual(ruleNames([change("src/isoline/x/X.cpp", added=lines)]), {"broad"})
        # Split across files, added and removed together.
        half = wa.BROAD_CHANGE_LINES // 2
        self.assertEqual(ruleNames([change("src/isoline/x/A.cpp", added=lines[:half]),
                                    change("src/isoline/x/B.hpp", removed=lines[half:])]), {"broad"})
        self.assertEqual(ruleNames([change("src/isoline/x/X.cpp", added=lines[1:])]), set())

    def test_testsAndScriptsDoNotMakeAChangeBroad(self):
        lines = [f"int value{index} = {index};" for index in range(wa.BROAD_CHANGE_LINES * 2)]
        for path in ("src/isoline/x/X_test.cpp", "src/isoline/x/testing/Fake.hpp", "tests/spec/Runner.cpp",
                     "benchmarks/Kernels.cpp", "scripts/x.py", "docs/x.md"):
            with self.subTest(path=path):
                self.assertNotIn("broad", ruleNames([change(path, added=lines)]))


DIFF = """\
diff --git a/src/isoline/platform/VirtualMemory.cpp b/src/isoline/platform/VirtualMemory.cpp
index 1111111..2222222 100644
--- a/src/isoline/platform/VirtualMemory.cpp
+++ b/src/isoline/platform/VirtualMemory.cpp
@@ -10,3 +10,4 @@ namespace
 int a;
-int b;
+#if defined(_WIN32)
+int c;
diff --git a/docs/x.md b/docs/x.md
new file mode 100644
--- /dev/null
+++ b/docs/x.md
@@ -0,0 +1 @@
+--- a heading's rule, not a header
diff --git a/logo.png b/logo.png
Binary files a/logo.png and b/logo.png differ
"""


class ParseTest(unittest.TestCase):
    def test_theDiffsFilesAndLines(self):
        changes = wa.parseDiff(DIFF)
        self.assertEqual([c.path for c in changes], ["src/isoline/platform/VirtualMemory.cpp", "docs/x.md", "logo.png"])
        self.assertEqual(changes[0].added, ("#if defined(_WIN32)", "int c;"))
        self.assertEqual(changes[0].removed, ("int b;",))
        self.assertEqual(changes[0].hunks, ("int a;", "int b;", "#if defined(_WIN32)", "int c;"))
        self.assertEqual(changes[1].added, ("--- a heading's rule, not a header",))
        self.assertEqual(changes[2].added, ())

    def test_theRange(self):
        self.assertEqual(wa.splitRange("origin/master..HEAD"), ("origin/master", "HEAD"))
        self.assertEqual(wa.splitRange("origin/master...HEAD"), ("origin/master", "HEAD"))
        for text in ("HEAD", "..HEAD", "a.."):
            with self.subTest(text=text), self.assertRaises(ValueError):
                wa.splitRange(text)


@unittest.skipUnless(shutil.which("git"), "needs git")
class RepositoryTest(unittest.TestCase):
    """The exit codes against a repository of its own: a portable change, a Windows one, an unreadable range."""

    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.root = pathlib.Path(self.directory.name)
        # The caller's environment (Windows' Python needs SYSTEMROOT), with no user or system git configuration.
        self.environment = dict(os.environ, GIT_CONFIG_NOSYSTEM="1", GIT_CONFIG_GLOBAL=os.devnull,
                                GIT_AUTHOR_NAME="t", GIT_AUTHOR_EMAIL="t@t", GIT_COMMITTER_NAME="t",
                                GIT_COMMITTER_EMAIL="t@t")
        self.git("init", "-q", "-b", "master")
        self.commit("src/X.cpp", "int x;\n")
        self.git("branch", "base")

    def tearDown(self):
        self.directory.cleanup()

    def git(self, *arguments):
        return subprocess.run(["git", *arguments], cwd=self.root, env=self.environment, check=True,
                              capture_output=True, text=True).stdout

    def commit(self, path, text):
        file = self.root / path
        file.parent.mkdir(parents=True, exist_ok=True)
        file.write_text(text, encoding="utf-8")
        self.git("add", path)
        self.git("commit", "-q", "-m", path)

    def run_(self, *arguments):
        return subprocess.run([sys.executable, "-I", str(SCRIPT), *arguments], cwd=self.root, env=self.environment,
                              capture_output=True, text=True)

    def test_exitCodes(self):
        self.commit("src/Y.cpp", "int y;\n")
        ran = self.run_("base..HEAD")
        self.assertEqual(ran.returncode, wa.NOT_AFFECTED, ran.stdout + ran.stderr)
        self.assertIn("not affected", ran.stdout)
        self.commit("src/Z.cpp", "#if defined(_WIN32)\nint z;\n#endif\n")
        ran = self.run_("base...HEAD")
        self.assertEqual(ran.returncode, wa.AFFECTED, ran.stdout + ran.stderr)
        self.assertIn("content windows-macro: src/Z.cpp", ran.stdout)
        ran = self.run_("base..nonexistent")
        self.assertEqual(ran.returncode, wa.UNREADABLE)
        ran = self.run_("HEAD")
        self.assertEqual(ran.returncode, wa.UNREADABLE)

    def test_aWorkflowAloneExitsNotAffectedAndAsksForTheLabel(self):
        self.commit(".github/workflows/build.yml", "jobs:\n  windows-msvc:\n    timeout-minutes: 90\n")
        ran = self.run_("base..HEAD")
        self.assertEqual(ran.returncode, wa.NOT_AFFECTED, ran.stdout + ran.stderr)
        self.assertIn("ci:windows", ran.stdout)


class MainTest(unittest.TestCase):
    def test_usage(self):
        with contextlib.redirect_stderr(io.StringIO()) as stderr:
            self.assertEqual(wa.main(["a..b", "c..d"]), wa.UNREADABLE)
        self.assertIn("windows-affected.py", stderr.getvalue())


if __name__ == "__main__":
    unittest.main()
