#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""The encoding oracle: llvm-mc must read each sample's bytes as the instruction it is meant to be.

isoline_encoding_samples (tests/encoding) prints one `hex<TAB>intended<TAB>row` line per sample of every
row of src/isoline/compiler/x86_64/Encodings.def: the encoder's bytes, and the row's Intel template
rendered with the sample's operands, which knows nothing of the encoder. This script has llvm-mc
disassemble every sample's bytes in Intel syntax in one batch, each sample on its own (an atomic `[...]`
block, then an `int3` block as a fence), normalizes both texts by the rows of NORMALIZATION, and fails
when any sample decodes to other than exactly its intended instruction: another instruction, more than
one, or none because llvm-mc reports the encoding invalid. A dropped REX.B fails because llvm-mc reads
`mov rax, rcx` where the intent says `mov rax, r9`, not because a golden changed. Every disagreement is
printed with the Encodings.def row it belongs to. A row whose prefix llvm-mc's disassembler leaves unprinted
(UNPRINTED_PREFIXES: notrack) is read back without it, and its prefix checked by having llvm-mc assemble the
intended text to the sample's bytes.

With --architecture arm64, the samples are arm64's fixed sequences (isoline_arm64_samples: the shadow-stack
row's encoded words, compiler/machine/ShadowStack.hpp), read by llvm-mc as aarch64 with the extensions they
use (ARCHITECTURES), and normalized by ARM64_NORMALIZATION.

With --golden, the samples must also equal the cached agreement, tests/encoding/x86_64.golden, line for
line, which Encoder.matchesTheCachedAgreement checks offline; --update rewrites it, and only once llvm-mc
agrees with every sample. The golden is never hand-written.

Usage: python3 -I scripts/check-encodings.py (--samples <isoline_encoding_samples> | --input <file>)
           --llvm-mc <llvm-mc> [--architecture x86_64|arm64] [--golden <golden> [--update]]
