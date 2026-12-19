#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""The encoding oracle: llvm-mc must read each sample's bytes as the instruction it is meant to be.

isoline_encoding_samples (tests/encoding) prints one `hex<TAB>intended<TAB>row` line per sample of every
row of an encoding table (src/isoline/compiler/x86_64/Encodings.def, or arm64's with --architecture arm64):
the encoder's bytes, and the row's template rendered with the sample's operands, which knows nothing of the
encoder. This script has llvm-mc disassemble every sample's bytes in one batch, each sample on its own (an
atomic `[...]` block, then a fence block), normalizes both texts by the architecture's normalization rows,
and fails when any sample decodes to other than exactly its intended instruction: another instruction, more
than one, or none because llvm-mc reports the encoding invalid. A dropped REX.B fails because llvm-mc reads
`mov rax, rcx` where the intent says `mov rax, r9`, not because a golden changed. Every disagreement is
printed with the Encodings.def row it belongs to. A row whose prefix llvm-mc's disassembler leaves unprinted
(UNPRINTED_PREFIXES: notrack) is read back without it, and its prefix checked by having llvm-mc assemble the
intended text to the sample's bytes.

Each architecture is one row of ARCHITECTURES: its llvm-mc options, its fence, the arguments that make the
samples program print its table, and its normalization. arm64's encoding table is disassembled under
-M no-aliases, so that llvm-mc spells each instruction itself (`orr x0, xzr, x1`, not `mov`), except the
samples of a row marked `aliased` (a fourth column): a HINT-space row, which -M no-aliases prints as
`hint #25` whatever the row means, goes to a second batch without it, where llvm-mc names `paciasp`.
--architecture arm64-sequences reads arm64's fixed sequences instead (isoline_arm64_samples: the
shadow-stack row's encoded words, compiler/machine/ShadowStack.hpp), whose texts are written with aliases.
--architecture arm64-vector-immediates reads arm64's movi, mvni or fmov of every value of
VectorModifiedImmediates.def (isoline_encoding_samples --target arm64-vector-immediates), each intended text
rendered from the value, so that llvm-mc reads every row of that table as the instruction writing its value.

With --golden, the samples must also equal the cached agreement (tests/encoding/<architecture>.golden) line
for line, which the unit tests check offline; --update rewrites it, and only once llvm-mc agrees with every
sample. The golden is never hand-written. With --logical-immediates (arm64), llvm-mc also assembles
`orr x0, xzr, #value` for every row of arm64's LogicalImmediates.def and must choose the row's N, immr and
imms: the table's canonical encoding is LLVM's.

Usage: python3 -I scripts/check-encodings.py [--architecture x86_64|arm64|arm64-sequences|arm64-vector-immediates]
           (--samples <isoline_encoding_samples> | --input <file>) --llvm-mc <llvm-mc>
           [--golden <golden> [--update]] [--logical-immediates <LogicalImmediates.def>]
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
    # Two registers added, scale 1 and no displacement, are one address in either order: the encoder makes an
    # rbp or r13 base the index instead, which needs no displacement byte (#42), and llvm-mc prints the base
    # first. Spelled in sorted order; a scaled index or a displacement keeps its operand's order.
    ("commutedAddress", re.compile(r"\[([a-z][a-z0-9]*) \+ ([a-z][a-z0-9]*)\]"),
     lambda match: "[" + " + ".join(sorted((match.group(1), match.group(2)))) + "]",
     ("mov eax, dword ptr [rbp + rax]", "mov eax, dword ptr [rax + rbp]")),
]

# Rows whose leading prefix llvm-mc's disassembler leaves unprinted: {row: (prefix, why)}. The rest of such a
# sample is read back as every other (the prefix taken off the intended text), and the prefix is checked the
# other way round: llvm-mc assembles the intended text, and its bytes must be the sample's.
UNPRINTED_PREFIXES = {
    "NotrackJmp": ("notrack ", "llvm-mc 22 drops a register jump's notrack (3E) when it disassembles; "
                               "its assembler encodes `notrack jmp r64` as 3E FF /4"),
}

