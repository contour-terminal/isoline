// SPDX-License-Identifier: Apache-2.0
#pragma once

// The samples the encoding oracle checks every row of the encoding table with, and the text each one is
// meant to be. samplesFor() picks, per row, every register in each register slot, every addressing mode
// (base, disp8, disp32, base + index × {1, 2, 4, 8}, the rsp and r12 bases that need a SIB, the rbp and r13
// bases that need a displacement, rip + disp32) and the immediates {0, 1, −1, 127, −128, 2^31 − 1} the slot
// takes (a 64-bit one also 0x123456789abcdef0), at most MaximumSamplesPerRow of them by a deterministic
// stride. intendedText() renders the row's Intel template with the sample's operands, as llvm-mc spells them,
// and knows nothing of the encoder: the oracle (scripts/check-encodings.py) disassembles the encoder's bytes
// and compares the two, so a dropped REX.B reads as `mov rax, rcx` where the intent says `mov rax, r9`. Test
// support: built into the unit tests and the isoline_encoding_samples program, never into the library.
//
// A row of the XMM file (one with a vector operand) that P5b added is sampled more narrowly, as its
// addressing is the general rows' and only its prefix is its own: each vector slot with
// SampleVectorRegisters, each memory slot with a compact set that still sets each of REX's or VEX's X and B
// both ways, each comparison predicate it takes, and at most MaximumVectorSamplesPerRow samples in all (P5b
// D10, D24). The XMM rows P5's generated code selects keep the general rows' breadth (sampleBreadthOf()).
//
// A row with an EVEX form (P5b D24) is sampled once more, as EVEX: each vector slot with
// SampleEvexVectorRegisters (xmm16 to xmm31's ends and xmm26 beside SampleVectorRegisters), each memory slot
// with a compact set and the disp8·N edges of its tuple (127·N, 128·N, −128·N, N + 1), broadcast where the
// row takes one, and every write mask the row takes (k1, k7, each with {z} where it zeroes), at most
// MaximumEvexSamplesPerRow samples. Each EVEX sample needs EVEX: one whose registers and options a VEX form
// would take has its mask, or else its first XMM register, moved up. An EVEX row (one with no VEX form) has
// those samples alone.

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/x86_64/Encoder.hpp>

namespace isoline::compiler::x86_64
{

/// The most samples samplesFor() returns for one row.
inline constexpr auto MaximumSamplesPerRow = std::size_t { 512 };

/// The most samples samplesFor() returns for a row of the XMM file.
inline constexpr auto MaximumVectorSamplesPerRow = std::size_t { 128 };

/// The XMM registers a narrowly sampled vector slot is sampled with: both ends of each half of the file, so
/// that a dropped or uninverted REX.R, X or B, or VEX.R, X, B or vvvv bit, names another register (D24's
/// 128-bit half); and xmm10, whose low three bits are neither all clear nor all set, so that a field whose
/// low bits are swapped or permuted (ModRM's, vvvv's, /is4's) names another register too.
inline constexpr auto SampleVectorRegisters = std::to_array<uint8_t>({ 0, 7, 8, 10, 15 });

/// The XMM registers an EVEX sample's vector slot is sampled with (P5b D24): SampleVectorRegisters, both ends
/// of each half of the upper sixteen, so that a dropped or uninverted EVEX.R', X (a register's fifth bit) or
/// V' names another register, and xmm26, which a swap of a field's low bits turns into another register as
/// xmm10 does below.
inline constexpr auto SampleEvexVectorRegisters =
    std::to_array<uint8_t>({ 0, 7, 8, 10, 15, 16, 23, 24, 26, 31 });

/// The most EVEX samples samplesFor() returns for one row.
inline constexpr auto MaximumEvexSamplesPerRow = std::size_t { 160 };

/// How widely a row's operands are sampled.
enum class SampleBreadth : uint8_t
{
    Every,  ///< Every register of each register slot's file; every base at every displacement, every index
            ///< at every scale; at most MaximumSamplesPerRow samples.
    Vector, ///< SampleVectorRegisters in each vector slot; a compact set of addresses; at most
            ///< MaximumVectorSamplesPerRow samples.
};

/// The first of the rows of the XMM file that P5's generated code selects: Encodings.def's scalar SSE moves
/// through its conversions, contiguous. They keep the general rows' breadth (Every), as before P5b; every
/// other row of the XMM file, P5b's, is sampled at Vector breadth.
inline constexpr auto SelectedVectorRowsFrom = Mnemonic::MovssRR;

/// The last of the rows of the XMM file that P5's generated code selects (SelectedVectorRowsFrom).
inline constexpr auto SelectedVectorRowsThrough = Mnemonic::Cvtsd2ss;

/// How widely @p mnemonic's row is sampled: Vector for a row with an XMM operand outside
/// SelectedVectorRowsFrom … SelectedVectorRowsThrough, Every for any other.
[[nodiscard]] SampleBreadth sampleBreadthOf(Mnemonic mnemonic) noexcept;

/// One instruction to encode and check: a row, its explicit operands, and where its label lies.
struct EncodingSample
{
    Mnemonic mnemonic = Mnemonic {}; ///< The row.
    std::array<machine::MachineOperand, MaximumExplicitOperands>
        operands {};          ///< Its operands; operandCount used.
    uint8_t operandCount = 0; ///< How many operands it has.
    /// For a label operand (block 0) or a rip-relative one (constant slot 0): how many bytes past the
    /// instruction's end its label is bound, which is the displacement llvm-mc prints.
    uint32_t labelDistance = 0;
    EvexOptions evex {}; ///< What an EVEX sample asks of EVEX: its write mask, {z} and broadcast.

    /// The sample's operands.
    [[nodiscard]] std::span<machine::MachineOperand const> explicitOperands() const noexcept
    {
        return std::span { operands }.first(operandCount);
    }
};

/// The samples of @p mnemonic's row, in a deterministic order: every value of each operand slot at least
/// once, then a stride through all their combinations, at most MaximumSamplesPerRow in all; then, for a row
/// with an EVEX form, its EVEX samples (an EVEX row has those alone).
/// @param mnemonic The row.
/// @return Its samples; at least one.
[[nodiscard]] std::vector<EncodingSample> samplesFor(Mnemonic mnemonic);

/// The instruction @p sample is meant to be: its row's Intel template with its operands, spelled as llvm-mc
/// prints them (registers by their width, `qword ptr [r12 + 8*rax - 128]`, `[rip + 8]`, decimal immediates,
/// a 32-bit operation's immediate unsigned, a branch's displacement from the instruction's end).
/// @param sample The sample.
/// @return Its text.
[[nodiscard]] std::string intendedText(EncodingSample const& sample);

/// The encoder's bytes of @p sample, its label bound labelDistance bytes past the instruction's end.
/// @param sample The sample.
/// @return The instruction's bytes; or why the encoder refused it.
[[nodiscard]] std::expected<std::vector<uint8_t>, EncodeError> encodeSample(EncodingSample const& sample);

/// @p bytes as lowercase hex, space-separated: `4c 01 c8`.
[[nodiscard]] std::string hexOf(std::span<uint8_t const> bytes);

/// The oracle's line of @p sample: `hex<TAB>intended<TAB>row`.
/// @return The line; or why the encoder refused the sample.
[[nodiscard]] std::expected<std::string, EncodeError> sampleLine(EncodingSample const& sample);

} // namespace isoline::compiler::x86_64