The llvm-mc is the release scripts/fetch-tools.py pins (`--tool llvm-mc`).
"""

import argparse
import dataclasses
import pathlib
import re
import subprocess
import sys

# Seconds llvm-mc may take over the whole table.
LLVM_MC_TIMEOUT = 600

# How many mismatches are printed before the rest are only counted.
REPORTED_MISMATCHES = 40

# How both texts are made comparable, applied in row order to the intended text and to llvm-mc's alike:
# (name, pattern, replacement, an example and what it becomes). A row only respells: it never drops what
# an encoding decides. An operand size (`dword ptr` against `qword ptr` is a dropped REX.W), a register
# (`rcx` against `r9` is a dropped REX.B), an operand's order and a displacement's sign stay significant.
# check-encodings_test.py applies each row's example with and without the row.
NORMALIZATION = [
    # llvm-mc may annotate an instruction (`# imm = 0x7FFFFFFF`); the annotation is no part of it.
    ("comment", re.compile(r"\s*#.*$"), "", ("add ebx, 2147483647 # imm = 0x7FFFFFFF", "add ebx, 2147483647")),
    # llvm-mc separates the mnemonic by a tab.
    ("whitespace", re.compile(r"\s+"), " ", ("mov\trax,  rcx", "mov rax, rcx")),
    ("trim", re.compile(r"^ | $"), "", (" mov rax, rcx ", "mov rax, rcx")),
    # Mnemonics, registers and size keywords are case-blind.
    ("case", re.compile(r"[A-Z]+"), lambda match: match.group(0).lower(), ("MOV RAX, QWORD PTR [RCX]",
                                                                            "mov rax, qword ptr [rcx]")),
    # An immediate or displacement in hex, of either case, is its decimal value.
    ("hexRadix", re.compile(r"(?<![\w])(-?)0x([0-9a-f]+)\b"),
     lambda match: str(int(match.group(1) + match.group(2), 16)), ("add rbx, 0x7f", "add rbx, 127")),
    # The 16-byte memory operand: NASM's spelling, `oword`, is LLVM's `xmmword`.
    ("ptrSize", re.compile(r"\boword ptr\b"), "xmmword ptr",
     ("movdqu xmm0, oword ptr [rax]", "movdqu xmm0, xmmword ptr [rax]")),
    # The low byte of r8-r15: Intel's manual spells it r8l as well as r8b, and LLVM r8b.
    ("registerAlias", re.compile(r"\b(r(?:8|9|1[0-5]))l\b"), r"\1b", ("mov r9l, al", "mov r9b, al")),
]

# Rows whose leading prefix llvm-mc's disassembler leaves unprinted: {row: (prefix, why)}. The rest of such a
# sample is read back as every other (the prefix taken off the intended text), and the prefix is checked the
# other way round: llvm-mc assembles the intended text, and its bytes must be the sample's.
UNPRINTED_PREFIXES = {
    "NotrackJmp": ("notrack ", "llvm-mc 22 drops a register jump's notrack (3E) when it disassembles; "
                               "its assembler encodes `notrack jmp r64` as 3E FF /4"),
}

# arm64's rows, as NORMALIZATION's: llvm-mc's comments start with `//`, and a test-bit branch on a bit below 32
# names its register as w<n> (its b5 is 0), however the intended text spells it.
ARM64_NORMALIZATION = [
    # llvm-mc may annotate an instruction (`// =0x1`); the annotation is no part of it.
    ("comment", re.compile(r"\s*//.*$"), "", ("mov x16, #1 // =0x1", "mov x16, #1")),
    ("whitespace", re.compile(r"\s+"), " ", ("cmp\tx17,  x16", "cmp x17, x16")),
    ("trim", re.compile(r"^ | $"), "", (" ret ", "ret")),
    # System register names are case-blind.
    ("case", re.compile(r"[A-Z]+"), lambda match: match.group(0).lower(), ("mrs x17, GCSPR_EL0",
                                                                            "mrs x17, gcspr_el0")),
    # tbz/tbnz test bit 0-31 of the register's low word: x<n> and w<n> are one encoding.
    ("testBitRegister", re.compile(r"\b(tbn?z) x(\d+), #([0-9]|[12][0-9]|3[01]),"), r"\1 w\2, #\3,",
     ("tbnz x16, #0, #12", "tbnz w16, #0, #12")),
]


@dataclasses.dataclass(frozen=True)
class Architecture:
    """How llvm-mc reads one architecture's samples."""
    disassemble: list      # llvm-mc's options to disassemble them.
    assemble: list         # Its options to assemble an intended text (--show-encoding).
    assemblyPrefix: str    # The directive an assembled text starts with.
    fenceBytes: str        # The instruction that fences one sample's decoding from the next, which no row
    fenceText: str         # encodes: its bytes, and its normalized text.
    normalization: list    # The rows that make texts comparable.
    unprinted: dict        # The rows whose prefix the disassembler leaves unprinted.


# The architectures, by --architecture.
ARCHITECTURES = {
    "x86_64": Architecture(disassemble=["-triple=x86_64", "--output-asm-variant=1"], assemble=["-triple=x86_64"],
                           assemblyPrefix=".intel_syntax noprefix\n", fenceBytes="0xcc", fenceText="int3",
                           normalization=NORMALIZATION, unprinted=UNPRINTED_PREFIXES),
    # FEAT_GCS's instructions (gcspopm, gcspr_el0) need +gcs; chkfeat is a hint every arm64 decodes.
    "arm64": Architecture(disassemble=["-triple=aarch64", "-mattr=+gcs"], assemble=["-triple=aarch64", "-mattr=+gcs"],
                          assemblyPrefix="", fenceBytes="0x00 0x00 0x00 0x00", fenceText="udf #0",
                          normalization=ARM64_NORMALIZATION, unprinted={}),
}

# The encoding llvm-mc --show-encoding prints after an instruction it assembles: `# encoding: [0x3e,0xff,0xe0]`.
ENCODING = re.compile(r"# encoding: \[(?P<bytes>[^\]]*)\]")

