#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Self-test of make-compile-time-module.py: its entropy, smith's flags, and what it refuses to keep, with a
stand-in for wasm-tools."""

import dataclasses
import hashlib
import importlib.util
import os
import pathlib
import stat
import sys
import tempfile
import textwrap
import unittest

SCRIPT = pathlib.Path(__file__).resolve().parent / "make-compile-time-module.py"


def loadGenerator():
    """Loads make-compile-time-module.py by path: its name is not an importable module name."""
    sys.dont_write_bytecode = True  # leave no __pycache__ in the source tree
    spec = importlib.util.spec_from_file_location("make_compile_time_module", SCRIPT)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


generator = loadGenerator()

# A stand-in for wasm-tools: `smith` writes the first byte of its entropy, repeated as often as the
# environment's STAND_IN_BYTES says; `validate` fails when STAND_IN_INVALID is set.
STAND_IN = textwrap.dedent("""\
    import os, sys
    if sys.argv[1] == "smith":
        first = sys.stdin.buffer.read(1)
        sys.stdout.buffer.write(first * int(os.environ["STAND_IN_BYTES"]))
    elif sys.argv[1] == "validate":
        sys.stdin.buffer.read()
        sys.exit(1 if os.environ.get("STAND_IN_INVALID") else 0)
    """)


def writeStandIn(directory):
    """Writes the stand-in into @p directory as something subprocess can run, and returns its path: a script
    whose shebang names this interpreter on POSIX, and a .cmd that runs it with this interpreter on Windows,
    where a script is not an executable (CreateProcess runs a .cmd itself)."""
    script = directory / "wasm-tools.py"
    script.write_text(f"#!{sys.executable} -I\n" + STAND_IN, encoding="utf-8")
    if os.name == "nt":
        tool = directory / "wasm-tools.cmd"
        tool.write_text(f'@"{sys.executable}" -I "{script}" %*\r\n', encoding="utf-8")
        return tool
    script.chmod(script.stat().st_mode | stat.S_IXUSR)
    return script


class EntropyTest(unittest.TestCase):
    def test_is_the_counter_mode_digest_of_the_seed(self):
        expected = hashlib.sha256(b"isoline-compile-time" + (1).to_bytes(8, "little") + (0).to_bytes(8, "little")).digest()
        self.assertEqual(generator.entropyOf(1, 32), expected)
        self.assertEqual(len(generator.entropyOf(1, 100)), 100)
        self.assertNotEqual(generator.entropyOf(1, 64), generator.entropyOf(2, 64))


class FlagsTest(unittest.TestCase):
    def test_turns_off_every_deferred_feature(self):
        flags = generator.smithFlags()
        for deferred in ("--simd-enabled", "--relaxed-simd-enabled", "--exceptions-enabled", "--tail-call-enabled",
                         "--wide-arithmetic-enabled", "--gc-enabled", "--threads-enabled"):
            self.assertEqual(flags[flags.index(deferred) + 1], "false", deferred)
        self.assertEqual(flags[flags.index("--min-funcs") + 1], "13000")

    def test_the_simd_variant_turns_on_simd_and_relaxed_simd_alone(self):
        scalar = generator.smithFlags(generator.VARIANTS["scalar"])
        simd = generator.smithFlags(generator.VARIANTS["simd"])
        for flag in generator.SIMD_FLAGS:
            self.assertEqual(simd[simd.index(flag) + 1], "true", flag)
            self.assertEqual(scalar[scalar.index(flag) + 1], "false", flag)
        differing = [index for index, (a, b) in enumerate(zip(scalar, simd)) if a != b]
        self.assertEqual([scalar[index - 1] for index in differing], list(generator.SIMD_FLAGS))
        self.assertTrue(generator.validateFeatures(generator.VARIANTS["simd"]).endswith(",simd,relaxed-simd"))
        self.assertNotIn("simd", generator.validateFeatures(generator.VARIANTS["scalar"]))

    def test_every_variant_has_a_seed_and_a_file_of_its_own(self):
        variants = list(generator.VARIANTS.values())
        self.assertEqual(len({variant.seed for variant in variants}), len(variants))
        self.assertEqual(len({variant.out for variant in variants}), len(variants))
        self.assertEqual(len({variant.sha256 for variant in variants}), len(variants))


class GenerateTest(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.root = pathlib.Path(self.directory.name)
        self.tool = writeStandIn(self.root)
        self.out = self.root / "out" / "module.wasm"
        self.saved = dict(os.environ)

    def tearDown(self):
        os.environ.clear()
        os.environ.update(self.saved)
        self.directory.cleanup()

    def test_keeps_the_pinned_module(self):
        os.environ["STAND_IN_BYTES"] = "64"
        for variant in generator.VARIANTS.values():
            module = generator.entropyOf(variant.seed, 1) * 64
            pinned = dataclasses.replace(variant, sha256=hashlib.sha256(module).hexdigest())
            saved = generator.MIN_MODULE_BYTES
            generator.MIN_MODULE_BYTES = 64
            try:
                self.assertEqual(generator.generate(self.tool, self.out, pinned), 64)
            finally:
                generator.MIN_MODULE_BYTES = saved
            self.assertEqual(self.out.read_bytes(), module, variant.name)

    def test_refuses_another_digest_a_small_module_and_an_invalid_one(self):
        os.environ["STAND_IN_BYTES"] = str(generator.MIN_MODULE_BYTES)
        with self.assertRaisesRegex(SystemExit, "re-pin"):
            generator.generate(self.tool, self.out)
        os.environ["STAND_IN_BYTES"] = "10"
        with self.assertRaisesRegex(SystemExit, "fewer than"):
            generator.generate(self.tool, self.out)
        os.environ["STAND_IN_INVALID"] = "1"
        with self.assertRaisesRegex(SystemExit, "does not validate"):
            generator.generate(self.tool, self.out)
        self.assertFalse(self.out.exists())


if __name__ == "__main__":
    unittest.main()
