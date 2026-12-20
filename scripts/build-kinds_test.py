#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Lint of scripts/build-kinds.txt (P15a D2): each build kind a fuzz row runs in names a preset that exists, caps
its processes as the capped tests do (cmake/IsolineCappedTest.cmake), the unsanitized cap leaves room for two
Wasmtime-parity reservations, and a sanitized kind caps resident memory, never the address space its shadow
memory reserves. The named errors of scripts/fuzz-tables.py are checked on fixture tables."""

import importlib.util
import json
import pathlib
import re
import unittest

SCRIPTS = pathlib.Path(__file__).resolve().parent
ROOT = SCRIPTS.parent
SCRIPT = SCRIPTS / "fuzz-tables.py"


def loadFuzzTables():
    """Loads fuzz-tables.py by path: its name is not an importable module name."""
    spec = importlib.util.spec_from_file_location("fuzz_tables", SCRIPT)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


fuzzTables = loadFuzzTables()
KINDS = fuzzTables.loadBuildKinds()

GIB = 1 << 30
MIB = 1 << 20
# P7: a Wasmtime-parity memory reserves 4 GiB and a 32 MiB guard; a run holds two side by side (the participant
# and its exact peer).
PARITY_RESERVATION = 4 * GIB + 32 * MIB


def cappedTestRows():
    """cmake/IsolineCappedTest.cmake's ISOLINE_MEMORY_CAP_ROWS: kind -> (mechanism, value)."""
    text = (ROOT / "cmake" / "IsolineCappedTest.cmake").read_text(encoding="utf-8")
    block = re.search(r"set\(ISOLINE_MEMORY_CAP_ROWS(.*?)\)\n", text, re.S).group(1)
    return {kind: (mechanism, value) for kind, mechanism, value in re.findall(r'"(\w+)\|(\w+)\|([^|]*)\|', block)}


def addressSpaceCap(kind):
    """The address-space cap of build kind @p kind, in bytes, or None."""
    row = KINDS[kind]
    if row["cap-mechanism"] != "prlimit":
        return None
    return int(re.fullmatch(r"--as=(\d+)", row["cap-value"]).group(1))


class BuildKinds(unittest.TestCase):
    def test_unsanitized_cap_fits_two_parity_reservations(self):
        cap = addressSpaceCap("unsanitized")
        self.assertIsNotNone(cap, "the unsanitized kind caps its processes' address space")
        self.assertGreaterEqual(cap, 2 * PARITY_RESERVATION)
        # A runaway still dies small: no more than the 12 GiB P7 chose.
        self.assertLessEqual(cap, 12 * GIB)

    def test_every_kind_names_an_existing_preset(self):
        presets = json.loads((ROOT / "CMakePresets.json").read_text(encoding="utf-8"))
        configure = {preset["name"] for preset in presets["configurePresets"]}
        build = {preset["name"] for preset in presets["buildPresets"]}
        for kind, row in KINDS.items():
            with self.subTest(kind=kind):
                self.assertIn(row["preset"], configure)
                self.assertIn(row["preset"], build)

    def test_asan_kind_uses_rss_not_address_space(self):
        # A sanitizer reserves terabytes of shadow memory: an address-space cap would kill it at start.
        for kind, sanitizerOptions in (("asan", "ASAN_OPTIONS"), ("tsan", "TSAN_OPTIONS")):
            with self.subTest(kind=kind):
                row = KINDS[kind]
                self.assertEqual(row["cap-mechanism"], "environment")
                self.assertRegex(row["cap-value"], rf"^{sanitizerOptions}=(.*:)?hard_rss_limit_mb=\d+")
                self.assertIsNone(addressSpaceCap(kind))

    def test_caps_agree_with_the_capped_tests(self):
        # One cap per kind of build: the fuzz campaigns' and the capped unit tests' (isoline_add_capped_test).
        capped = cappedTestRows()
        for kind, cappedKind in (("unsanitized", "native"), ("coverage", "native"), ("asan", "address"),
                                ("tsan", "thread")):
            with self.subTest(kind=kind):
                self.assertEqual((KINDS[kind]["cap-mechanism"], KINDS[kind]["cap-value"]), capped[cappedKind])

    def test_timeout_factors_and_headroom_are_positive(self):
        for kind, row in KINDS.items():
            with self.subTest(kind=kind):
                self.assertGreaterEqual(int(row["timeout-factor"]), 1)
                self.assertGreater(int(row["outer-headroom-mb"]), 0)


class Errors(unittest.TestCase):
    HEADER = " ".join(fuzzTables.BUILD_KIND_COLUMNS)

    def assertRefused(self, body, *words):
        with self.assertRaises(fuzzTables.TableError) as raised:
            fuzzTables.loadBuildKinds(text=f"{self.HEADER}\n{body}\n")
        for word in words:
            self.assertIn(word, str(raised.exception))

    def test_unknown_mechanism_is_named(self):
        self.assertRefused("asan clang-fuzz-asan cgroup MemoryMax=4G 2048 1", "line 2", "cap-mechanism", "cgroup")

    def test_numbers_are_numbers(self):
        self.assertRefused("asan clang-fuzz-asan - - lots 1", "outer-headroom-mb", "lots")
        self.assertRefused("asan clang-fuzz-asan - - 2048 0", "timeout-factor", "0")

    def test_kinds_are_unique(self):
        self.assertRefused("asan clang-fuzz-asan - - 2048 1\nasan clang-fuzz - - 2048 1", "line 3", "asan", "twice")


if __name__ == "__main__":
    unittest.main()