# Prefixes llvm-mc's disassembler prints on a line of their own when they come first (`lock`, then `xadd ...`):
# {prefix: why}. Such a line is joined to the instruction after it, which is what the intended text spells; a
# prefix line with no instruction after it stays a line of its own, and so a sample of more than one.
PREFIX_LINES = {
    "lock": "llvm-mc 22 prints a leading lock (F0) on its own line; after 66 it prints `lock xadd` on one",
}

# arm64's rows, as NORMALIZATION's: llvm-mc's comments start with `//`, and a test-bit branch on a bit below 32
# names its register as w<n> (its b5 is 0), however the intended text spells it. A register (`x1` against
# `x9`), its width (`w0` against `x0`), sp against xzr, an operand's order, a shift's kind and amount, an
# extension and an offset's sign stay significant.
ARM64_NORMALIZATION = [
    # llvm-mc may annotate an instruction (`mov x0, #-2 // =0xfffffffffffffffe`); that is no part of it.
    ("comment", re.compile(r"\s*//.*$"), "", ("mov x0, #-2 // =0xfffffffffffffffe", "mov x0, #-2")),
    ("whitespace", re.compile(r"\s+"), " ", ("add\tx0,  x1, x2", "add x0, x1, x2")),
    ("trim", re.compile(r"^ | $"), "", (" ret ", "ret")),
    # Mnemonics, registers and system register names are case-blind.
    ("case", re.compile(r"[A-Z]+"), lambda match: match.group(0).lower(), ("mrs x17, GCSPR_EL0",
                                                                            "mrs x17, gcspr_el0")),
    # An immediate in hex after its `#`, a negative one too, is its decimal value.
    ("hexRadix", re.compile(r"(?<![\w])(-?)0x([0-9a-f]+)\b"),
     lambda match: str(int(match.group(1) + match.group(2), 16)), ("and x0, x1, #0xff", "and x0, x1, #255")),
    # A shifted operand's `lsl #0` closing the instruction is no shift: llvm-mc elides it (`add x0, x1, x2`,
    # `movk x0, #1`). Within an address it is kept, where it is the S bit of a byte access.
    ("lslZero", re.compile(r", lsl #0$"), "", ("add x0, x1, x2, lsl #0", "add x0, x1, x2")),
    # tbz/tbnz test bit 0-31 of the register's low word: x<n> and w<n> are one encoding.
    ("testBitRegister", re.compile(r"\b(tbn?z) x(\d+), #([0-9]|[12][0-9]|3[01]),"), r"\1 w\2, #\3,",
     ("tbnz x16, #0, #12", "tbnz w16, #0, #12")),
]


# The arm64 extensions llvm-mc reads the samples with. +neon is appended to the rows' extensions, not substituted
# for them: +neon alone refuses sdot (FEAT_DotProd), which v8.5a includes (P5b Task 0a's ruling).
ARM64_EXTENSIONS = "-mattr=+v8.5a,+pauth,+bti,+cssc,+gcs,+neon"

# The x86-64 extensions llvm-mc reads the samples with: P5b D10's set, which Task 0a pinned (the design's
# Rulings log, 2026-12-09), and D24's AVX-512 set beside it, for the EVEX rows and the EVEX forms of the VEX
# ones. llvm-mc 22 decodes every row without them; they keep the oracle's reading independent of what its
# disassembler happens to accept unasked. With +avxvnni and +avx512vnni both, llvm-mc spells the VEX form of
# vpdpbusd `{vex} vpdpbusd`, as AVX-VNNI's rows' templates do. +gfni is D29's, for vgf2p8affineqb's VEX and
# EVEX forms.
X86_64_EXTENSIONS = ("-mattr=+ssse3,+sse4.2,+avx2,+fma,+avxvnni,+avx512f,+avx512vl,+avx512bw,+avx512dq,"
                     "+avx512vbmi,+avx512bitalg,+avx512vnni,+gfni")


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
    prefixLines: dict = dataclasses.field(default_factory=dict)  # Prefixes printed on a line of their own.
    canonical: list = dataclasses.field(default_factory=list)  # Options of the batch of samples not `aliased`.
    samplesArguments: list = dataclasses.field(default_factory=list)  # What makes --samples print the table.


