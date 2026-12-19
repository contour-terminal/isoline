// SPDX-License-Identifier: Apache-2.0
#pragma once

// The samples the arm64 encoding oracle checks every row of the encoding table with, and the text each one
// is meant to be. samplesFor() picks, per row, every register of each register slot (x0 … x30 and the one
// register 31 the slot names: sp or xzr), every condition, the immediates each field takes at its edges
// (a spread of the logical immediates, every halfword position, every shift and extension), labels and
// offsets at both ends of their range, up to maximumSamplesOf() the row by a deterministic stride, and none
// the architecture calls constrained unpredictable (ldp of one register twice, write-back into a transfer
// register). intendedText() renders the row's template with the sample's operands as llvm-mc spells them,
// computed from the row's meaning and knowing nothing of the encoder: where llvm-mc prints an alias even
// under -M no-aliases (`mov x0, #-2` for movn x0, #1), it renders the value the row means (the halfword,
// its shift, the negation, the decoded bit mask). The oracle (scripts/check-encodings.py --triple aarch64)
// disassembles the encoder's word and compares the two, so a second source at bit 15 reads as another
// register. Test support: built into the unit tests and the isoline_encoding_samples program, never into the
// library.

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory_resource>
#include <span>
#include <string>
#include <vector>

#include <isoline/compiler/arm64/Encoder.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>

namespace isoline::compiler::arm64
{

/// The most combinations samplesFor() takes of a row of P5's, and of any row (maximumSamplesOf()), besides
/// the diagonal that takes each value of each slot once.
inline constexpr auto MaximumSamplesPerRow = std::size_t { 512 };

/// The most combinations samplesFor() takes of @p mnemonic's row, by the sampling breadth of its run of rows:
/// MaximumSamplesPerRow for P5's rows, 128 for P5b's NEON rows (two or three slots of 32 vector registers,
/// which a fourth of the samples covers as well). The diagonal that takes each value of each slot once comes
/// on top where one slot has more values.
/// @param mnemonic The row.
/// @return The cap.
[[nodiscard]] std::size_t maximumSamplesOf(Mnemonic mnemonic) noexcept;

/// One instruction to encode and check: a row, its explicit operands, and where its label lies.
struct EncodingSample
{
    Mnemonic mnemonic = Mnemonic {}; ///< The row.
    std::array<machine::MachineOperand, MaximumExplicitOperands>
        operands {};          ///< Its operands; operandCount used.
    uint8_t operandCount = 0; ///< How many operands it has.
    /// For a label operand (block 0): its displacement from the instruction, a multiple of 4, which is what
    /// llvm-mc prints.
    int32_t labelDistance = 0;

    /// The sample's operands.
    [[nodiscard]] std::span<machine::MachineOperand const> explicitOperands() const noexcept
    {
        return std::span { operands }.first(operandCount);
    }
};

/// The stride samplesFor() walks a row's @p total combinations with past its diagonal: about total over
/// @p maximum, and coprime with @p total, so that its multiples modulo @p total are all distinct.
/// @param total How many combinations the row's slots' values make.
/// @param maximum The most the row takes (maximumSamplesOf()).
/// @return The stride.
[[nodiscard]] std::size_t samplingStride(std::size_t total, std::size_t maximum) noexcept;

/// One value an operand slot takes in the samples.
struct SlotSample
{
    machine::MachineOperand operand {}; ///< The operand.
    int32_t labelDistance = 0;          ///< For a label: its displacement from the instruction.
};

/// Every value the samples give explicit operand @p operand of @p mnemonic's row; samplesFor() takes each
/// at least once.
/// @param mnemonic The row.
/// @param operand The operand (Require: one of the row's).
/// @param memory Where the values are allocated.
/// @return Its values.
[[nodiscard]] std::pmr::vector<SlotSample> slotSamplesOf(Mnemonic mnemonic,
                                                         std::size_t operand,
                                                         std::pmr::memory_resource& memory);

/// The samples of @p mnemonic's row, in a deterministic order: every value of each operand slot at least
/// once, then a stride through all their combinations until maximumSamplesOf() the row are taken (every
/// combination where they are fewer), none the architecture calls constrained unpredictable.
/// @param mnemonic The row.
/// @param memory Where the samples are allocated.
/// @return Its samples; at least one.
[[nodiscard]] std::pmr::vector<EncodingSample> samplesFor(Mnemonic mnemonic,
                                                          std::pmr::memory_resource& memory);

/// The instruction @p sample is meant to be: its row's template with its operands, spelled as llvm-mc prints
/// them, from the row's template and meaning alone.
/// @param sample The sample.
/// @return Its text.
[[nodiscard]] std::string intendedText(EncodingSample const& sample);

/// The encoder's word of @p sample, little-endian, its label bound labelDistance bytes from it.
/// @param sample The sample.
/// @return The instruction's four bytes; or why the encoder refused it.
[[nodiscard]] std::expected<std::vector<uint8_t>, EncodeError> encodeSample(EncodingSample const& sample);

/// @p bytes as lowercase hex, space-separated: `e0 03 01 aa`.
[[nodiscard]] std::string hexOf(std::span<uint8_t const> bytes);

/// The oracle's line of @p sample: `hex<TAB>intended<TAB>row`, and `<TAB>aliased` for a row llvm-mc is to
/// disassemble with its aliases (OracleSpelling::Aliased).
/// @return The line; or why the encoder refused the sample.
[[nodiscard]] std::expected<std::string, EncodeError> sampleLine(EncodingSample const& sample);

} // namespace isoline::compiler::arm64
