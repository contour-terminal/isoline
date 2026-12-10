#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Self-test of check-encodings.py, offline: a fake llvm-mc, a table of the bytes it knows, stands in for
the real one, so every way the oracle must fail is shown failing without LLVM."""

import contextlib
import importlib.util
import io
import pathlib
import re
import subprocess
import tempfile
import unittest
from unittest import mock

SCRIPTS = pathlib.Path(__file__).resolve().parent
SCRIPT = SCRIPTS / "check-encodings.py"


def loadCheckEncodings():
    """Loads check-encodings.py by path: its name is not an importable module name."""
    spec = importlib.util.spec_from_file_location("check_encodings", SCRIPT)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


checkEncodings = loadCheckEncodings()

# The fake llvm-mc's reading of the bytes it knows, as llvm-mc prints it (a tab after the mnemonic):
# a list of instructions, or None for an encoding it reports invalid.
READINGS = {
    "0x48 0x89 0xc8": ["mov\trax, rcx"],
    # llvm-mc prints a leading lock on a line of its own (PREFIX_LINES).
    "0xf0 0x48 0x0f 0xc1 0x08": ["lock", "xadd\tqword ptr [rax], rcx"],
    "0xf0": ["lock"],
    "0x4c 0x89 0xc8": ["mov\trax, r9"],
    "0x48 0x8b 0x01": ["mov\trax, qword ptr [rcx]"],
    "0x48 0x83 0xc0 0x7f": ["add\trax, 0x7F"],
    "0x90 0x90": ["nop", "nop"],
    "0x0f 0xff 0xff": None,
    "0xcc": ["int3"],
    "0x3e 0xff 0xe0": ["jmp\trax"],
    "0xff 0xe0": ["jmp\trax"],
}

# The fake llvm-mc's encodings of the Intel text it assembles (--show-encoding).
ENCODINGS = {
    "notrack jmp rax": "[0x3e,0xff,0xe0]",
}


# The aarch64 fake's readings, under -M no-aliases and without it: a HINT-space word is `hint #n` under
# -M no-aliases, and named only without it.
AARCH64_READINGS = {
    "0xe0 0x03 0x01 0xaa": ("orr\tx0, xzr, x1", "mov\tx0, x1"),
    "0x20 0x00 0x80 0x92": ("mov\tx0, #-2 // =0xfffffffffffffffe", "mov\tx0, #-2 // =0xfffffffffffffffe"),
    "0x20 0x7c 0x40 0x92": ("and\tx0, x1, #0xffffffff", "and\tx0, x1, #0xffffffff"),
    "0x20 0x00 0x02 0x8b": ("add\tx0, x1, x2, lsl #0", "add\tx0, x1, x2"),
    "0x3f 0x23 0x03 0xd5": ("hint\t#25", "paciasp"),
    # The shadow-stack sequences' words, as llvm-mc -triple=aarch64 prints them.
    "0x30 0x00 0x80 0xd2": ("movz\tx16, #1", "mov\tx16, #1                         // =0x1"),
    "0x70 0x00 0x00 0x37": ("tbnz\tw16, #0, #12", "tbnz\tw16, #0, #12"),
    "0x31 0x25 0x3b 0xd5": ("mrs\tx17, GCSPR_EL0", "mrs\tx17, GCSPR_EL0"),
    "0x1f 0x23 0x03 0xd5": ("hint\t#24", "hint\t#24"),
    "0x00 0x00 0x00 0x00": ("udf\t#0", "udf\t#0"),
}

# The aarch64 fake's assembly of `orr x0, xzr, #value`: the word llvm-mc chooses, by value.
AARCH64_ASSEMBLY = {
    "orr x0, xzr, #0x1": "0xe0,0x03,0x40,0xb2",       # N 1, immr 0, imms 0
    "orr w0, wzr, #0x80000000": "0xe0,0x03,0x01,0x32",  # N 0, immr 1, imms 0
}


class FakeLlvmMc:
    """Stands in for llvm-mc: --disassemble reads its input's `[...]` blocks and answers each from READINGS
    (x86_64) or AARCH64_READINGS (aarch64, by whether -M no-aliases is given), with llvm-mc's warning, on the
    block's line, for an encoding it reports invalid; --show-encoding assembles from ENCODINGS (x86_64) or
    AARCH64_ASSEMBLY."""

    def __init__(self, readings=None):
        self.readings = readings or READINGS
        self.calls = []

    def __call__(self, command, input, **_):
        self.calls.append((command, input))
        aarch64 = "-triple=aarch64" in command
        assert ("-triple=x86_64" in command and checkEncodings.X86_64_EXTENSIONS in command) or (
            aarch64 and checkEncodings.ARM64_EXTENSIONS in command), command
        if "--show-encoding" in command:
            return self.assemble(command, input)
        assert "--disassemble" in command, command
        canonical = "no-aliases" in command
        stdout = []
        stderr = []
        for number, line in enumerate(input.splitlines(), 1):
            block = line.strip("[]")
            reading = (AARCH64_READINGS[block][0 if canonical else 1],) if aarch64 else self.readings[block]
            if reading is None:
                stderr.append(f"<stdin>:{number}:2: warning: invalid instruction encoding\n{line}\n ^")
            else:
                stdout.extend("\t" + instruction for instruction in reading)
        return subprocess.CompletedProcess(command, 1 if stderr else 0, "\n".join(stdout) + "\n", "\n".join(stderr))

    @staticmethod
    def assemble(command, input):
        lines = [line for line in input.splitlines() if not line.startswith(".")]
        if "-triple=aarch64" in command:
            stdout = [f"\t{line}\t// encoding: [{AARCH64_ASSEMBLY[line]}]" for line in lines]
        else:
            stdout = [f"\t{line}  # encoding: {ENCODINGS[line]}" for line in lines]
        return subprocess.CompletedProcess(command, 0, "\n".join(stdout) + "\n", "")


class FakeLlvmMcCase(unittest.TestCase):
    """A case whose check-encodings runs against the fake llvm-mc, with a scratch directory."""

    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = pathlib.Path(directory.name)
        self.golden = self.root / "x86_64.golden"

    def run(self, result=None):
        # Every test runs against the fake: the real llvm-mc is never needed here.
        self.fake = FakeLlvmMc()
        with mock.patch.object(checkEncodings.subprocess, "run", self.fake):
            return super().run(result)


class CheckEncodingsTest(FakeLlvmMcCase):
    def check(self, samples, *options):
        """Runs check-encodings on samples ((hex, intended, row) each); returns (exit status, what it printed)."""
        samplesFile = self.root / "samples.txt"
        samplesFile.write_text("".join(f"{hexText}\t{intended}\t{row}\n" for hexText, intended, row in samples),
                               encoding="utf-8")
        printed = io.StringIO()
        with contextlib.redirect_stdout(printed):
            status = checkEncodings.main(["--input", str(samplesFile), "--llvm-mc", "llvm-mc", *options])
        return status, printed.getvalue()

    AGREEING = [("48 89 c8", "mov rax, rcx", "MovRR64"), ("48 8b 01", "mov rax, qword ptr [rcx]", "MovRM64"),
                ("48 83 c0 7f", "add rax, 127", "AddRI64")]

    def test_aDisassemblyEqualToTheIntentPasses(self):
        status, printed = self.check(self.AGREEING)
        self.assertEqual(status, 0, printed)
        self.assertIn("llvm-mc agrees with all 3 samples of 3 rows", printed)
        self.assertEqual(len(self.fake.calls), 1, "every sample goes to llvm-mc in one batch")

    SEQUENCES = [("30 00 80 d2", "mov x16, #1", "ArmGcsSave"), ("70 00 00 37", "tbnz x16, #0, #12", "ArmGcsSave"),
                 ("31 25 3b d5", "mrs x17, gcspr_el0", "ArmGcsUnwind")]

    def test_arm64SequencesAreReadAsAarch64WithTheirAliases(self):
        status, printed = self.check(self.SEQUENCES, "--architecture", "arm64-sequences")
        self.assertEqual(status, 0, printed)
        self.assertIn("llvm-mc agrees with all 3 samples of 2 rows", printed)
        self.assertEqual([command for command, _ in self.fake.calls],
                         [["llvm-mc", "--disassemble", "-triple=aarch64", checkEncodings.ARM64_EXTENSIONS]])

    def test_anArm64RegisterOtherThanIntendedFails(self):
        status, printed = self.check([("31 25 3b d5", "mrs x16, gcspr_el0", "ArmGcsUnwind")],
                                     "--architecture", "arm64-sequences")
        self.assertEqual(status, 1)
        self.assertIn("ArmGcsUnwind: sample 1", printed)

    def test_anotherInstructionFailsNamingTheRowEvenWithUpdate(self):
        # A dropped REX.B: 48 89 c8 is `mov rax, rcx`, where the intent says r9 (4c 89 c8).
        samples = self.AGREEING + [("48 89 c8", "mov rax, r9", "MovRR64Extended")]
        for options in ([], ["--golden", str(self.golden), "--update"]):
            with self.subTest(options=options):
                status, printed = self.check(samples, *options)
                self.assertEqual(status, 1, printed)
                self.assertIn("MovRR64Extended: sample 4: 48 89 c8: intended `mov rax, r9`, llvm-mc read "
                              "['mov rax, rcx']", printed)
                self.assertIn("1 of 4 samples disagree, in 1 of 4 rows: MovRR64Extended", printed)
                self.assertFalse(self.golden.exists(), "a disagreement never reaches the golden")

    def test_anUnprintedPrefixIsCheckedByAssembling(self):
        # llvm-mc reads 3e ff e0 as `jmp rax`, dropping notrack: the reading is compared without the prefix, and
        # the prefix by assembling the intent, which must give the sample's bytes.
        status, printed = self.check(self.AGREEING + [("3e ff e0", "notrack jmp rax", "NotrackJmp")])
        self.assertEqual(status, 0, printed)
        self.assertEqual(len(self.fake.calls), 2, "the notrack sample is assembled too")
        # Its bytes without the prefix read alike, but do not assemble from the intent.
        status, printed = self.check(self.AGREEING + [("ff e0", "notrack jmp rax", "NotrackJmp")])
        self.assertEqual(status, 1, printed)
        self.assertIn("NotrackJmp: sample 4: ff e0: intended `notrack jmp rax`, llvm-mc read "
                      "['assembled to 3e ff e0']", printed)

    def test_anInvalidEncodingFails(self):
        status, printed = self.check(self.AGREEING + [("0f ff ff", "ud0 eax, edi", "Ud0")])
        self.assertEqual(status, 1, printed)
        self.assertIn("Ud0: sample 4: 0f ff ff: intended `ud0 eax, edi`, llvm-mc read "
                      "['warning: invalid instruction encoding']", printed)

    def test_anInvalidEncodingFailsEvenWhenItsTextMatches(self):
        # llvm-mc decoded the intended instruction, yet reported the block: the warning alone fails it.
        with mock.patch.object(checkEncodings, "diagnosticsBySample", return_value={0: ["warning: odd"]}):
            status, printed = self.check(self.AGREEING)
        self.assertEqual(status, 1, printed)
        self.assertIn("MovRR64: sample 1", printed)

    def test_twoInstructionsForOneLineFail(self):
        status, printed = self.check(self.AGREEING + [("90 90", "nop", "Nop")])
        self.assertEqual(status, 1, printed)
        self.assertIn("Nop: sample 4: 90 90: intended `nop`, llvm-mc read ['nop', 'nop']", printed)

    def test_aPrefixOnALineOfItsOwnIsJoinedToItsInstruction(self):
        status, printed = self.check(self.AGREEING + [("f0 48 0f c1 08", "lock xadd qword ptr [rax], rcx", "Xadd64MR")])
        self.assertEqual(status, 0, printed)

    def test_aPrefixLineAloneIsNoInstruction(self):
        status, printed = self.check(self.AGREEING + [("f0", "lock nop", "LockAlone")])
        self.assertEqual(status, 1, printed)
        self.assertIn("LockAlone: sample 4", printed)

    def test_aDiagnosticOnNoSamplesLineIsUnusable(self):
        with self.assertRaises(SystemExit) as failure:
            checkEncodings.diagnosticsBySample("<stdin>:2:2: warning: invalid instruction encoding", 3)
        self.assertIn("no sample's", str(failure.exception))
        with self.assertRaises(SystemExit):
            checkEncodings.diagnosticsBySample("<stdin>:7:2: error: unexpected token", 3)
        self.assertEqual(checkEncodings.diagnosticsBySample("<stdin>:5:2: warning: invalid instruction encoding", 3),
                         {2: ["warning: invalid instruction encoding"]})

    def test_aMissingFenceIsUnusable(self):
        self.fake.readings = {**READINGS, "0xcc": []}
        with self.assertRaises(SystemExit) as failure:
            self.check(self.AGREEING)
        self.assertIn("fenced samples, expected 3", str(failure.exception))

    def test_aFailingLlvmMcNamingNoSampleIsUnusable(self):
        # Every sample and fence decoded, yet llvm-mc failed with a diagnostic on no line of the input.
        decoded = "".join(f"\t{text}\n\tint3\n" for _, text, _ in self.AGREEING)
        broken = subprocess.CompletedProcess([], 1, decoded, "llvm-mc: error: unable to get target for 'x86_64'")
        with mock.patch.object(checkEncodings.subprocess, "run", return_value=broken):
            with self.assertRaises(SystemExit) as failure:
                self.check(self.AGREEING)
        self.assertIn("exits with 1 naming no sample", str(failure.exception))

    def test_theGoldenIsWrittenOnlyOnAgreementAndThenChecked(self):
        status, printed = self.check(self.AGREEING, "--golden", str(self.golden))
        self.assertEqual(status, 1, printed)
        self.assertIn("is stale: rerun with --update", printed)
        status, printed = self.check(self.AGREEING, "--golden", str(self.golden), "--update")
        self.assertEqual(status, 0, printed)
        self.assertEqual(self.golden.read_text(encoding="utf-8").splitlines(),
                         ["\t".join(sample) for sample in self.AGREEING])
        status, printed = self.check(self.AGREEING, "--golden", str(self.golden))
        self.assertEqual(status, 0, printed)
        status, printed = self.check(self.AGREEING[:2], "--golden", str(self.golden))
        self.assertEqual(status, 1, "a sample the golden holds and the encoder no longer produces")

    def test_updateNeedsAGolden(self):
        with self.assertRaises(SystemExit) as failure, contextlib.redirect_stderr(io.StringIO()):
            self.check(self.AGREEING, "--update")
        self.assertEqual(failure.exception.code, 2)

    def test_eachNormalizationRowIsExercised(self):
        # Each row of each architecture turns its example into the expected text, and without that row the
        # example stays apart.
        for architecture, entry in checkEncodings.ARCHITECTURES.items():
            rows = entry.normalization
            names = [name for name, _, _, _ in rows]
            self.assertEqual(len(names), len(set(names)), f"{architecture}: row names are unique")
            for name, _, _, (raw, expected) in rows:
                with self.subTest(architecture=architecture, row=name):
                    self.assertEqual(checkEncodings.normalize(raw, rows), expected)
                    others = [row for row in rows if row[0] != name]
                    self.assertNotEqual(checkEncodings.normalize(raw, others), expected, "the row is needed")

    def test_normalizationKeepsWhatAnEncodingDecides(self):
        # An operand size (REX.W), a register (REX.B/R/X), the operand order and a displacement's sign.
        for intended, read in [("mov qword ptr [rax], rcx", "mov dword ptr [rax], ecx"),
                               ("mov rax, r9", "mov rax, rcx"), ("mov rax, rcx", "mov rcx, rax"),
                               ("lea rax, [rcx - 8]", "lea rax, [rcx + 8]"),
                               ("movdqu xmm0, xmmword ptr [rax]", "movdqu xmm0, qword ptr [rax]"),
                               ("mov r9b, al", "mov r9w, ax"), ("add rax, 0x10", "add rax, 10")]:
            with self.subTest(intended=intended, read=read):
                self.assertNotEqual(checkEncodings.normalize(intended), checkEncodings.normalize(read))
        # arm64: a test bit of the high word, the register, and an immediate stay significant.
        arm64 = checkEncodings.ARM64_NORMALIZATION
        for intended, read in [("tbnz x16, #32, #12", "tbnz w16, #32, #12"), ("tbnz x16, #0, #12", "tbnz w17, #0, #12"),
                               ("mov x16, #1", "mov x16, #2"), ("b #-16", "b #16")]:
            with self.subTest(intended=intended, read=read):
                self.assertNotEqual(checkEncodings.normalize(intended, arm64), checkEncodings.normalize(read, arm64))

    def test_theRowsAreAppliedInOrder(self):
        # Case comes before the radix: an upper-case hex immediate is still read as hex.
        self.assertEqual(checkEncodings.normalize("ADD\tRAX,  0X7F  # imm"), "add rax, 127")
        self.assertTrue(all(isinstance(pattern, re.Pattern) for _, pattern, _, _ in checkEncodings.NORMALIZATION))


class Aarch64Test(FakeLlvmMcCase):
    """arm64's encoding table: its batches, its normalization and the logical-immediate check (P6 Task 5)."""

    AGREEING = [("e0 03 01 aa", "orr x0, xzr, x1", "OrrX"), ("20 7c 40 92", "and x0, x1, #0xffffffff", "AndImmediateX"),
                ("3f 23 03 d5", "paciasp", "Paciasp", "aliased")]

    def check(self, samples, *options):
        samplesFile = self.root / "samples.txt"
        samplesFile.write_text("".join("\t".join(sample) + "\n" for sample in samples), encoding="utf-8")
        printed = io.StringIO()
        with contextlib.redirect_stdout(printed):
            status = checkEncodings.main(["--architecture", "arm64", "--input", str(samplesFile), "--llvm-mc", "llvm-mc",
                                          *options])
        return status, printed.getvalue()

    def test_aDisassemblyEqualToTheIntentPasses(self):
        status, printed = self.check(self.AGREEING)
        self.assertEqual(status, 0, printed)
        self.assertIn("llvm-mc agrees with all 3 samples of 3 rows", printed)

    def test_anAliasWhereTheCanonicalFormIsMeantFailsNamingTheRowEvenWithUpdate(self):
        # (a) llvm-mc's alias of another instruction is a disagreement: `mov x0, xzr` is not `orr x0, xzr, x1`.
        readings = {**AARCH64_READINGS, "0xe0 0x03 0x01 0xaa": ("mov\tx0, xzr", "mov\tx0, xzr")}
        with mock.patch.dict(AARCH64_READINGS, readings):
            for options in ([], ["--golden", str(self.golden), "--update"]):
                with self.subTest(options=options):
                    status, printed = self.check(self.AGREEING, *options)
                    self.assertEqual(status, 1, printed)
                    self.assertIn("OrrX: sample 1: e0 03 01 aa: intended `orr x0, xzr, x1`, llvm-mc read "
                                  "['mov x0, xzr']", printed)
                    self.assertFalse(self.golden.exists(), "a disagreement never reaches the golden")

    def test_noAliasesIsPassedForCanonicalRowsAndAbsentForAliasedOnes(self):
        # (b) Two batches: the canonical samples under -M no-aliases, the aliased ones without it.
        status, printed = self.check(self.AGREEING)
        self.assertEqual(status, 0, printed)
        self.assertEqual(len(self.fake.calls), 2, printed)
        batches = {("no-aliases" in command): input for command, input in self.fake.calls}
        self.assertIn("[0xe0 0x03 0x01 0xaa]", batches[True])
        self.assertNotIn("[0x3f 0x23 0x03 0xd5]", batches[True])
        self.assertEqual(batches[False], "[0x3f 0x23 0x03 0xd5]\n[0x00 0x00 0x00 0x00]\n")
        for command, _ in self.fake.calls:
            self.assertIn(checkEncodings.ARM64_EXTENSIONS, command)

    def test_aHintNumberForAnAliasedRowFails(self):
        # (c) The aliased batch must name the hint: a word llvm-mc reads only as `hint #24` is not paciasp,
        # and paciasp's own word under -M no-aliases would not pass either.
        status, printed = self.check(self.AGREEING[:2] + [("1f 23 03 d5", "paciasp", "Paciasp", "aliased")])
        self.assertEqual(status, 1, printed)
        self.assertIn("Paciasp: sample 3: 1f 23 03 d5: intended `paciasp`, llvm-mc read ['hint #24']", printed)
        status, printed = self.check(self.AGREEING[:2] + [("3f 23 03 d5", "paciasp", "Paciasp")])
        self.assertEqual(status, 1, printed)
        self.assertIn("llvm-mc read ['hint #25']", printed)

    def test_aWideMoveMatchesTheValueItsIntentRenders(self):
        # (d) llvm-mc prints movn x0, #1 as `mov x0, #-2` even under -M no-aliases, annotated: the intent
        # renders the value, and the annotation is dropped.
        status, printed = self.check([("20 00 80 92", "mov x0, #-2", "MovnX")])
        self.assertEqual(status, 0, printed)
        status, printed = self.check([("20 00 80 92", "mov x0, #-3", "MovnX")])
        self.assertEqual(status, 1, printed)

    def test_immediatesRadixAndShiftElision(self):
        # (e) `#` immediates in hex are their decimal value, of either sign; `lsl #0` closing an instruction
        # is elided, within an address it is not.
        rules = checkEncodings.ARM64_NORMALIZATION
        self.assertEqual(checkEncodings.normalize("and\tx0, x1, #0xFF", rules), "and x0, x1, #255")
        self.assertEqual(checkEncodings.normalize("adr x0, #-0x10", rules), "adr x0, #-16")
        self.assertEqual(checkEncodings.normalize("add x0, x1, x2, lsl #0", rules), "add x0, x1, x2")
        self.assertEqual(checkEncodings.normalize("ldrb w0, [x1, x2, lsl #0]", rules), "ldrb w0, [x1, x2, lsl #0]")
        self.assertNotEqual(checkEncodings.normalize("add x0, x1, x2, lsl #1", rules), "add x0, x1, x2")
        status, printed = self.check([("20 00 02 8b", "add x0, x1, x2, lsl #0", "AddShiftedX")])
        self.assertEqual(status, 0, printed)

    def test_normalizationKeepsWhatAnEncodingDecides(self):
        rules = checkEncodings.ARM64_NORMALIZATION
        for intended, read in [("add x0, x1, x2", "add x0, x1, x9"), ("add x0, x1, x2", "add w0, w1, w2"),
                               ("add x0, sp, #1", "add x0, xzr, #1"), ("sub x0, x1, x2", "sub x0, x2, x1"),
                               ("add x0, x1, x2, lsl #1", "add x0, x1, x2, lsr #1"),
                               ("ldr x0, [x1, #-8]", "ldr x0, [x1, #8]"),
                               ("ldr w0, [x1, w2, uxtw]", "ldr w0, [x1, w2, sxtw]")]:
            with self.subTest(intended=intended, read=read):
                self.assertNotEqual(checkEncodings.normalize(intended, rules), checkEncodings.normalize(read, rules))

    def test_aBadFourthColumnIsRefused(self):
        with self.assertRaises(SystemExit) as failure:
            self.check([("3f 23 03 d5", "paciasp", "Paciasp", "alias")])
        self.assertIn("expected hex<TAB>intended<TAB>row[<TAB>aliased]", str(failure.exception))

    def writeLogicalImmediates(self, rows):
        table = self.root / "LogicalImmediates.def"
        table.write_text("// header\n" + "".join(f"ISOLINE_LOGICAL_IMMEDIATE_{row}\n" for row in rows), encoding="utf-8")
        return table

    def test_logicalImmediatesAgreeingWithLlvmMcPass(self):
        table = self.writeLogicalImmediates(["X64(0x0000000000000001, 1, 0, 0)", "W32(0x80000000, 0, 1, 0)"])
        status, printed = self.check(self.AGREEING, "--logical-immediates", str(table))
        self.assertEqual(status, 0, printed)
        self.assertIn("llvm-mc chooses every logical immediate's canonical encoding", printed)
        assembled = [input for command, input in self.fake.calls if "--show-encoding" in command]
        self.assertEqual(assembled, ["orr x0, xzr, #0x1\norr w0, wzr, #0x80000000\n"])

    def test_aLogicalImmediateLlvmMcEncodesOtherwiseFailsNamingTheRow(self):
        # The table's immr 2 for 0x80000000 is a valid encoding of another value; llvm-mc chooses immr 1.
        table = self.writeLogicalImmediates(["X64(0x0000000000000001, 1, 0, 0)", "W32(0x80000000, 0, 2, 0)"])
        status, printed = self.check(self.AGREEING, "--golden", str(self.golden), "--update",
                                     "--logical-immediates", str(table))
        self.assertEqual(status, 1, printed)
        self.assertIn("LogicalImmediates.def W32 0x80000000: the row encodes N, immr, imms (0, 2, 0), llvm-mc (0, 1, 0)",
                      printed)
        self.assertFalse(self.golden.exists(), "a disagreement never reaches the golden")

    def test_logicalImmediatesNeedArm64(self):
        table = self.writeLogicalImmediates(["X64(0x0000000000000001, 1, 0, 0)"])
        with self.assertRaises(SystemExit) as failure, contextlib.redirect_stderr(io.StringIO()):
            checkEncodings.main(["--input", "samples.txt", "--llvm-mc", "llvm-mc", "--logical-immediates", str(table)])
        self.assertEqual(failure.exception.code, 2)

    def test_theGoldenIsWrittenOnlyOnAgreementAndThenChecked(self):
        status, printed = self.check(self.AGREEING, "--golden", str(self.golden), "--update")
        self.assertEqual(status, 0, printed)
        self.assertEqual(self.golden.read_text(encoding="utf-8").splitlines(),
                         ["\t".join(sample) for sample in self.AGREEING], "the aliased column is kept")
        status, printed = self.check(self.AGREEING, "--golden", str(self.golden))
        self.assertEqual(status, 0, printed)


if __name__ == "__main__":
    unittest.main()
