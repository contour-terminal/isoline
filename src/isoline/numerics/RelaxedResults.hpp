// SPDX-License-Identifier: Apache-2.0
#pragma once

// Relaxed SIMD's allowed results, as numbered choices (P5b Decision D14). Each relaxed operator may give
// any result of a set the spec allows, and an implementation fixes one for the whole run; a choice here is
// one such fixed result, a kernel computing it, and the text it comes from. Choice 0 is what [I] and
// Wasmtime's deterministic profile compute (RelaxedChoicePolicy::wasmtimeDeterministic()); it is not the
// text's deterministic profile everywhere (below). RelaxedChoiceTable says, per choice, which global
// parameter of the text it is a result of and at which value, or that it is none; the text's deterministic
// profile, RelaxedChoicePolicy::deterministic(), is the value-0 choice of every operator, derived from that
// column. numerics' simd*Kernel() compute that profile, through these kernels (SimdKernels.hpp), and so does
// the interpreter. The reference follows the choice a RelaxedChoicePolicy names, the profile by default, so
// that lane 2 compares a production lowering against the choice it computes. A NaN result is the canonical
// NaN, as everywhere in Isoline, but for relaxed min and max's choices 1 to 3, which return an operand's bits
// as the text (NAN(n), z1, z2) and minps do. Every choice is a fixed function: what an operation does with
// lanes in range is the same in all of them.
//
// The text is the WebAssembly 3.0 release (the tag wg-3.0, scripts/tools.lock's source.wasm3.commit):
//   [N]  document/core/exec/numerics.rst, §Relaxed Operations (relaxed-ops) and its anchors
//        (op-ivrelaxed_swizzle, …), with §Vector Operations' op-vextbinop and op-vextternop for the dot
//        products. Each operator's result is relaxed(R)[A_0, …, A_n] = A_R, R a global parameter "constant
//        during the execution of any given program"; "in the deterministic profile, every parameter is
//        prescribed to be 0". document/core/appendix/profiles.rst, §Deterministic Profile
//        (profile-deterministic): "all relaxed vector instructions have a fixed behaviour that does not
//        depend on the implementation".
//   [S]  specification/wasm-3.0/3.2-numerics.vector.spectec, which [N]'s dot product follows ($ivdot_sat_).
//   [I]  interpreter/exec/v128.ml and eval_vec.ml, the spec's reference interpreter.
//   [O]  proposals/relaxed-simd/Overview.md, the proposal's pseudo-code (IMPLEMENTATION_DEFINED_ONE_OF).
//   [T]  test/core/relaxed-simd/*.wast, the spec tests' `either` results.
// [N] is normative; a choice that is no result of [N] says so (its parameter value is none), names the
// text that allows it, and no production row may select it (RelaxedChoicePolicy's checkNormative()).
//
//   opcode / choice: result                                                       [N]'s R, or the text
//   i8x16.relaxed_swizzle
//     0: an index of 16 or more gives 0 (swizzle)                                     R_swizzle 0
//     1: an index below 128 takes byte (index mod 16), one of 128 or more 0 (pshufb)  R_swizzle 1
//   i32x4.relaxed_trunc_f32x4_s, i32x4.relaxed_trunc_f64x2_s_zero (its upper lanes 0)
//     0: trunc_sat_s: NaN 0, out of range saturated                                   R_trunc_s 0
//     1: NaN and out of range give 0x80000000 (cvttps2dq, cvttpd2dq)                  R_trunc_s 1, [O]
//   i32x4.relaxed_trunc_f32x4_u, i32x4.relaxed_trunc_f64x2_u_zero (its upper lanes 0)
//     0: trunc_sat_u                                                                  R_trunc_u 0
//     1: NaN and out of range give 0xFFFFFFFF (vcvttps2udq, vcvttpd2udq)              R_trunc_u 1, [O]
//   f32x4.relaxed_madd, f64x2.relaxed_madd, and nmadd as madd(-a, b, c)
//     0: a * b + c, fused: rounded once                                               R_fmadd 1, [I]
//     1: a * b rounded, then + c rounded (mulps, addps)                               R_fmadd 0
//   i8x16, i16x8, i32x4 and i64x2.relaxed_laneselect
//     0: bit by bit (v128.bitselect)                                                  R_laneselect 0
//     1: each lane by its mask lane's top bit: i8x16 pblendvb; i16x8 psraw 15, then   R_laneselect 1
//        pblendvb (which reads each byte's top bit); i32x4 blendvps; i64x2 blendvpd
//   f32x4.relaxed_min, f64x2.relaxed_min (max: the same with fmax, and +0 for choice 3)
//     0: min: either NaN gives NaN, -0 < +0                                           R_fmin 0
//     1: a NaN: a; else b NaN: a; +-0 and -+0: a (minps b, a)                         R_fmin 1
//     2: a NaN: b; else b NaN: b; +-0 and -+0: b (minps a, b)                         R_fmin 2
//     3: a NaN: b; else b NaN: a; +-0 and -+0: -0 (fminnm)                            R_fmin 3
//   i16x8.relaxed_q15mulr_s
//     0: 0x8000 * 0x8000 is 0x7FFF (q15mulr_sat_s)                                    R_iq15mulr 0
//     1: 0x8000 * 0x8000 is 0x8000 (pmulhrsw)                                         R_iq15mulr 1
//   i16x8.relaxed_dot_i8x16_i7x16_s
//     0: signed * signed, the pair sum wrapping at 16 bits: 2 * (-128 * -128) 0x8000  none: [I] dot_s
//     1: signed * unsigned, the pair sum saturated (pmaddubsw)                        R_idot 1
//     2: signed * signed, the pair sum saturated                                      R_idot 0
//   i32x4.relaxed_dot_i8x16_i7x16_add_s
//     0: signed * signed, the four products summed exactly in 32 bits, + c wrapping   none: [I] dot_add_s
//     1: signed * unsigned, pair sums saturated to i16, summed pairwise, + c          R_idot 1
//        (pmaddubsw, pmaddwd, paddd)
//     2: signed * signed, pair sums saturated to i16, summed pairwise, + c            R_idot 0
//     3: signed * unsigned, the four products summed exactly in 32 bits, + c          none: [O], [T]
//        (vpdpbusd)
//
// Where the normative text differs from choice 0 (the profile Wasmtime and [I] share):
// - relaxed_madd and relaxed_nmadd: [N]'s deterministic profile (R_fmadd = 0, "the unfused behaviour is
//   used") is choice 1; choice 0 is fused, [N]'s R_fmadd = 1, as [I] computes it.
// - relaxed_dot_i8x16_i7x16_s and _add_s: [N] and [S] saturate every pair sum to i16 (ivdotsat), so a lane
//   whose two products are both -128 * -128 is 0x7FFF under R_idot = 0 (choice 2), where choice 0 wraps it
//   (0x8000) or, for _add_s, sums it exactly (32768). Choice 0 is no single R_idot: it is no result of [N].
// - relaxed_dot_i8x16_i7x16_add_s's choice 3, vpdpbusd's unsaturated sum, is no result of [N]: R_idot picks
//   only how the second operand extends, and the pair sums always saturate. [O] allows it
//   (IMPLEMENTATION_DEFINED_ONE_OF(sum, saturate(sum))) and [T] accepts it (-66047).
// - relaxed_trunc's R = 1 result is \mathbf{R} in [N], a set the text does not define further; [O] names
//   INT32_MIN or INT32_MAX for the signed forms and UINT32_MAX for the unsigned forms, which choice 1 takes.
// - relaxed_min and relaxed_max's NAN(n) is the NaN operand itself: choice 1 and 2 return it as minps does.
// Each parameter is global: R_idot is one value for both dot products, R_fmadd for madd and nmadd of both
// widths, R_laneselect for every width, and so on, which checkNormative() holds a policy to.