# The architectures, by --architecture.
ARCHITECTURES = {
    "x86_64": Architecture(disassemble=["-triple=x86_64", X86_64_EXTENSIONS, "--output-asm-variant=1"],
                           assemble=["-triple=x86_64", X86_64_EXTENSIONS],
                           assemblyPrefix=".intel_syntax noprefix\n", fenceBytes="0xcc", fenceText="int3",
                           normalization=NORMALIZATION, unprinted=UNPRINTED_PREFIXES, prefixLines=PREFIX_LINES),
    # The encoding table, read without aliases. The extensions are the rows' (PAC, BTI, CSSC's abs and cnt, NEON
    # with v8.5a's sdot), and FEAT_GCS's instructions (gcspopm, gcspr_el0) need +gcs; chkfeat is a hint every
    # arm64 decodes.
    "arm64": Architecture(disassemble=["-triple=aarch64", ARM64_EXTENSIONS], assemble=["-triple=aarch64", ARM64_EXTENSIONS],
                          assemblyPrefix="", fenceBytes="0x00 0x00 0x00 0x00", fenceText="udf #0",
                          normalization=ARM64_NORMALIZATION, unprinted={}, canonical=["-M", "no-aliases"],
                          samplesArguments=["--target", "arm64"]),
    # Every value of VectorModifiedImmediates.def, as the movi, mvni or fmov the encoding table's
    # VectorModifiedImmediate row writes it with, read without aliases as the encoding table is.
    "arm64-vector-immediates": Architecture(disassemble=["-triple=aarch64", ARM64_EXTENSIONS],
                                            assemble=["-triple=aarch64", ARM64_EXTENSIONS], assemblyPrefix="",
                                            fenceBytes="0x00 0x00 0x00 0x00", fenceText="udf #0",
                                            normalization=ARM64_NORMALIZATION, unprinted={},
                                            canonical=["-M", "no-aliases"],
                                            samplesArguments=["--target", "arm64-vector-immediates"]),
    # The fixed sequences of isoline_arm64_samples, whose texts are the aliases llvm-mc prints (mov, cmp).
    "arm64-sequences": Architecture(disassemble=["-triple=aarch64", ARM64_EXTENSIONS],
                                    assemble=["-triple=aarch64", ARM64_EXTENSIONS], assemblyPrefix="",
                                    fenceBytes="0x00 0x00 0x00 0x00", fenceText="udf #0",
                                    normalization=ARM64_NORMALIZATION, unprinted={}),
}

# The encoding llvm-mc --show-encoding prints after an instruction it assembles: `# encoding: [0x3e,0xff,0xe0]`,
# on arm64 after `//`.
ENCODING = re.compile(r"(?:#|//) encoding: \[(?P<bytes>[^\]]*)\]")

# The marker of a sample's fourth column that sends it to the batch disassembled with aliases.
ALIASED = "aliased"

# One row of arm64's LogicalImmediates.def.
LOGICAL_IMMEDIATE = re.compile(r"^ISOLINE_LOGICAL_IMMEDIATE_(?P<width>X64|W32)\((?P<value>0x[0-9A-Fa-f]+), "
                               r"(?P<n>\d+), (?P<immr>\d+), (?P<imms>\d+)\)")

# One diagnostic of llvm-mc on its input: `<stdin>:<line>:<column>: <severity>: <message>`.
DIAGNOSTIC = re.compile(r"^<stdin>:(?P<line>\d+):\d+: (?P<severity>warning|error): (?P<message>.*)$")


