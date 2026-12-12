// SPDX-License-Identifier: Apache-2.0
#pragma once

// x86-64's vector lowerings that are no fixed sequence (P5b Task 23): i8x16.shuffle by its
// ShufflePatternTable row (D12), its immediate and pshufb indices read off the shuffle, and SSE2's fallback
// of it, each word made in a General register; and the vector operations SSE2 or a CPU without FMA computes
// through a stub per 64-bit half (D10's SSE2 fallback by a stub; relaxed madd fused below FMA, ruled
// 2026-12-11). Every fixed one is a row of VectorSequences.def, VectorChoices.def or ShufflePatterns.def.

#include <array>
#include <optional>

#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/machine/Registers.hpp>
#include <isoline/compiler/x86_64/Lowering.hpp>
#include <isoline/compiler/x86_64/ShufflePatterns.hpp>
#include <isoline/compiler/x86_64/VectorSequences.hpp>

namespace isoline::compiler::x86_64
{

/// The sequence of @p match, @p lanes's shuffle by a row of one instruction or a few: its form of the
/// shuffle's operands (Op0 its first, Op1 its second), its immediate the match's parameter, pshufb's indices
/// pool constants (pshufbIndicesOf()). None for the SSE2 fallback (ShuffleShape::Words), shuffleWords()'s.
/// @param lanes The shuffle's indices, each below 32.
/// @param match Its row, operands and parameter (selectShuffle()).
/// @return The sequence; none for the fallback.
[[nodiscard]] std::optional<VectorSequenceRow> shuffleSequenceOf(ShuffleLanes const& lanes,
                                                                 ShuffleMatch const& match) noexcept;

/// The SSE2 fallback of the shuffle @p lanes of @p operands (ShuffleShape::Words): a copy of the operand that
/// holds most of the result's words in place, each other word made in a General register (pextrw of a whole
/// word, else of each byte's word, the odd byte shifted down and the even kept low, the second byte shifted
/// up or masked, or'd) and inserted (pinsrw; vpinsrw in @p encoding's VEX forms).
/// @return The result.
[[nodiscard]] machine::VirtualRegister shuffleWords(Writer const& writer,
                                                    VectorEncoding encoding,
                                                    ShuffleLanes const& lanes,
                                                    std::array<machine::VirtualRegister, 2> operands);

/// The relaxed fused multiply-add @p operation of @p operands (a, b and c) through the VectorFusedMultiplyAdd
/// stub, one call per 64-bit half: each operand's half into a General register (movq; pshufd of the high
/// half first), the stub of the operation and the three halves, and the result's two halves joined (movq,
/// punpcklqdq).
/// @return The result.
[[nodiscard]] machine::VirtualRegister fusedMultiplyAddStub(Writer const& writer,
                                                            CallConventions const& conventions,
                                                            VectorEncoding encoding,
                                                            FusedMultiplyAddOperation operation,
                                                            std::array<machine::VirtualRegister, 3> operands);

/// i8x16.swizzle of @p vector by @p indices through the VectorSwizzle stub, one call per 64-bit half of the
/// indices, each given the vector's two halves; the result's halves joined as fusedMultiplyAddStub()'s.
/// @return The result.
[[nodiscard]] machine::VirtualRegister swizzleStub(Writer const& writer,
                                                   CallConventions const& conventions,
                                                   VectorEncoding encoding,
                                                   machine::VirtualRegister vector,
                                                   machine::VirtualRegister indices);

} // namespace isoline::compiler::x86_64