# One diagnostic of llvm-mc on its input: `<stdin>:<line>:<column>: <severity>: <message>`.
DIAGNOSTIC = re.compile(r"^<stdin>:(?P<line>\d+):\d+: (?P<severity>warning|error): (?P<message>.*)$")


def parseSamples(text):
    """The samples of isoline_encoding_samples' output: (hex, intended, row) per line."""
    samples = []
    for number, line in enumerate(text.splitlines(), 1):
        if not line:
            continue
        fields = line.split("\t")
        if len(fields) != 3 or not fields[0]:
            raise SystemExit(f"sample line {number}: expected hex<TAB>intended<TAB>row, got {line!r}")
        samples.append(tuple(fields))
    return samples


def llvmInput(samples, architecture):
    """llvm-mc's input: each sample's bytes as one atomic block on line 2i + 1, each followed by the fence."""
    lines = []
    for hexText, _, _ in samples:
        lines.append("[" + " ".join("0x" + byte for byte in hexText.split()) + "]")
        lines.append(f"[{architecture.fenceBytes}]")
    return "\n".join(lines) + "\n"


def normalize(text, rules=NORMALIZATION):
    """An instruction's text, comparable: the rules applied in order."""
    for _, pattern, replacement, _ in rules:
        text = pattern.sub(replacement, text)
    return text


def splitAtFences(decoded, fenceText):
    """llvm-mc's instructions, split into one list per sample at each fence."""
    groups = []
    current = []
    for line in decoded:
        if line == fenceText:
            groups.append(current)
            current = []
        else:
            current.append(line)
    if current:
        groups.append(current)
    return groups


def diagnosticsBySample(stderr, count):
    """llvm-mc's diagnostics, by the index of the sample whose block they are on: {index: [message]}. One on
    a fence, or on no line of the input, makes the whole output unusable."""
    found = {}
    for line in stderr.splitlines():
        diagnostic = DIAGNOSTIC.match(line)
        if not diagnostic:
            continue
        number = int(diagnostic.group("line"))
        index, isFence = divmod(number - 1, 2)
        if isFence or index >= count:
            raise SystemExit(f"llvm-mc reports on input line {number}, no sample's: {line}")
        found.setdefault(index, []).append(f"{diagnostic.group('severity')}: {diagnostic.group('message')}")
    return found


def disassemble(llvmMc, samples, architecture):
    """llvm-mc's reading of each sample, in order: (its normalized instructions, its diagnostics) per sample."""
    completed = subprocess.run(
        [llvmMc, "--disassemble", *architecture.disassemble],
        input=llvmInput(samples, architecture),
        capture_output=True,
        text=True,
        timeout=LLVM_MC_TIMEOUT,
        check=False,
    )
    # An invalid encoding is a warning and a non-zero exit, yet its fence still decodes: the sample reads as
    # nothing and carries the warning, which compare() reports. Only a missing fence makes the output unusable.
    decoded = [normalize(line, architecture.normalization) for line in completed.stdout.splitlines()]
    groups = splitAtFences([line for line in decoded if line and not line.startswith(".")], architecture.fenceText)
    if len(groups) != len(samples):
        raise SystemExit(f"llvm-mc decoded {len(groups)} fenced samples, expected {len(samples)} "
                         f"(exit {completed.returncode}): {completed.stderr.strip()[:2000]}")
    diagnostics = diagnosticsBySample(completed.stderr, len(samples))
    if completed.returncode != 0 and not diagnostics:
        raise SystemExit(f"llvm-mc exits with {completed.returncode} naming no sample: "
                         f"{completed.stderr.strip()[:2000]}")
    return [(group, diagnostics.get(index, [])) for index, group in enumerate(groups)]


def readable(sample, architecture):
    """What llvm-mc's disassembler is to read @p sample as: its intended text, less an unprinted prefix."""
    _, intended, row = sample
    prefix = architecture.unprinted.get(row, ("", ""))[0]
    return normalize(intended.removeprefix(prefix), architecture.normalization)