def parseSamples(text):
    """The samples of isoline_encoding_samples' output: (hex, intended, row) per line, and a fourth field
    `aliased` where the row is to be disassembled with its aliases."""
    samples = []
    for number, line in enumerate(text.splitlines(), 1):
        if not line:
            continue
        fields = line.split("\t")
        if len(fields) not in (3, 4) or not fields[0] or (len(fields) == 4 and fields[3] != ALIASED):
            raise SystemExit(f"sample line {number}: expected hex<TAB>intended<TAB>row[<TAB>{ALIASED}], "
                             f"got {line!r}")
        samples.append(tuple(fields))
    return samples


def isAliased(sample):
    """Whether llvm-mc is to disassemble the sample with its aliases."""
    return len(sample) == 4


def llvmInput(samples, architecture):
    """llvm-mc's input: each sample's bytes as one atomic block on line 2i + 1, each followed by the fence."""
    lines = []
    for sample in samples:
        lines.append("[" + " ".join("0x" + byte for byte in sample[0].split()) + "]")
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


def joinPrefixLines(group, prefixLines):
    """One sample's instructions, each prefix printed on a line of its own joined to the instruction after it."""
    joined = []
    for line in group:
        if joined and joined[-1] in prefixLines:
            joined[-1] = f"{joined[-1]} {line}"
        else:
            joined.append(line)
    return joined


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


def disassembleBatch(llvmMc, samples, architecture, options):
    """llvm-mc's reading of each of samples, in order, under options: (its normalized instructions, its
    diagnostics) per sample."""
    if not samples:
        return []
    completed = subprocess.run(
        [llvmMc, "--disassemble", *options],
        input=llvmInput(samples, architecture),
        capture_output=True,
        text=True,
        timeout=LLVM_MC_TIMEOUT,
        check=False,
    )
    # An invalid encoding is a warning and a non-zero exit, yet its fence still decodes: the sample reads as
    # nothing and carries the warning, which compare() reports. Only a missing fence makes the output unusable.
    decoded = [normalize(line, architecture.normalization) for line in completed.stdout.splitlines()]
    groups = splitAtFences([line for line in decoded if line and not line.startswith(".")],
                           normalize(architecture.fenceText, architecture.normalization))
    if len(groups) != len(samples):
        raise SystemExit(f"llvm-mc decoded {len(groups)} fenced samples, expected {len(samples)} "
                         f"(exit {completed.returncode}): {completed.stderr.strip()[:2000]}")
    diagnostics = diagnosticsBySample(completed.stderr, len(samples))
    if completed.returncode != 0 and not diagnostics:
        raise SystemExit(f"llvm-mc exits with {completed.returncode} naming no sample: "
                         f"{completed.stderr.strip()[:2000]}")
    return [(joinPrefixLines(group, architecture.prefixLines), diagnostics.get(index, []))
            for index, group in enumerate(groups)]


def disassemble(llvmMc, samples, architecture):
    """llvm-mc's reading of each sample, in order: the canonical samples in one batch, under the architecture's
    canonical options, and the aliased ones in a second batch without them."""
    batches = {False: [], True: []}
    for index, sample in enumerate(samples):
        batches[isAliased(sample)].append(index)
    readings = [None] * len(samples)
    for aliased, indices in batches.items():
        options = architecture.disassemble + ([] if aliased else architecture.canonical)
        chosen = [samples[index] for index in indices]
        for index, reading in zip(indices, disassembleBatch(llvmMc, chosen, architecture, options)):
            readings[index] = reading
    return readings


def readable(sample, architecture):
    """What llvm-mc's disassembler is to read @p sample as: its intended text, less an unprinted prefix."""
    intended, row = sample[1], sample[2]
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


