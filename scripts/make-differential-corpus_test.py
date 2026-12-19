#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Self-test of make-differential-corpus.py: the entropy of a seed, smith's flags for the corpus's features, and
which modules the corpus keeps, with a stand-in for wasm-tools."""

import importlib.util
import os
import pathlib
import stat
import sys
import tempfile
import textwrap
import unittest

SCRIPT = pathlib.Path(__file__).resolve().parent / "make-differential-corpus.py"


def loadGenerator():
    """Loads make-differential-corpus.py by path: its name is not an importable module name."""
    sys.dont_write_bytecode = True  # leave no __pycache__ in the source tree
    spec = importlib.util.spec_from_file_location("make_differential_corpus", SCRIPT)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


generator = loadGenerator()

# A stand-in for wasm-tools: `smith` writes its standard input's first byte and the flags it got as the
# module, `print` writes that byte as a number before the rest and `parse` reads it back (marking the module a
# twin), and `validate` accepts a module whose
# first byte is even, and a twin only when it is a multiple of 4 too, so that a seed whose twin does not validate
# is seen. It records each call's verb and flags.
FAKE_WASM_TOOLS = textwrap.dedent("""\
    #!{python} -I
    import pathlib, sys
    verb, flags = sys.argv[1], sys.argv[2:]
    data = sys.stdin.buffer.read()
    with open(pathlib.Path(__file__).with_name("calls.txt"), "a", encoding="utf-8") as log:
        log.write(verb + " " + " ".join(flags) + "\\n")
    if verb == "smith":
        sys.stdout.buffer.write(data[:1] + " ".join(flags).encode())
        sys.exit(0)
    if verb == "print":
        sys.stdout.buffer.write(str(data[0]).encode() + b" " + data[1:])
        sys.exit(0)
    if verb == "parse":
        first, rest = data.split(b" ", 1)
        sys.stdout.buffer.write(bytes([int(first)]) + rest + b" twin")
        sys.exit(0)
    if verb == "validate":
        twin = data.endswith(b" twin")
        sys.exit(0 if data[0] % (4 if twin else 2) == 0 else 1)
    sys.exit(2)
    """)

# A module as `wasm-tools print` writes it: a function with a local of its own and NaN makers of each kind, one
# without any, and a global whose initializer is no instruction to canonicalize.
PRINTED = textwrap.dedent("""\
    (module
      (type (;0;) (func (param f32 v128) (result i32)))
      (global (;0;) (mut f32) f32.const 0x1p+0 (;=1;))
      (func (;0;) (type 0) (param f32 v128) (result i32)
        (local i32 f64)
        local.get 0
        f32.nearest
        f32.abs
        i32.reinterpret_f32
        local.get 1
        f64x2.floor
        f32x4.pmin
        drop
      )
      (func (;1;) (type 0) (param f32 v128) (result i32)
        i32.const 0
      )
    )
    """)
class EntropyTest(unittest.TestCase):
    def test_aSeedsEntropyIsTheSameEveryTime(self):
        self.assertEqual(generator.entropyOf(7), generator.entropyOf(7))
        self.assertEqual(len(generator.entropyOf(7)), generator.ENTROPY_BYTES)

    def test_seedsHaveTheirOwnEntropy(self):
        self.assertNotEqual(generator.entropyOf(0), generator.entropyOf(1))
        self.assertNotEqual(generator.entropyOf(1)[:32], generator.entropyOf(1)[32:64])

    def test_theEntropyIsPinned(self):
        # Seed N must stay module N on every machine: the derivation is part of the corpus's identity.
        self.assertEqual(generator.entropyOf(0, 8).hex(), __import__("hashlib").sha256(
            generator.ENTROPY_DOMAIN + bytes(16)).digest()[:8].hex())


class FlagsTest(unittest.TestCase):
    def test_everyFeatureOfTheCorpusHasARow(self):
        lock = generator.loadFetchTools().readLock(generator.LOCK)
        flags = generator.smithFlags(lock["differential.features"])
        self.assertIn("--gc-enabled", flags)
        self.assertEqual(flags[flags.index("--gc-enabled") + 1], "false")
        self.assertEqual(flags[flags.index("--wide-arithmetic-enabled") + 1], "true")
        self.assertEqual(flags.count("--threads-enabled"), 1)
        self.assertEqual(flags[flags.index("--threads-enabled") + 1], "false")
        self.assertEqual(flags[-len(generator.COMMON_FLAGS):], generator.COMMON_FLAGS)

    def test_aFeatureWithoutARowIsRefused(self):
        with self.assertRaises(SystemExit) as raised:
            generator.smithFlags("wasm3,stack-switching")
        self.assertIn("stack-switching", str(raised.exception))

    def test_memoriesStayWithinTheHarnessLimit(self):
        flags = generator.smithFlags("wasm3")
        self.assertEqual(flags[flags.index("--max-memory32-bytes") + 1], str(64 << 20))
        self.assertEqual(flags[flags.index("--max-memory64-bytes") + 1], str(64 << 20))
        self.assertEqual(flags[flags.index("--export-everything") + 1], "true")


class GenerateTest(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory(prefix="isoline-corpus-test-")
        self.root = pathlib.Path(self.directory.name)
        self.tool = self.root / "wasm-tools"
        self.tool.write_text(FAKE_WASM_TOOLS.format(python=sys.executable), encoding="utf-8")
        self.tool.chmod(self.tool.stat().st_mode | stat.S_IXUSR)

    def tearDown(self):
        self.directory.cleanup()

    def test_theValidModulesAreKeptByTheirSeedWithTheirTwins(self):
        # A seed is kept only when the module and its canonical twin both validate.
        out = self.root / "corpus"
        seeds = range(0, 40)
        kept = generator.generateCorpus(self.tool, seeds, "wasm3", out, jobs=4)
        keptSeeds = [seed for seed in seeds if generator.entropyOf(seed)[0] % 4 == 0]
        self.assertTrue(any(generator.entropyOf(seed)[0] % 4 == 2 for seed in seeds))
        self.assertEqual(kept, len(keptSeeds))
        self.assertEqual({path.name for path in out.iterdir()},
                         {f"{seed}{suffix}" for seed in keptSeeds for suffix in (".wasm", generator.TWIN_SUFFIX)})
        for seed in keptSeeds:
            module = (out / f"{seed}.wasm").read_bytes()
            self.assertEqual(module[:1], generator.entropyOf(seed)[:1])
            self.assertIn(f"--min-funcs {generator.MIN_FUNCS} --max-instructions {generator.MAX_INSTRUCTIONS}".encode(), module)
            self.assertIn(b"--canonicalize-nans false", module)
            # The twin is the module's own text, canonicalized (with no NaN maker in it, unchanged).
            self.assertEqual((out / f"{seed}{generator.TWIN_SUFFIX}").read_bytes(), module + b"\n twin")

    def test_eachModuleIsValidatedWithTheCut(self):
        generator.generateCorpus(self.tool, range(3), "wasm3,-gc", self.root / "corpus", jobs=1)
        calls = (self.root / "calls.txt").read_text(encoding="utf-8").splitlines()
        self.assertEqual(sum(call.startswith("smith ") for call in calls), 3)
        validated = sum(call == "validate --features wasm3,-gc -" for call in calls)
        twins = sum(call.startswith("parse ") for call in calls)
        self.assertEqual(validated, 3 + twins)

    def test_aFailingSmithFailsTheRun(self):
        self.tool.write_text(f"#!{sys.executable} -I\nimport sys\nsys.exit(3)\n", encoding="utf-8")
        with self.assertRaises(SystemExit):
            generator.generateCorpus(self.tool, range(1), "wasm3", self.root / "corpus", jobs=1)


class CanonicalTwinTest(unittest.TestCase):
    def setUp(self):
        self.twin = generator.canonicalTwinText(PRINTED).splitlines()
        self.stripped = [line.strip() for line in self.twin]

    def test_eachNanMakerIsFollowedByItsCanonicalization(self):
        nearest = self.stripped.index("f32.nearest")
        self.assertEqual(self.stripped[nearest + 1:nearest + 7], generator.canonicalizationOf("f32"))
        floor = self.stripped.index("f64x2.floor")
        self.assertEqual(self.stripped[floor + 1:floor + 7], generator.canonicalizationOf("f64x2"))
        self.assertEqual(generator.canonicalizationOf("f32"), [
            "local.tee $isoline_nan_f32", "f32.const nan", "local.get $isoline_nan_f32",
            "local.get $isoline_nan_f32", "f32.eq", "select"])
        self.assertEqual(generator.canonicalizationOf("f64x2")[1], "v128.const f64x2 nan nan")
        self.assertEqual(generator.canonicalizationOf("f32x4")[-2:], ["f32x4.eq", "v128.bitselect"])

    def test_onlyNanMakersAreCanonicalized(self):
        # abs, pmin, reinterpret, locals, constants and the global's initializer keep their bits: removing the
        # canonicalizations and the locals they use gives the module back.
        canonicalizations = sum(line == "f32.const nan" or line.startswith("v128.const ") for line in self.stripped)
        self.assertEqual(canonicalizations, 2)
        restored = []
        skip = 0
        for line in self.twin:
            if skip:
                skip -= 1
                continue
            if line.strip().startswith("local.tee $isoline_nan_"):
                skip = 5
                continue
            if "$isoline_nan_" in line:
                continue
            restored.append(line)
        self.assertEqual("\n".join(restored) + "\n", PRINTED)

    def test_theLocalsFollowTheFunctionsOwn(self):
        # After the function's own locals, so that their indices stay; only in a function that uses them.
        own = self.stripped.index("(local i32 f64)")
        self.assertEqual(self.stripped[own + 1], "(local $isoline_nan_f32 f32) (local $isoline_nan_v128 v128)")
        self.assertEqual(sum("$isoline_nan_" in line and line.startswith("(local") for line in self.stripped), 1)

    def test_everyNanMakerHasACanonicalization(self):
        for kind, instructions in generator.NAN_MAKERS.items():
            self.assertIn(kind, generator.CANONICALIZATIONS)
            for instruction in instructions:
                self.assertEqual(generator.NAN_MAKER_KINDS[instruction], kind)
        for kept in ("f32.abs", "f32.neg", "f32.copysign", "f32x4.pmin", "f64x2.pmax", "f32.load",
                     "f32.convert_i32_s"):
            self.assertNotIn(kept, generator.NAN_MAKER_KINDS)


if __name__ == "__main__":
    if os.name == "nt":
        print("make-differential-corpus selftest: the stand-in for wasm-tools is a POSIX script; skipped")
        sys.exit(0)
    unittest.main()