#include <core/Assert.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>

#include <isoline/Features.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::numerics
{

/// A relaxed SIMD operator's choice: its result for its operands, in stack order, the lowest first.
using RelaxedKernel = runtime::V128 (*)(std::span<runtime::V128 const>) noexcept;

/// A global parameter of [N]'s relaxed operations (§Relaxed Operations): which of an operator's results a
/// program gets, one value for the whole program, shared by every operator whose result names it.
enum class RelaxedParameter : uint8_t
{
    Swizzle,    ///< R_swizzle: relaxed_swizzle.
    TruncS,     ///< R_trunc_s: the signed relaxed_trunc forms, of f32x4 and of f64x2.
    TruncU,     ///< R_trunc_u: the unsigned relaxed_trunc forms, of f32x4 and of f64x2.
    Fmadd,      ///< R_fmadd: relaxed_madd and relaxed_nmadd, of f32x4 and of f64x2.
    Laneselect, ///< R_laneselect: relaxed_laneselect of every lane width.
    Fmin,       ///< R_fmin: relaxed_min, of f32x4 and of f64x2.
    Fmax,       ///< R_fmax: relaxed_max, of f32x4 and of f64x2.
    Iq15mulr,   ///< R_iq15mulr: relaxed_q15mulr_s.
    Idot,       ///< R_idot: both relaxed dot products.
};

/// One allowed result of a relaxed SIMD operator, and where the wg-3.0 text allows it: a row of
/// RelaxedChoiceTable.
struct RelaxedChoiceRow
{
    binary::Opcode opcode;      ///< The relaxed operator.
    uint8_t choice;             ///< Its number: dense per opcode from 0, numerics' kernel.
    RelaxedParameter parameter; ///< The parameter of [N] its operator's results are indexed by.
    /// The value of @c parameter whose result this is, [N]'s A_R; none for a result that is no A_R of [N]
    /// (non-normative), which no production row may select.
    std::optional<uint8_t> parameterValue;
    std::string_view citation; ///< Where the text allows it (RelaxedResults.hpp's [N], [O], …).
};

/// The first relaxed SIMD operator: Opcodes.def lists the 20 together, in their encoding's order.
inline constexpr auto FirstRelaxedOpcode = binary::Opcode::I8x16RelaxedSwizzle;

/// The number of relaxed SIMD operators: the RelaxedSimd rows of binary::OpcodeTable.
inline constexpr auto RelaxedOpcodeCount = std::size_t { 20 };

static_assert(
    [] {
        auto count = std::size_t { 0 };
        for (auto const& row: binary::OpcodeTable)
        {
            if (row.proposal != Feature::RelaxedSimd)
                continue;
            if (static_cast<std::size_t>(row.opcode) != static_cast<std::size_t>(FirstRelaxedOpcode) + count)
                return false;
            ++count;
        }
        return count == RelaxedOpcodeCount;
    }(),
    "the relaxed SIMD operators are RelaxedOpcodeCount rows of OpcodeTable, together, from "
    "FirstRelaxedOpcode");

/// Whether @p opcode is a relaxed SIMD operator.
/// @param opcode Any instruction.
/// @return Whether it is one of the RelaxedOpcodeCount from FirstRelaxedOpcode.
[[nodiscard]] constexpr bool isRelaxed(binary::Opcode opcode) noexcept
{
    auto const index = static_cast<std::size_t>(opcode);
    auto const first = static_cast<std::size_t>(FirstRelaxedOpcode);
    return index >= first && index < first + RelaxedOpcodeCount;
}

/// The position of @p opcode among the relaxed operators. Precondition (checked): it is one.
/// @param opcode A relaxed operator.
/// @return Its index from FirstRelaxedOpcode.
[[nodiscard]] constexpr std::size_t relaxedIndexOf(binary::Opcode opcode) noexcept
{
    Require(isRelaxed(opcode));
    return static_cast<std::size_t>(opcode) - static_cast<std::size_t>(FirstRelaxedOpcode);
}

/// Every allowed result of every relaxed SIMD operator, ordered by opcode, then by choice: the
/// transcription above, row by row, with [N]'s parameter value of each.
inline constexpr auto RelaxedChoiceTable = std::to_array<RelaxedChoiceRow>({
    { .opcode = binary::Opcode::I8x16RelaxedSwizzle,
      .choice = 0,
      .parameter = RelaxedParameter::Swizzle,
      .parameterValue = 0,
      .citation = "[N] op-ivrelaxed_swizzle, R_swizzle = 0: 0 for an index of 16 or more" },
    { .opcode = binary::Opcode::I8x16RelaxedSwizzle,
      .choice = 1,
      .parameter = RelaxedParameter::Swizzle,
      .parameterValue = 1,
      .citation = "[N] op-ivrelaxed_swizzle, R_swizzle = 1: byte (j mod 16) for 16 <= j < 128" },
    { .opcode = binary::Opcode::I32x4RelaxedTruncF32x4S,
      .choice = 0,
      .parameter = RelaxedParameter::TruncS,
      .parameterValue = 0,
      .citation = "[N] op-relaxed_trunc_s, R_trunc_s = 0: trunc_sat_s" },
    { .opcode = binary::Opcode::I32x4RelaxedTruncF32x4S,
      .choice = 1,
      .parameter = RelaxedParameter::TruncS,
      .parameterValue = 1,
      .citation = "[N] op-relaxed_trunc_s, R_trunc_s = 1; [O]: INT32_MIN for NaN and out of range" },
    { .opcode = binary::Opcode::I32x4RelaxedTruncF32x4U,
      .choice = 0,
      .parameter = RelaxedParameter::TruncU,
      .parameterValue = 0,
      .citation = "[N] op-relaxed_trunc_u, R_trunc_u = 0: trunc_sat_u" },
    { .opcode = binary::Opcode::I32x4RelaxedTruncF32x4U,
      .choice = 1,
      .parameter = RelaxedParameter::TruncU,
      .parameterValue = 1,
      .citation = "[N] op-relaxed_trunc_u, R_trunc_u = 1; [O]: UINT32_MAX for NaN and out of range" },
    { .opcode = binary::Opcode::I32x4RelaxedTruncF64x2SZero,
      .choice = 0,
      .parameter = RelaxedParameter::TruncS,
      .parameterValue = 0,
      .citation = "[N] op-relaxed_trunc_s, R_trunc_s = 0: trunc_sat_s, upper lanes 0" },
    { .opcode = binary::Opcode::I32x4RelaxedTruncF64x2SZero,
      .choice = 1,
      .parameter = RelaxedParameter::TruncS,
      .parameterValue = 1,
      .citation = "[N] op-relaxed_trunc_s, R_trunc_s = 1; [O]: INT32_MIN for NaN and out of range" },
    { .opcode = binary::Opcode::I32x4RelaxedTruncF64x2UZero,
      .choice = 0,
      .parameter = RelaxedParameter::TruncU,
      .parameterValue = 0,
      .citation = "[N] op-relaxed_trunc_u, R_trunc_u = 0: trunc_sat_u, upper lanes 0" },
    { .opcode = binary::Opcode::I32x4RelaxedTruncF64x2UZero,
      .choice = 1,
      .parameter = RelaxedParameter::TruncU,
      .parameterValue = 1,
      .citation = "[N] op-relaxed_trunc_u, R_trunc_u = 1; [O]: UINT32_MAX for NaN and out of range" },
    { .opcode = binary::Opcode::F32x4RelaxedMadd,
      .choice = 0,
      .parameter = RelaxedParameter::Fmadd,
      .parameterValue = 1,
      .citation = "[N] op-frelaxed_madd, R_fmadd = 1: fma, fused, as [I]" },
    { .opcode = binary::Opcode::F32x4RelaxedMadd,
      .choice = 1,
      .parameter = RelaxedParameter::Fmadd,
      .parameterValue = 0,
      .citation = "[N] op-frelaxed_madd, R_fmadd = 0: fadd(fmul(a, b), c), unfused" },
    { .opcode = binary::Opcode::F32x4RelaxedNmadd,
      .choice = 0,
      .parameter = RelaxedParameter::Fmadd,
      .parameterValue = 1,
      .citation = "[N] op-frelaxed_nmadd, frelaxed_madd(-a, b, c), R_fmadd = 1: fused, as [I]" },
    { .opcode = binary::Opcode::F32x4RelaxedNmadd,
      .choice = 1,
      .parameter = RelaxedParameter::Fmadd,
      .parameterValue = 0,
      .citation = "[N] op-frelaxed_nmadd, frelaxed_madd(-a, b, c), R_fmadd = 0: unfused" },
    { .opcode = binary::Opcode::F64x2RelaxedMadd,
      .choice = 0,
      .parameter = RelaxedParameter::Fmadd,
      .parameterValue = 1,
      .citation = "[N] op-frelaxed_madd, R_fmadd = 1: fma, fused, as [I]" },
    { .opcode = binary::Opcode::F64x2RelaxedMadd,
      .choice = 1,
      .parameter = RelaxedParameter::Fmadd,
      .parameterValue = 0,
      .citation = "[N] op-frelaxed_madd, R_fmadd = 0: fadd(fmul(a, b), c), unfused" },
    { .opcode = binary::Opcode::F64x2RelaxedNmadd,
      .choice = 0,
      .parameter = RelaxedParameter::Fmadd,
      .parameterValue = 1,
      .citation = "[N] op-frelaxed_nmadd, frelaxed_madd(-a, b, c), R_fmadd = 1: fused, as [I]" },
    { .opcode = binary::Opcode::F64x2RelaxedNmadd,
      .choice = 1,
      .parameter = RelaxedParameter::Fmadd,
      .parameterValue = 0,
      .citation = "[N] op-frelaxed_nmadd, frelaxed_madd(-a, b, c), R_fmadd = 0: unfused" },
    { .opcode = binary::Opcode::I8x16RelaxedLaneselect,
      .choice = 0,
      .parameter = RelaxedParameter::Laneselect,
      .parameterValue = 0,
      .citation = "[N] op-irelaxed_laneselect, R_laneselect = 0: ibitselect by the mask" },
    { .opcode = binary::Opcode::I8x16RelaxedLaneselect,
      .choice = 1,
      .parameter = RelaxedParameter::Laneselect,
      .parameterValue = 1,
      .citation = "[N] op-irelaxed_laneselect, R_laneselect = 1: by each mask lane's top bit" },
    { .opcode = binary::Opcode::I16x8RelaxedLaneselect,
      .choice = 0,
      .parameter = RelaxedParameter::Laneselect,
      .parameterValue = 0,
      .citation = "[N] op-irelaxed_laneselect, R_laneselect = 0: ibitselect by the mask" },
    { .opcode = binary::Opcode::I16x8RelaxedLaneselect,
      .choice = 1,
      .parameter = RelaxedParameter::Laneselect,
      .parameterValue = 1,
      .citation = "[N] op-irelaxed_laneselect, R_laneselect = 1: by each mask lane's top bit" },
    { .opcode = binary::Opcode::I32x4RelaxedLaneselect,
      .choice = 0,
      .parameter = RelaxedParameter::Laneselect,
      .parameterValue = 0,
      .citation = "[N] op-irelaxed_laneselect, R_laneselect = 0: ibitselect by the mask" },
    { .opcode = binary::Opcode::I32x4RelaxedLaneselect,
      .choice = 1,
      .parameter = RelaxedParameter::Laneselect,
      .parameterValue = 1,
      .citation = "[N] op-irelaxed_laneselect, R_laneselect = 1: by each mask lane's top bit" },
    { .opcode = binary::Opcode::I64x2RelaxedLaneselect,
      .choice = 0,
      .parameter = RelaxedParameter::Laneselect,
      .parameterValue = 0,
      .citation = "[N] op-irelaxed_laneselect, R_laneselect = 0: ibitselect by the mask" },
    { .opcode = binary::Opcode::I64x2RelaxedLaneselect,
      .choice = 1,
      .parameter = RelaxedParameter::Laneselect,
      .parameterValue = 1,
      .citation = "[N] op-irelaxed_laneselect, R_laneselect = 1: by each mask lane's top bit" },
    { .opcode = binary::Opcode::F32x4RelaxedMin,
      .choice = 0,
      .parameter = RelaxedParameter::Fmin,
      .parameterValue = 0,
      .citation = "[N] op-frelaxed_min, R_fmin = 0: fmin" },
    { .opcode = binary::Opcode::F32x4RelaxedMin,
      .choice = 1,
      .parameter = RelaxedParameter::Fmin,
      .parameterValue = 1,
      .citation = "[N] op-frelaxed_min, R_fmin = 1: NAN(n); z1; +-0" },
    { .opcode = binary::Opcode::F32x4RelaxedMin,
      .choice = 2,
      .parameter = RelaxedParameter::Fmin,
      .parameterValue = 2,
      .citation = "[N] op-frelaxed_min, R_fmin = 2: z2; NAN(n); -+0" },
    { .opcode = binary::Opcode::F32x4RelaxedMin,
      .choice = 3,
      .parameter = RelaxedParameter::Fmin,
      .parameterValue = 3,
      .citation = "[N] op-frelaxed_min, R_fmin = 3: z2; z1; -0" },
    { .opcode = binary::Opcode::F32x4RelaxedMax,
      .choice = 0,
      .parameter = RelaxedParameter::Fmax,
      .parameterValue = 0,
      .citation = "[N] op-frelaxed_max, R_fmax = 0: fmax" },
    { .opcode = binary::Opcode::F32x4RelaxedMax,
      .choice = 1,
      .parameter = RelaxedParameter::Fmax,
      .parameterValue = 1,
      .citation = "[N] op-frelaxed_max, R_fmax = 1: NAN(n); z1; +-0" },
    { .opcode = binary::Opcode::F32x4RelaxedMax,
      .choice = 2,
      .parameter = RelaxedParameter::Fmax,
      .parameterValue = 2,
      .citation = "[N] op-frelaxed_max, R_fmax = 2: z2; NAN(n); -+0" },
    { .opcode = binary::Opcode::F32x4RelaxedMax,
      .choice = 3,
      .parameter = RelaxedParameter::Fmax,
      .parameterValue = 3,
      .citation = "[N] op-frelaxed_max, R_fmax = 3: z2; z1; +0" },
    { .opcode = binary::Opcode::F64x2RelaxedMin,
      .choice = 0,
      .parameter = RelaxedParameter::Fmin,
      .parameterValue = 0,
      .citation = "[N] op-frelaxed_min, R_fmin = 0: fmin" },
    { .opcode = binary::Opcode::F64x2RelaxedMin,
      .choice = 1,
      .parameter = RelaxedParameter::Fmin,
      .parameterValue = 1,
      .citation = "[N] op-frelaxed_min, R_fmin = 1: NAN(n); z1; +-0" },
    { .opcode = binary::Opcode::F64x2RelaxedMin,
      .choice = 2,
      .parameter = RelaxedParameter::Fmin,
      .parameterValue = 2,
      .citation = "[N] op-frelaxed_min, R_fmin = 2: z2; NAN(n); -+0" },
    { .opcode = binary::Opcode::F64x2RelaxedMin,
      .choice = 3,
      .parameter = RelaxedParameter::Fmin,
      .parameterValue = 3,
      .citation = "[N] op-frelaxed_min, R_fmin = 3: z2; z1; -0" },
    { .opcode = binary::Opcode::F64x2RelaxedMax,
      .choice = 0,
      .parameter = RelaxedParameter::Fmax,
      .parameterValue = 0,
      .citation = "[N] op-frelaxed_max, R_fmax = 0: fmax" },
    { .opcode = binary::Opcode::F64x2RelaxedMax,
      .choice = 1,
      .parameter = RelaxedParameter::Fmax,
      .parameterValue = 1,
      .citation = "[N] op-frelaxed_max, R_fmax = 1: NAN(n); z1; +-0" },
    { .opcode = binary::Opcode::F64x2RelaxedMax,
      .choice = 2,
      .parameter = RelaxedParameter::Fmax,
      .parameterValue = 2,
      .citation = "[N] op-frelaxed_max, R_fmax = 2: z2; NAN(n); -+0" },
    { .opcode = binary::Opcode::F64x2RelaxedMax,
      .choice = 3,
      .parameter = RelaxedParameter::Fmax,
      .parameterValue = 3,
      .citation = "[N] op-frelaxed_max, R_fmax = 3: z2; z1; +0" },
    { .opcode = binary::Opcode::I16x8RelaxedQ15mulrS,
      .choice = 0,
      .parameter = RelaxedParameter::Iq15mulr,
      .parameterValue = 0,
      .citation = "[N] op-irelaxed_q15mulr_s, R_iq15mulr = 0: 0x7FFF" },
    { .opcode = binary::Opcode::I16x8RelaxedQ15mulrS,
      .choice = 1,
      .parameter = RelaxedParameter::Iq15mulr,
      .parameterValue = 1,
      .citation = "[N] op-irelaxed_q15mulr_s, R_iq15mulr = 1: 0x8000" },
    { .opcode = binary::Opcode::I16x8RelaxedDotI8x16I7x16S,
      .choice = 0,
      .parameter = RelaxedParameter::Idot,
      .parameterValue = std::nullopt,
      .citation =
          "[I] V128.I16x8_convert.dot_s: signed, the pair sum wrapping; no result of [N]'s ivdotsat" },
    { .opcode = binary::Opcode::I16x8RelaxedDotI8x16I7x16S,
      .choice = 1,
      .parameter = RelaxedParameter::Idot,
      .parameterValue = 1,
      .citation = "[N] op-vextbinop RELAXED_DOT, R_idot = 1: unsigned second operand, ivdotsat" },
    { .opcode = binary::Opcode::I16x8RelaxedDotI8x16I7x16S,
      .choice = 2,
      .parameter = RelaxedParameter::Idot,
      .parameterValue = 0,
      .citation = "[N] op-vextbinop RELAXED_DOT, R_idot = 0: signed second operand, ivdotsat" },
    { .opcode = binary::Opcode::I32x4RelaxedDotI8x16I7x16AddS,
      .choice = 0,
      .parameter = RelaxedParameter::Idot,
      .parameterValue = std::nullopt,
      .citation = "[I] V128.I32x4_convert.dot_add_s: signed, summed exactly; no result of [N]'s ivdotsat" },
    { .opcode = binary::Opcode::I32x4RelaxedDotI8x16I7x16AddS,
      .choice = 1,
      .parameter = RelaxedParameter::Idot,
      .parameterValue = 1,
      .citation = "[N] op-vextternop RELAXED_DOT_ADD, R_idot = 1: unsigned second operand, ivdotsat" },
    { .opcode = binary::Opcode::I32x4RelaxedDotI8x16I7x16AddS,
      .choice = 2,
      .parameter = RelaxedParameter::Idot,
      .parameterValue = 0,
      .citation = "[N] op-vextternop RELAXED_DOT_ADD, R_idot = 0: signed second operand, ivdotsat" },
    { .opcode = binary::Opcode::I32x4RelaxedDotI8x16I7x16AddS,
      .choice = 3,
      .parameter = RelaxedParameter::Idot,
      .parameterValue = std::nullopt,
      .citation = "[O] i32x4.dot_i8x16_i7x16_add_s, [T] relaxed_dot_product.wast: unsigned second operand, "
                  "unsaturated (vpdpbusd); no result of [N]" },
});

namespace detail
{
    /// A relaxed operator's rows of RelaxedChoiceTable.
    struct RelaxedChoiceSpan
    {
        std::size_t first = 0; ///< Its choice 0's index in RelaxedChoiceTable.
        uint8_t count = 0;     ///< How many choices it has.
    };

    /// RelaxedChoiceTable by relaxed operator, in opcode order from FirstRelaxedOpcode.
    inline constexpr auto RelaxedChoiceSpans = [] {
        auto spans = std::array<RelaxedChoiceSpan, RelaxedOpcodeCount> {};
        for (auto const index: std::views::iota(std::size_t { 0 }, RelaxedChoiceTable.size()))
        {
            auto& choices = spans.at(relaxedIndexOf(RelaxedChoiceTable.at(index).opcode));
            if (choices.count == 0)
                choices.first = index;
            ++choices.count;
        }
        return spans;
    }();
} // namespace detail

static_assert(
    [] {
        auto previous = std::optional<RelaxedChoiceRow> {};
        for (auto const& row: RelaxedChoiceTable)
        {
            if (!isRelaxed(row.opcode))
                return false;
            auto const continues = previous && previous->opcode == row.opcode
                                   && row.choice == previous->choice + 1
                                   && row.parameter == previous->parameter;
            auto const begins = (!previous || previous->opcode < row.opcode) && row.choice == 0;
            if (!continues && !begins)
                return false;
            previous = row;
        }
        return true;
    }(),
    "RelaxedChoiceTable: ordered by opcode, each relaxed operator's choices dense from 0, of one parameter");

static_assert(
    [] {
        for (auto const& span: detail::RelaxedChoiceSpans)
        {
            auto const rows = std::span { RelaxedChoiceTable }.subspan(span.first, span.count);
            auto const isValueZero = [](RelaxedChoiceRow const& row) {
                return row.parameterValue == 0;
            };
            if (span.count < 2 || std::ranges::count_if(rows, isValueZero) != 1)
                return false;
            for (auto const& row: rows)
                if (row.parameterValue
                    && std::ranges::count(rows, row.parameterValue, &RelaxedChoiceRow::parameterValue) != 1)
                    return false;
        }
        return true;
    }(),
    "RelaxedChoiceTable: every relaxed operator has at least two choices, one of them [N]'s R = 0 (the "
    "deterministic profile), and no two of the same R");

/// Every allowed result of every relaxed SIMD operator.
/// @return RelaxedChoiceTable: per opcode, choices 0 to relaxedChoiceCount() - 1.
[[nodiscard]] constexpr std::span<RelaxedChoiceRow const> relaxedChoices() noexcept
{
    return RelaxedChoiceTable;
}

/// How many choices a relaxed SIMD operator has.
/// @param opcode Any instruction.
/// @return Its number of rows in RelaxedChoiceTable; 0 for an instruction that is not relaxed.
[[nodiscard]] constexpr uint8_t relaxedChoiceCount(binary::Opcode opcode) noexcept
{
    return isRelaxed(opcode) ? detail::RelaxedChoiceSpans.at(relaxedIndexOf(opcode)).count : uint8_t { 0 };
}

/// One choice's row: its parameter of [N], its value, its citation.
/// Precondition (checked): @p opcode is relaxed, and @p choice is below its relaxedChoiceCount().
/// @param opcode The relaxed operator.
/// @param choice Which of its results.
/// @return Its row of RelaxedChoiceTable.
[[nodiscard]] constexpr RelaxedChoiceRow const& relaxedChoiceRow(binary::Opcode opcode,
                                                                 uint8_t choice) noexcept
{
    Require(choice < relaxedChoiceCount(opcode));
    return RelaxedChoiceTable.at(detail::RelaxedChoiceSpans.at(relaxedIndexOf(opcode)).first + choice);
}

/// Computes one choice of a relaxed SIMD operator.
/// Precondition (checked): @p opcode is relaxed, @p choice is below its relaxedChoiceCount(), and
/// @p operands are as many as it pops.
/// @param opcode The relaxed operator.
/// @param choice Which of its results.
/// @param operands Its operands, in stack order, the lowest first.
/// @return The result.
[[nodiscard]] runtime::V128 evaluateRelaxed(binary::Opcode opcode,
                                            uint8_t choice,
                                            std::span<runtime::V128 const> operands) noexcept;

/// Which choice each relaxed SIMD operator computes: what the reference interpreter is given for lane 2, so
/// that it computes what a production lowering does (the lowering's row names its choice, D14). A value
/// type, fixed once made: with() makes another. There is no default: wasmtimeDeterministic() and
/// deterministic() are two different profiles, and a caller names the one it means.
class RelaxedChoicePolicy
{
  public:
    /// Choice 0 for every operator: the profile Wasmtime's deterministic mode and [I] compute, fused madd
    /// and nmadd, and dot products that wrap or sum exactly. Not the text's deterministic profile
    /// (deterministic()), and not normative: both dot products' choice 0 is no result of [N].
    /// @return The policy.
    [[nodiscard]] static constexpr RelaxedChoicePolicy wasmtimeDeterministic() noexcept
    {
        return RelaxedChoicePolicy {};
    }

    /// The text's deterministic profile ([N] §Relaxed Operations, profiles.rst §Deterministic Profile):
    /// every parameter 0, so each operator at its choice whose parameter value is 0 in RelaxedChoiceTable.
    /// Unfused madd and nmadd, signed and saturating dot products; choice 0 elsewhere. What numerics'
    /// simd*Kernel(), and so the interpreter, compute, and the reference interpreter by default.
    /// @return The policy.
    [[nodiscard]] static constexpr RelaxedChoicePolicy deterministic() noexcept
    {
        auto policy = RelaxedChoicePolicy {};
        for (auto const& row: RelaxedChoiceTable)
            if (row.parameterValue == 0)
                policy._choices.at(relaxedIndexOf(row.opcode)) = row.choice;
        return policy;
    }

    /// This policy, but @p opcode computing @p choice.
    /// Precondition (checked): @p opcode is relaxed, and @p choice is below its relaxedChoiceCount().
    /// @param opcode The relaxed operator.
    /// @param choice Its choice.
    /// @return The policy.
    [[nodiscard]] constexpr RelaxedChoicePolicy with(binary::Opcode opcode, uint8_t choice) const noexcept
    {
        Require(choice < relaxedChoiceCount(opcode));
        auto policy = *this;
        policy._choices.at(relaxedIndexOf(opcode)) = choice;
        return policy;
    }

    /// The choice @p opcode computes.
    /// Precondition (checked): @p opcode is relaxed.
    /// @param opcode The relaxed operator.
    /// @return Its choice.
    [[nodiscard]] constexpr uint8_t choiceOf(binary::Opcode opcode) const noexcept
    {
        return _choices.at(relaxedIndexOf(opcode));
    }

    [[nodiscard]] constexpr bool operator==(RelaxedChoicePolicy const&) const noexcept = default;

  private:
    constexpr RelaxedChoicePolicy() noexcept = default;

    /// Per relaxed operator, in opcode order from FirstRelaxedOpcode, its choice.
    std::array<uint8_t, RelaxedOpcodeCount> _choices {};
};

/// Why a policy is not one a production lowering may compute (checkNormative()).
enum class RelaxedPolicyFault : uint8_t
{
    NonNormativeChoice, ///< An operator's choice is no result of [N] (its parameter value is none).
    ParameterDisagrees, ///< Two operators of one parameter of [N] take it at different values.
};

/// A policy's first fault, and the operator it is found at.
struct RelaxedPolicyError
{
    RelaxedPolicyFault fault; ///< What is wrong.
    binary::Opcode opcode;    ///< The operator whose choice is at fault, the later of two that disagree.
};

/// Whether @p policy is one a conforming implementation may compute: every choice a result of [N], and
/// every parameter of [N] at one value across the operators that share it, as the text's parameters are
/// global per program. Production lowerings' policies (Tasks 23 and 26) static_assert it.
/// @param policy The policy.
/// @return Nothing, or the first fault in opcode order.
[[nodiscard]] constexpr std::expected<void, RelaxedPolicyError> checkNormative(
    RelaxedChoicePolicy const& policy) noexcept
{
    auto const opcodes =
        std::views::iota(std::size_t { 0 }, RelaxedOpcodeCount)
        | std::views::transform([](std::size_t index) {
              return static_cast<binary::Opcode>(static_cast<std::size_t>(FirstRelaxedOpcode) + index);
          });
    for (auto const opcode: opcodes)
    {
        auto const& row = relaxedChoiceRow(opcode, policy.choiceOf(opcode));
        if (!row.parameterValue)
            return std::unexpected { RelaxedPolicyError { .fault = RelaxedPolicyFault::NonNormativeChoice,
                                                          .opcode = opcode } };
        for (auto const earlier: opcodes | std::views::take(relaxedIndexOf(opcode)))
        {
            auto const& other = relaxedChoiceRow(earlier, policy.choiceOf(earlier));
            if (other.parameter == row.parameter && other.parameterValue != row.parameterValue)
                return std::unexpected { RelaxedPolicyError { .fault = RelaxedPolicyFault::ParameterDisagrees,
                                                              .opcode = opcode } };
        }
    }
    return {};
}

static_assert(checkNormative(RelaxedChoicePolicy::deterministic()).has_value(),
              "the text's deterministic profile is a normative policy");

} // namespace isoline::numerics