def compare(samples, readings, architecture):
    """The samples llvm-mc does not read as intended: (index, sample, what llvm-mc read and reported)."""
    mismatches = []
    for index, (sample, (group, diagnostics)) in enumerate(zip(samples, readings)):
        if diagnostics or group != [readable(sample, architecture)]:
            mismatches.append((index, sample, group + diagnostics))
    return mismatches


def assembleUnprinted(llvmMc, samples, architecture):
    """The samples of the architecture's unprinted rows whose intended text llvm-mc assembles to other bytes
    than theirs: (index, sample, [what llvm-mc encoded]); none when no sample is of such a row."""
    chosen = [(index, sample) for index, sample in enumerate(samples) if sample[2] in architecture.unprinted]
    if not chosen:
        return []
    completed = subprocess.run(
        [llvmMc, *architecture.assemble, "--show-encoding"],
        input=architecture.assemblyPrefix + "".join(sample[1] + "\n" for _, sample in chosen),
        capture_output=True,
        text=True,
        timeout=LLVM_MC_TIMEOUT,
        check=False,
    )
    encodings = [match.group("bytes") for match in map(ENCODING.search, completed.stdout.splitlines()) if match]
    if completed.returncode != 0 or len(encodings) != len(chosen):
        raise SystemExit(f"llvm-mc assembled {len(encodings)} of {len(chosen)} samples "
                         f"(exit {completed.returncode}): {completed.stderr.strip()[:2000]}")
    mismatches = []
    for (index, sample), encoded in zip(chosen, encodings):
        hexText = " ".join(byte.strip().removeprefix("0x") for byte in encoded.split(","))
        if hexText != sample[0]:
            mismatches.append((index, sample, [f"assembled to {hexText}"]))
    return mismatches


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--samples", help="the isoline_encoding_samples executable")
    source.add_argument("--input", help="a file holding its output")
    parser.add_argument("--llvm-mc", required=True, help="the pinned llvm-mc")
    parser.add_argument("--architecture", choices=sorted(ARCHITECTURES), default="x86_64",
                        help="whose samples they are (default x86_64)")
    parser.add_argument("--golden", help="tests/encoding/<architecture>.golden")
    parser.add_argument("--update", action="store_true", help="rewrite the golden once llvm-mc agrees")
    args = parser.parse_args(argv)
    if args.update and not args.golden:
        parser.error("--update needs --golden")

    if args.samples:
        produced = subprocess.run([args.samples], capture_output=True, text=True, check=False)
        if produced.returncode != 0:
            raise SystemExit(f"{args.samples} failed: {produced.stderr.strip()[:2000]}")
        output = produced.stdout
    else:
        output = pathlib.Path(args.input).read_text(encoding="utf-8")
    samples = parseSamples(output)
    if not samples:
        raise SystemExit("no samples")

    architecture = ARCHITECTURES[args.architecture]
    mismatches = (compare(samples, disassemble(args.llvm_mc, samples, architecture), architecture)
                  + assembleUnprinted(args.llvm_mc, samples, architecture))
    rows = {sample[2] for sample in samples}
    for index, (hexText, intended, row), read in mismatches[:REPORTED_MISMATCHES]:
        print(f"{row}: sample {index + 1}: {hexText}: intended `{intended}`, llvm-mc read {read}")
    if mismatches:
        badRows = sorted({sample[2] for _, sample, _ in mismatches})
        print(f"{len(mismatches)} of {len(samples)} samples disagree, in {len(badRows)} of {len(rows)} rows: "
              + ", ".join(badRows))
        if args.update:
            print(f"{args.golden} is left as it was: the golden caches only an agreement")
        return 1
    print(f"llvm-mc agrees with all {len(samples)} samples of {len(rows)} rows")

    if args.golden:
        golden = pathlib.Path(args.golden)
        lines = ["\t".join(sample) for sample in samples]
        if args.update:
            golden.write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")
            print(f"wrote {golden}")
        elif not golden.exists() or golden.read_text(encoding="utf-8").splitlines() != lines:
            print(f"{golden} is stale: rerun with --update")
            return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