def checkLogicalImmediates(llvmMc, path, architecture):
    """The rows of LogicalImmediates.def whose canonical encoding llvm-mc does not choose: llvm-mc assembles
    `orr x0, xzr, #value` (`orr w0, wzr`) for each, and its N, immr and imms must be the row's. Returns the
    disagreements as printable lines."""
    rows = []
    for line in pathlib.Path(path).read_text(encoding="utf-8").splitlines():
        match = LOGICAL_IMMEDIATE.match(line)
        if match:
            rows.append((match.group("width"), int(match.group("value"), 16),
                         int(match.group("n")), int(match.group("immr")), int(match.group("imms"))))
    if not rows:
        raise SystemExit(f"{path} holds no logical immediate")
    source = "".join(f"orr {'x0, xzr' if width == 'X64' else 'w0, wzr'}, #0x{value:x}\n"
                     for width, value, _, _, _ in rows)
    completed = subprocess.run([llvmMc, *architecture.assemble, "--show-encoding"], input=source,
                               capture_output=True, text=True, timeout=LLVM_MC_TIMEOUT, check=False)
    encodings = [match.group("bytes") for match in map(ENCODING.search, completed.stdout.splitlines()) if match]
    if completed.returncode != 0 or len(encodings) != len(rows):
        raise SystemExit(f"llvm-mc assembled {len(encodings)} of {len(rows)} logical immediates "
                         f"(exit {completed.returncode}): {completed.stderr.strip()[:2000]}")
    disagreements = []
    for (width, value, n, immr, imms), encoding in zip(rows, encodings):
        word = int("".join(reversed([byte.strip().removeprefix("0x") for byte in encoding.split(",")])), 16)
        chosen = ((word >> 22) & 1, (word >> 16) & 63, (word >> 10) & 63)
        if chosen != (n, immr, imms):
            disagreements.append(f"LogicalImmediates.def {width} 0x{value:X}: the row encodes N, immr, imms "
                                 f"{(n, immr, imms)}, llvm-mc {chosen}")
    return disagreements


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
    parser.add_argument("--logical-immediates", help="arm64's LogicalImmediates.def, to assemble (arm64)")
    args = parser.parse_args(argv)
    if args.update and not args.golden:
        parser.error("--update needs --golden")
    if args.logical_immediates and args.architecture != "arm64":
        parser.error("--logical-immediates needs --architecture arm64")
    architecture = ARCHITECTURES[args.architecture]

    if args.samples:
        produced = subprocess.run([args.samples, *architecture.samplesArguments], capture_output=True, text=True,
                                  check=False)
        if produced.returncode != 0:
            raise SystemExit(f"{args.samples} failed: {produced.stderr.strip()[:2000]}")
        output = produced.stdout
    else:
        output = pathlib.Path(args.input).read_text(encoding="utf-8")
    samples = parseSamples(output)
    if not samples:
        raise SystemExit("no samples")

    mismatches = (compare(samples, disassemble(args.llvm_mc, samples, architecture), architecture)
                  + assembleUnprinted(args.llvm_mc, samples, architecture))
    rows = {sample[2] for sample in samples}
    for index, sample, read in mismatches[:REPORTED_MISMATCHES]:
        print(f"{sample[2]}: sample {index + 1}: {sample[0]}: intended `{sample[1]}`, llvm-mc read {read}")
    disagreements = (checkLogicalImmediates(args.llvm_mc, args.logical_immediates, architecture)
                     if args.logical_immediates else [])
    for line in disagreements[:REPORTED_MISMATCHES]:
        print(line)
    if disagreements:
        print(f"{len(disagreements)} logical immediates disagree with llvm-mc")
    if mismatches:
        badRows = sorted({sample[2] for _, sample, _ in mismatches})
        print(f"{len(mismatches)} of {len(samples)} samples disagree, in {len(badRows)} of {len(rows)} rows: "
              + ", ".join(badRows))
    if mismatches or disagreements:
        if args.update:
            print(f"{args.golden} is left as it was: the golden caches only an agreement")
        return 1
    print(f"llvm-mc agrees with all {len(samples)} samples of {len(rows)} rows")
    if args.logical_immediates:
        print("llvm-mc chooses every logical immediate's canonical encoding")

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
