// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <isoline/binary/Opcode.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/intermediate/SimdOperations.hpp>
#include <isoline/compiler/intermediate/TruncationBounds.hpp>
#include <isoline/compiler/intermediate/testing/OperationMeanings.hpp>
#include <isoline/compiler/machine/Meaning.hpp>
#include <isoline/compiler/machine/testing/FloatMeaning.hpp>
#include <isoline/compiler/machine/testing/KernelEvaluation.hpp>
#include <isoline/compiler/translation/RelaxedTranslation.hpp>
#include <isoline/numerics/CanonicalNan.hpp>
#include <isoline/numerics/Float.hpp>
#include <isoline/numerics/RelaxedResults.hpp>
#include <isoline/numerics/SimdKernels.hpp>
#include <isoline/numerics/SimdShape.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>

// The meanings of the float operations (#538): each agrees with numerics, the kernels every executor computes
// with, on an edge set (±0, ±inf, quiet and signalling NaNs, subnormals, the truncation bounds ±1 ulp),
// compared under its NanRule; the checked truncations' traps are TruncationBoundTable's bounds, on bits.

namespace
{

namespace numerics = isoline::numerics;
using isoline::binary::Opcode;
using isoline::compiler::intermediate::ImmediateField;
using isoline::compiler::intermediate::meaningOf;
using isoline::compiler::intermediate::Operation;
using isoline::compiler::intermediate::OperationMeaning;
using isoline::compiler::intermediate::operationResultVariable;
using isoline::compiler::intermediate::operationTypeVariableOf;
using isoline::compiler::intermediate::operationVariableOf;
using isoline::compiler::intermediate::Type;
using isoline::compiler::machine::BitVector;
using isoline::compiler::machine::NanRule;
using isoline::compiler::machine::testing::evaluateWithKernels;
using isoline::runtime::F32;
using isoline::runtime::F64;
using isoline::runtime::I32;
using isoline::runtime::I64;
using isoline::runtime::TrapCode;
using isoline::runtime::V128;

/// Enough variables for every operand, immediate, type, context and result an operation's meaning names.
using Variables = std::array<BitVector, 64>;
static_assert(operationResultVariable() < std::tuple_size_v<Variables>);

/// What a float operation computes: its result, or what it traps with.
struct Outcome
{
    V128 result {};
    std::optional<TrapCode> trap;
};

/// The reference: what numerics computes of the operands, each in a V128's low bits for a scalar.
using Reference = Outcome (*)(std::span<V128 const>);

/// An operand's or a result's kind, which says the values the check draws.
enum class Kind : uint8_t
{
    F32,  ///< An f32, its register's low 32 bits (junk above).
    F64,  ///< An f64.
    I32,  ///< An i32, its register's low 32 bits (junk above).
    I64,  ///< An i64.
    V32,  ///< A v128 of f32 lanes.
    V64,  ///< A v128 of f64 lanes.
    VI32, ///< A v128 of i32 lanes.
};

/// The width of a value of @p kind.
constexpr uint8_t widthOf(Kind kind)
{
    switch (kind)
    {
        case Kind::F32:
        case Kind::I32: return 32;
        case Kind::F64:
        case Kind::I64: return 64;
        case Kind::V32:
        case Kind::V64:
        case Kind::VI32: return 128;
    }
    return 0;
}

/// One float operation's check: its operation, its operands' kinds, its result's float lanes and its
/// reference.
struct FloatRow
{
    Operation operation;
    std::array<Kind, 3> operands;
    uint8_t operandCount;
    uint8_t laneBits; ///< Its result's float lanes, for NanRule::AnyNan: 32 or 64.
    Reference reference;
};

template <typename Box>
constexpr V128 vectorOf(Box box)
{
    return V128 { .lanes = { uint64_t { box.bits }, 0 } };
}

template <typename Box>
constexpr Box scalarOf(V128 vector)
{
    return Box { static_cast<decltype(Box::bits)>(vector.lanes[0]) };
}

template <typename Box, Box (*Kernel)(Box) noexcept>
Outcome unary(std::span<V128 const> operands)
{
    return { .result = vectorOf(Kernel(scalarOf<Box>(operands[0]))), .trap = std::nullopt };
}

template <typename Box, Box (*Kernel)(Box, Box) noexcept>
Outcome binary(std::span<V128 const> operands)
{
    return { .result = vectorOf(Kernel(scalarOf<Box>(operands[0]), scalarOf<Box>(operands[1]))),
             .trap = std::nullopt };
}

template <typename Box, bool (*Kernel)(Box, Box) noexcept>
Outcome comparison(std::span<V128 const> operands)
{
    auto const holds = Kernel(scalarOf<Box>(operands[0]), scalarOf<Box>(operands[1]));
    return { .result = V128 { .lanes = { holds ? 1U : 0U, 0 } }, .trap = std::nullopt };
}

template <typename To, typename From, To (*Kernel)(From) noexcept>
Outcome conversion(std::span<V128 const> operands)
{
    return { .result = vectorOf(Kernel(scalarOf<From>(operands[0]))), .trap = std::nullopt };
}

template <typename To, typename Int, typename From>
Outcome checkedTruncation(std::span<V128 const> operands)
{
    auto const result = numerics::truncTrapping<To, Int, From>(scalarOf<From>(operands[0]));
    if (!result)
        return { .result = {}, .trap = result.error().code };
    return { .result = vectorOf(*result), .trap = std::nullopt };
}

template <typename Box>
Outcome identity(std::span<V128 const> operands)
{
    return { .result = vectorOf(scalarOf<Box>(operands[0])), .trap = std::nullopt };
}

/// A splat of the scalar operand: its bits in every lane.
template <typename Box>
Outcome splat(std::span<V128 const> operands)
{
    auto const bits = static_cast<uint64_t>(scalarOf<Box>(operands[0]).bits);
    auto const lanes = sizeof(Box::bits) == 4 ? bits | (bits << 32U) : bits;
    return { .result = V128 { .lanes = { lanes, lanes } }, .trap = std::nullopt };
}

template <typename Box>
Outcome canonicalized(std::span<V128 const> operands)
{
    auto const value = scalarOf<Box>(operands[0]);
    return { .result =
                 vectorOf(numerics::isNan(value) ? Box { numerics::FloatFormat<Box>::CanonicalNan } : value),
             .trap = std::nullopt };
}

template <typename Box>
Outcome canonicalizedLanes(std::span<V128 const> operands)
{
    constexpr auto LaneBits = static_cast<unsigned>(sizeof(Box::bits) * 8);
    auto result = V128 {};
    for (auto const index: std::views::iota(0U, 128U / LaneBits))
    {
        auto const word = index * LaneBits / 64;
        auto const shift = (index * LaneBits) % 64;
        auto const mask = LaneBits == 64 ? ~uint64_t { 0 } : (uint64_t { 1 } << LaneBits) - 1;
        auto const lane = Box { static_cast<decltype(Box::bits)>((operands[0].lanes[word] >> shift) & mask) };
        auto const kept = numerics::isNan(lane) ? Box { numerics::FloatFormat<Box>::CanonicalNan } : lane;
        result.lanes[word] |= uint64_t { kept.bits } << shift;
    }
    return { .result = result, .trap = std::nullopt };
}

/// A SIMD operation's reference: the kernel of the instruction SimdOperations.def generated it from.
template <Operation Of>
Outcome simd(std::span<V128 const> operands)
{
    auto const opcode = *isoline::compiler::intermediate::generatedFromOf(Of);
    switch (numerics::simdShape(opcode))
    {
        case numerics::SimdShape::Unary:
            return { .result = numerics::simdUnaryKernel(opcode)(operands[0]), .trap = std::nullopt };
        case numerics::SimdShape::Binary:
            return { .result = numerics::simdBinaryKernel(opcode)(operands[0], operands[1]),
                     .trap = std::nullopt };
        default: break;
    }
    FAIL("no kernel shape for a vector float operation");
    return {};
}

/// Every float operation with a meaning of its own (a relaxed one's are checked by choice, below).
constexpr auto FloatRows = std::to_array<FloatRow>({
    FloatRow { Operation::F32Const, { Kind::F32 }, 1, 32, &identity<F32> },
    FloatRow { Operation::F64Const, { Kind::F64 }, 1, 64, &identity<F64> },
    FloatRow { Operation::I32ReinterpretF32, { Kind::F32 }, 1, 32, &identity<I32> },
    FloatRow { Operation::I64ReinterpretF64, { Kind::F64 }, 1, 64, &identity<I64> },
    FloatRow { Operation::F32ReinterpretI32, { Kind::I32 }, 1, 32, &identity<F32> },
    FloatRow { Operation::F64ReinterpretI64, { Kind::I64 }, 1, 64, &identity<F64> },
    FloatRow { Operation::F32Abs, { Kind::F32 }, 1, 32, &unary<F32, &numerics::fabs<F32>> },
    FloatRow { Operation::F32Neg, { Kind::F32 }, 1, 32, &unary<F32, &numerics::fneg<F32>> },
    FloatRow { Operation::F32Sqrt, { Kind::F32 }, 1, 32, &unary<F32, &numerics::sqrt<F32>> },
    FloatRow { Operation::F32Ceil, { Kind::F32 }, 1, 32, &unary<F32, &numerics::ceil<F32>> },
    FloatRow { Operation::F32Floor, { Kind::F32 }, 1, 32, &unary<F32, &numerics::floor<F32>> },
    FloatRow { Operation::F32Trunc, { Kind::F32 }, 1, 32, &unary<F32, &numerics::trunc<F32>> },
    FloatRow { Operation::F32Nearest, { Kind::F32 }, 1, 32, &unary<F32, &numerics::nearest<F32>> },
    FloatRow {
        Operation::F32Copysign, { Kind::F32, Kind::F32 }, 2, 32, &binary<F32, &numerics::copysign<F32>> },
    FloatRow { Operation::F32Add, { Kind::F32, Kind::F32 }, 2, 32, &binary<F32, &numerics::fadd<F32>> },
    FloatRow { Operation::F32Sub, { Kind::F32, Kind::F32 }, 2, 32, &binary<F32, &numerics::fsub<F32>> },
    FloatRow { Operation::F32Mul, { Kind::F32, Kind::F32 }, 2, 32, &binary<F32, &numerics::fmul<F32>> },
    FloatRow { Operation::F32Div, { Kind::F32, Kind::F32 }, 2, 32, &binary<F32, &numerics::fdiv<F32>> },
    FloatRow { Operation::F32Min, { Kind::F32, Kind::F32 }, 2, 32, &binary<F32, &numerics::fmin<F32>> },
    FloatRow { Operation::F32Max, { Kind::F32, Kind::F32 }, 2, 32, &binary<F32, &numerics::fmax<F32>> },
    FloatRow { Operation::F32Eq, { Kind::F32, Kind::F32 }, 2, 32, &comparison<F32, &numerics::feq<F32>> },
    FloatRow { Operation::F32Ne, { Kind::F32, Kind::F32 }, 2, 32, &comparison<F32, &numerics::fne<F32>> },
    FloatRow { Operation::F32Lt, { Kind::F32, Kind::F32 }, 2, 32, &comparison<F32, &numerics::flt<F32>> },
    FloatRow { Operation::F32Gt, { Kind::F32, Kind::F32 }, 2, 32, &comparison<F32, &numerics::fgt<F32>> },
    FloatRow { Operation::F32Le, { Kind::F32, Kind::F32 }, 2, 32, &comparison<F32, &numerics::fle<F32>> },
    FloatRow { Operation::F32Ge, { Kind::F32, Kind::F32 }, 2, 32, &comparison<F32, &numerics::fge<F32>> },
    FloatRow { Operation::F64Abs, { Kind::F64 }, 1, 64, &unary<F64, &numerics::fabs<F64>> },
    FloatRow { Operation::F64Neg, { Kind::F64 }, 1, 64, &unary<F64, &numerics::fneg<F64>> },
    FloatRow { Operation::F64Sqrt, { Kind::F64 }, 1, 64, &unary<F64, &numerics::sqrt<F64>> },
    FloatRow { Operation::F64Ceil, { Kind::F64 }, 1, 64, &unary<F64, &numerics::ceil<F64>> },
    FloatRow { Operation::F64Floor, { Kind::F64 }, 1, 64, &unary<F64, &numerics::floor<F64>> },
    FloatRow { Operation::F64Trunc, { Kind::F64 }, 1, 64, &unary<F64, &numerics::trunc<F64>> },
    FloatRow { Operation::F64Nearest, { Kind::F64 }, 1, 64, &unary<F64, &numerics::nearest<F64>> },
    FloatRow {
        Operation::F64Copysign, { Kind::F64, Kind::F64 }, 2, 64, &binary<F64, &numerics::copysign<F64>> },
    FloatRow { Operation::F64Add, { Kind::F64, Kind::F64 }, 2, 64, &binary<F64, &numerics::fadd<F64>> },
    FloatRow { Operation::F64Sub, { Kind::F64, Kind::F64 }, 2, 64, &binary<F64, &numerics::fsub<F64>> },
    FloatRow { Operation::F64Mul, { Kind::F64, Kind::F64 }, 2, 64, &binary<F64, &numerics::fmul<F64>> },
    FloatRow { Operation::F64Div, { Kind::F64, Kind::F64 }, 2, 64, &binary<F64, &numerics::fdiv<F64>> },
    FloatRow { Operation::F64Min, { Kind::F64, Kind::F64 }, 2, 64, &binary<F64, &numerics::fmin<F64>> },
    FloatRow { Operation::F64Max, { Kind::F64, Kind::F64 }, 2, 64, &binary<F64, &numerics::fmax<F64>> },
    FloatRow { Operation::F64Eq, { Kind::F64, Kind::F64 }, 2, 64, &comparison<F64, &numerics::feq<F64>> },
    FloatRow { Operation::F64Ne, { Kind::F64, Kind::F64 }, 2, 64, &comparison<F64, &numerics::fne<F64>> },
    FloatRow { Operation::F64Lt, { Kind::F64, Kind::F64 }, 2, 64, &comparison<F64, &numerics::flt<F64>> },
    FloatRow { Operation::F64Gt, { Kind::F64, Kind::F64 }, 2, 64, &comparison<F64, &numerics::fgt<F64>> },
    FloatRow { Operation::F64Le, { Kind::F64, Kind::F64 }, 2, 64, &comparison<F64, &numerics::fle<F64>> },
    FloatRow { Operation::F64Ge, { Kind::F64, Kind::F64 }, 2, 64, &comparison<F64, &numerics::fge<F64>> },
    FloatRow { Operation::F32ConvertI32S,
               { Kind::I32 },
               1,
               32,
               &conversion<F32, I32, &numerics::convert<F32, int32_t, I32>> },
    FloatRow { Operation::F32ConvertI32U,
               { Kind::I32 },
               1,
               32,
               &conversion<F32, I32, &numerics::convert<F32, uint32_t, I32>> },
    FloatRow { Operation::F32ConvertI64S,
               { Kind::I64 },
               1,
               32,
               &conversion<F32, I64, &numerics::convert<F32, int64_t, I64>> },
    FloatRow { Operation::F32ConvertI64U,
               { Kind::I64 },
               1,
               32,
               &conversion<F32, I64, &numerics::convert<F32, uint64_t, I64>> },
    FloatRow { Operation::F64ConvertI32S,
               { Kind::I32 },
               1,
               64,
               &conversion<F64, I32, &numerics::convert<F64, int32_t, I32>> },
    FloatRow { Operation::F64ConvertI32U,
               { Kind::I32 },
               1,
               64,
               &conversion<F64, I32, &numerics::convert<F64, uint32_t, I32>> },
    FloatRow { Operation::F64ConvertI64S,
               { Kind::I64 },
               1,
               64,
               &conversion<F64, I64, &numerics::convert<F64, int64_t, I64>> },
    FloatRow { Operation::F64ConvertI64U,
               { Kind::I64 },
               1,
               64,
               &conversion<F64, I64, &numerics::convert<F64, uint64_t, I64>> },
    FloatRow { Operation::F32DemoteF64, { Kind::F64 }, 1, 32, &conversion<F32, F64, &numerics::demote> },
    FloatRow { Operation::F64PromoteF32, { Kind::F32 }, 1, 64, &conversion<F64, F32, &numerics::promote> },
    FloatRow { Operation::I32TruncF32S, { Kind::F32 }, 1, 32, &checkedTruncation<I32, int32_t, F32> },
    FloatRow { Operation::I32TruncSatF32S,
               { Kind::F32 },
               1,
               32,
               &conversion<I32, F32, &numerics::truncSaturating<I32, int32_t, F32>> },
    FloatRow { Operation::I32TruncF32U, { Kind::F32 }, 1, 32, &checkedTruncation<I32, uint32_t, F32> },
    FloatRow { Operation::I32TruncSatF32U,
               { Kind::F32 },
               1,
               32,
               &conversion<I32, F32, &numerics::truncSaturating<I32, uint32_t, F32>> },
    FloatRow { Operation::I32TruncF64S, { Kind::F64 }, 1, 32, &checkedTruncation<I32, int32_t, F64> },
    FloatRow { Operation::I32TruncSatF64S,
               { Kind::F64 },
               1,
               32,
               &conversion<I32, F64, &numerics::truncSaturating<I32, int32_t, F64>> },
    FloatRow { Operation::I32TruncF64U, { Kind::F64 }, 1, 32, &checkedTruncation<I32, uint32_t, F64> },
    FloatRow { Operation::I32TruncSatF64U,
               { Kind::F64 },
               1,
               32,
               &conversion<I32, F64, &numerics::truncSaturating<I32, uint32_t, F64>> },
    FloatRow { Operation::I64TruncF32S, { Kind::F32 }, 1, 32, &checkedTruncation<I64, int64_t, F32> },
    FloatRow { Operation::I64TruncSatF32S,
               { Kind::F32 },
               1,
               32,
               &conversion<I64, F32, &numerics::truncSaturating<I64, int64_t, F32>> },
    FloatRow { Operation::I64TruncF32U, { Kind::F32 }, 1, 32, &checkedTruncation<I64, uint64_t, F32> },
    FloatRow { Operation::I64TruncSatF32U,
               { Kind::F32 },
               1,
               32,
               &conversion<I64, F32, &numerics::truncSaturating<I64, uint64_t, F32>> },
    FloatRow { Operation::I64TruncF64S, { Kind::F64 }, 1, 32, &checkedTruncation<I64, int64_t, F64> },
    FloatRow { Operation::I64TruncSatF64S,
               { Kind::F64 },
               1,
               32,
               &conversion<I64, F64, &numerics::truncSaturating<I64, int64_t, F64>> },
    FloatRow { Operation::I64TruncF64U, { Kind::F64 }, 1, 32, &checkedTruncation<I64, uint64_t, F64> },
    FloatRow { Operation::I64TruncSatF64U,
               { Kind::F64 },
               1,
               32,
               &conversion<I64, F64, &numerics::truncSaturating<I64, uint64_t, F64>> },
    FloatRow { Operation::CanonicalizeNan, { Kind::F32 }, 1, 32, &canonicalized<F32> },
    FloatRow { Operation::CanonicalizeNanVector, { Kind::V32 }, 1, 32, &canonicalizedLanes<F32> },
    FloatRow { Operation::F32x4Abs, { Kind::V32 }, 1, 32, &simd<Operation::F32x4Abs> },
    FloatRow { Operation::F32x4Splat, { Kind::F32 }, 1, 32, &splat<F32> },
    FloatRow { Operation::F64x2Splat, { Kind::F64 }, 1, 64, &splat<F64> },
    FloatRow { Operation::F32x4Neg, { Kind::V32 }, 1, 32, &simd<Operation::F32x4Neg> },
    FloatRow { Operation::F32x4Sqrt, { Kind::V32 }, 1, 32, &simd<Operation::F32x4Sqrt> },
    FloatRow { Operation::F32x4Ceil, { Kind::V32 }, 1, 32, &simd<Operation::F32x4Ceil> },
    FloatRow { Operation::F32x4Floor, { Kind::V32 }, 1, 32, &simd<Operation::F32x4Floor> },
    FloatRow { Operation::F32x4Trunc, { Kind::V32 }, 1, 32, &simd<Operation::F32x4Trunc> },
    FloatRow { Operation::F32x4Nearest, { Kind::V32 }, 1, 32, &simd<Operation::F32x4Nearest> },
    FloatRow { Operation::F32x4Add, { Kind::V32, Kind::V32 }, 2, 32, &simd<Operation::F32x4Add> },
    FloatRow { Operation::F32x4Sub, { Kind::V32, Kind::V32 }, 2, 32, &simd<Operation::F32x4Sub> },
    FloatRow { Operation::F32x4Mul, { Kind::V32, Kind::V32 }, 2, 32, &simd<Operation::F32x4Mul> },
    FloatRow { Operation::F32x4Div, { Kind::V32, Kind::V32 }, 2, 32, &simd<Operation::F32x4Div> },
    FloatRow { Operation::F32x4Min, { Kind::V32, Kind::V32 }, 2, 32, &simd<Operation::F32x4Min> },
    FloatRow { Operation::F32x4Max, { Kind::V32, Kind::V32 }, 2, 32, &simd<Operation::F32x4Max> },
    FloatRow { Operation::F32x4Pmin, { Kind::V32, Kind::V32 }, 2, 32, &simd<Operation::F32x4Pmin> },
    FloatRow { Operation::F32x4Pmax, { Kind::V32, Kind::V32 }, 2, 32, &simd<Operation::F32x4Pmax> },
    FloatRow { Operation::F32x4Eq, { Kind::V32, Kind::V32 }, 2, 32, &simd<Operation::F32x4Eq> },
    FloatRow { Operation::F32x4Ne, { Kind::V32, Kind::V32 }, 2, 32, &simd<Operation::F32x4Ne> },
    FloatRow { Operation::F32x4Lt, { Kind::V32, Kind::V32 }, 2, 32, &simd<Operation::F32x4Lt> },
    FloatRow { Operation::F32x4Gt, { Kind::V32, Kind::V32 }, 2, 32, &simd<Operation::F32x4Gt> },
    FloatRow { Operation::F32x4Le, { Kind::V32, Kind::V32 }, 2, 32, &simd<Operation::F32x4Le> },
    FloatRow { Operation::F32x4Ge, { Kind::V32, Kind::V32 }, 2, 32, &simd<Operation::F32x4Ge> },
    FloatRow { Operation::F64x2Abs, { Kind::V64 }, 1, 64, &simd<Operation::F64x2Abs> },
    FloatRow { Operation::F64x2Neg, { Kind::V64 }, 1, 64, &simd<Operation::F64x2Neg> },
    FloatRow { Operation::F64x2Sqrt, { Kind::V64 }, 1, 64, &simd<Operation::F64x2Sqrt> },
    FloatRow { Operation::F64x2Ceil, { Kind::V64 }, 1, 64, &simd<Operation::F64x2Ceil> },
    FloatRow { Operation::F64x2Floor, { Kind::V64 }, 1, 64, &simd<Operation::F64x2Floor> },
    FloatRow { Operation::F64x2Trunc, { Kind::V64 }, 1, 64, &simd<Operation::F64x2Trunc> },
    FloatRow { Operation::F64x2Nearest, { Kind::V64 }, 1, 64, &simd<Operation::F64x2Nearest> },
    FloatRow { Operation::F64x2Add, { Kind::V64, Kind::V64 }, 2, 64, &simd<Operation::F64x2Add> },
    FloatRow { Operation::F64x2Sub, { Kind::V64, Kind::V64 }, 2, 64, &simd<Operation::F64x2Sub> },
    FloatRow { Operation::F64x2Mul, { Kind::V64, Kind::V64 }, 2, 64, &simd<Operation::F64x2Mul> },
    FloatRow { Operation::F64x2Div, { Kind::V64, Kind::V64 }, 2, 64, &simd<Operation::F64x2Div> },
    FloatRow { Operation::F64x2Min, { Kind::V64, Kind::V64 }, 2, 64, &simd<Operation::F64x2Min> },
    FloatRow { Operation::F64x2Max, { Kind::V64, Kind::V64 }, 2, 64, &simd<Operation::F64x2Max> },
    FloatRow { Operation::F64x2Pmin, { Kind::V64, Kind::V64 }, 2, 64, &simd<Operation::F64x2Pmin> },
    FloatRow { Operation::F64x2Pmax, { Kind::V64, Kind::V64 }, 2, 64, &simd<Operation::F64x2Pmax> },
    FloatRow { Operation::F64x2Eq, { Kind::V64, Kind::V64 }, 2, 64, &simd<Operation::F64x2Eq> },
    FloatRow { Operation::F64x2Ne, { Kind::V64, Kind::V64 }, 2, 64, &simd<Operation::F64x2Ne> },
    FloatRow { Operation::F64x2Lt, { Kind::V64, Kind::V64 }, 2, 64, &simd<Operation::F64x2Lt> },
    FloatRow { Operation::F64x2Gt, { Kind::V64, Kind::V64 }, 2, 64, &simd<Operation::F64x2Gt> },
    FloatRow { Operation::F64x2Le, { Kind::V64, Kind::V64 }, 2, 64, &simd<Operation::F64x2Le> },
    FloatRow { Operation::F64x2Ge, { Kind::V64, Kind::V64 }, 2, 64, &simd<Operation::F64x2Ge> },
    FloatRow { Operation::F32x4ConvertI32x4S, { Kind::VI32 }, 1, 32, &simd<Operation::F32x4ConvertI32x4S> },
    FloatRow { Operation::F32x4ConvertI32x4U, { Kind::VI32 }, 1, 32, &simd<Operation::F32x4ConvertI32x4U> },
    FloatRow {
        Operation::F64x2ConvertLowI32x4S, { Kind::VI32 }, 1, 64, &simd<Operation::F64x2ConvertLowI32x4S> },
    FloatRow {
        Operation::F64x2ConvertLowI32x4U, { Kind::VI32 }, 1, 64, &simd<Operation::F64x2ConvertLowI32x4U> },
    FloatRow { Operation::I32x4TruncSatF32x4S, { Kind::V32 }, 1, 32, &simd<Operation::I32x4TruncSatF32x4S> },
    FloatRow { Operation::I32x4TruncSatF32x4U, { Kind::V32 }, 1, 32, &simd<Operation::I32x4TruncSatF32x4U> },
    FloatRow {
        Operation::I32x4TruncSatF64x2SZero, { Kind::V64 }, 1, 32, &simd<Operation::I32x4TruncSatF64x2SZero> },
    FloatRow {
        Operation::I32x4TruncSatF64x2UZero, { Kind::V64 }, 1, 32, &simd<Operation::I32x4TruncSatF64x2UZero> },
    FloatRow {
        Operation::F32x4DemoteF64x2Zero, { Kind::V64 }, 1, 32, &simd<Operation::F32x4DemoteF64x2Zero> },
    FloatRow {
        Operation::F64x2PromoteLowF32x4, { Kind::V32 }, 1, 64, &simd<Operation::F64x2PromoteLowF32x4> },
});

/// The f32 edge set: ±0, ±inf, quiet and signalling NaNs of both signs and several payloads, subnormals, the
/// least normals, small integers and halves, the greatest finite values, and every f32 truncation bound ±1
/// ulp.
std::vector<uint64_t> f32EdgeSet()
{
    auto values = std::vector<uint64_t> {
        0x0000'0000, 0x8000'0000, 0x7F80'0000, 0xFF80'0000, 0x7FC0'0000, 0xFFC0'0000, 0x7FC0'0001,
        0x7FFF'FFFF, 0x7F80'0001, 0xFFA0'0000, 0x7FBF'FFFF, 0x0000'0001, 0x8000'0001, 0x007F'FFFF,
        0x0080'0000, 0x8080'0000, 0x3F80'0000, 0xBF80'0000, 0x3F00'0000, 0xBF00'0000, 0x3FC0'0000,
        0x4020'0000, 0xC020'0000, 0x7F7F'FFFF, 0xFF7F'FFFF, 0x4B80'0001, 0x3EFF'FFFF,
    };
    for (auto const& row: isoline::compiler::intermediate::TruncationBoundTable)
        if (row.lower <= 0xFFFF'FFFF)
            for (auto const bound: { row.lower, row.upper })
                for (auto const value: { bound - 1, bound, bound + 1 })
                    values.push_back(value);
    return values;
}

/// The f64 edge set, as f32EdgeSet()'s.
std::vector<uint64_t> f64EdgeSet()
{
    auto values = std::vector<uint64_t> {
        0x0000'0000'0000'0000, 0x8000'0000'0000'0000, 0x7FF0'0000'0000'0000, 0xFFF0'0000'0000'0000,
        0x7FF8'0000'0000'0000, 0xFFF8'0000'0000'0000, 0x7FF8'0000'0000'0001, 0x7FFF'FFFF'FFFF'FFFF,
        0x7FF0'0000'0000'0001, 0xFFF4'0000'0000'0000, 0x0000'0000'0000'0001, 0x8000'0000'0000'0001,
        0x000F'FFFF'FFFF'FFFF, 0x0010'0000'0000'0000, 0x3FF0'0000'0000'0000, 0xBFF0'0000'0000'0000,
        0x3FE0'0000'0000'0000, 0xBFE0'0000'0000'0000, 0x3FF8'0000'0000'0000, 0x4004'0000'0000'0000,
        0x7FEF'FFFF'FFFF'FFFF, 0xFFEF'FFFF'FFFF'FFFF, 0x4330'0000'0000'0001, 0x47EF'FFFF'E000'0000,
        0x47EF'FFFF'F000'0000, 0x36A0'0000'0000'0000,
    };
    for (auto const& row: isoline::compiler::intermediate::TruncationBoundTable)
        if (row.lower > 0xFFFF'FFFF)
            for (auto const bound: { row.lower, row.upper })
                for (auto const value: { bound - 1, bound, bound + 1 })
                    values.push_back(value);
    return values;
}

/// The integer edge set of a conversion's source: 0, ±1, the extremes, and the values around float precision.
std::vector<uint64_t> integerEdgeSet(uint8_t width)
{
    auto values =
        std::vector<uint64_t> { 0, 1, 0x7FFF'FFFF, 0x8000'0000, 0xFFFF'FFFF, 0x0100'0001, 0x00FF'FFFF };
    if (width == 64)
        for (auto const value: std::initializer_list<uint64_t> { 0x8000'0000'0000'0000,
                                                                 0x7FFF'FFFF'FFFF'FFFF,
                                                                 ~uint64_t { 0 },
                                                                 0x0020'0000'0000'0001,
                                                                 0xFFFF'FFFF'0000'0000,
                                                                 0x8000'0000'0000'0401 })
            values.push_back(value);
    else
        values.push_back(0x8000'0001);
    return values;
}

/// The scalar values a check draws for an operand of @p kind.
std::vector<uint64_t> scalarsOf(Kind kind)
{
    switch (kind)
    {
        case Kind::F32:
        case Kind::V32: return f32EdgeSet();
        case Kind::F64:
        case Kind::V64: return f64EdgeSet();
        case Kind::I32:
        case Kind::VI32: return integerEdgeSet(32);
        case Kind::I64: return integerEdgeSet(64);
    }
    return {};
}

/// The values of an operand of @p kind: a scalar's edge set (a 32-bit one's register with junk above it), or
/// vectors of its lanes, each lane's value walking the edge set at its own stride so that every value meets
/// several others.
std::vector<V128> valuesOf(Kind kind)
{
    auto const scalars = scalarsOf(kind);
    auto values = std::vector<V128> {};
    if (widthOf(kind) < 128)
    {
        auto const junk = widthOf(kind) == 32 ? uint64_t { 0xDEAD'BEEF'0000'0000 } : uint64_t { 0 };
        for (auto const scalar: scalars)
            values.push_back(V128 { .lanes = { junk | scalar, 0 } });
        return values;
    }
    auto const laneBits = kind == Kind::V64 ? 64U : 32U;
    auto const count = scalars.size();
    for (auto const index: std::views::iota(std::size_t { 0 }, count))
    {
        auto vector = V128 {};
        for (auto const lane: std::views::iota(0U, 128U / laneBits))
        {
            auto const scalar = scalars[(index + std::size_t { (lane * 7U) + (lane * lane) }) % count];
            vector.lanes[lane * laneBits / 64] |= scalar << ((lane * laneBits) % 64);
        }
        values.push_back(vector);
    }
    return values;
}

/// @p vector as a meaning's value of @p width bits.
BitVector bitsOf(V128 vector, uint8_t width)
{
    auto const mask = [](uint8_t bits) {
        return bits >= 64 ? ~uint64_t { 0 } : (uint64_t { 1 } << bits) - 1;
    };
    return BitVector { .low = vector.lanes[0] & mask(width),
                       .high = width > 64 ? vector.lanes[1] & mask(static_cast<uint8_t>(width - 64)) : 0,
                       .width = width };
}

/// What @p meaning computes of @p variables: its trap, the first condition that holds, else its result.
Outcome outcomeOf(OperationMeaning const& meaning, Variables const& variables)
{
    auto const holds = [&](std::optional<uint16_t> node) {
        return node.has_value() && evaluateWithKernels(meaning.nodes, *node, variables).low != 0;
    };
    if (holds(meaning.trapsWhen))
        return { .result = {}, .trap = meaning.trap };
    if (holds(meaning.secondTrapsWhen))
        return { .result = {}, .trap = meaning.secondTrap };
    auto const value = evaluateWithKernels(meaning.nodes, *meaning.result, variables);
    return { .result = V128 { .lanes = { value.low, value.high } }, .trap = std::nullopt };
}

/// Whether the lane of @p laneBits at @p index of @p value is a NaN.
bool isNanLane(BitVector value, unsigned index, uint8_t laneBits)
{
    auto const word = index * laneBits >= 64 ? value.high : value.low;
    auto const shift = (index * laneBits) % 64;
    auto const lane = laneBits == 64 ? word : (word >> shift) & 0xFFFF'FFFF;
    return laneBits == 64 ? numerics::isNan(F64 { lane })
                          : numerics::isNan(F32 { static_cast<uint32_t>(lane) });
}

/// @p value with the lane at @p index xored with @p bits.
BitVector withLaneXored(BitVector value, unsigned index, uint8_t laneBits, uint64_t bits)
{
    auto const shift = (index * laneBits) % 64;
    if (index * laneBits >= 64)
        value.high ^= bits << shift;
    else
        value.low ^= bits << shift;
    return value;
}

/// Checks @p meaning's result @p actual against the reference @p expected under its NanRule; for AnyNan also
/// that its predicate allows every NaN in place of a NaN lane, and no other change of a lane that is no NaN.
/// @return Whether they agree.
bool agrees(OperationMeaning const& meaning,
            Variables variables,
            BitVector actual,
            BitVector expected,
            uint8_t laneBits)
{
    if (meaning.nanRule != NanRule::AnyNan)
        return actual == expected;
    auto const accepts = [&](BitVector result) {
        variables[operationResultVariable()] = result;
        return evaluateWithKernels(meaning.nodes, *meaning.accepts, variables).low == 1;
    };
    if (!accepts(actual) || !accepts(expected))
        return false;
    auto const lanes = static_cast<unsigned>(expected.width / laneBits);
    auto const signAndPayload = (uint64_t { 1 } << (laneBits - 1U)) | 1U;
    for (auto const lane: std::views::iota(0U, lanes))
    {
        auto const nan = isNanLane(expected, lane, laneBits);
        // Another NaN (its sign flipped, a payload bit set) is allowed in a NaN lane; a lane that is no NaN
        // changed in its low bit is not.
        auto const changed = withLaneXored(expected, lane, laneBits, nan ? signAndPayload : 1U);
        auto const other =
            nan && isNanLane(changed, lane, laneBits) ? changed : withLaneXored(expected, lane, laneBits, 1U);
        if (accepts(other) != (nan && isNanLane(other, lane, laneBits)))
            return false;
    }
    return true;
}

/// The variables of @p row's operands @p operands.
Variables variablesOf(FloatRow const& row, std::span<V128 const> operands)
{
    auto variables = Variables {};
    if (row.operation == Operation::F32Const || row.operation == Operation::F64Const)
        variables[operationVariableOf(ImmediateField::Value)] = bitsOf(operands[0], 64);
    for (auto const operand: std::views::iota(0U, unsigned { row.operandCount }))
        variables[operationVariableOf(operand)] = bitsOf(operands[operand], 128);
    variables[operationTypeVariableOf(0)] = BitVector { .low = std::to_underlying(Type::F32), .width = 8 };
    variables[operationVariableOf(ImmediateField::Lanes)] =
        BitVector { .low = std::to_underlying(Type::F32), .width = 8 };
    return variables;
}

/// The width of @p meaning's result.
uint8_t resultWidthOf(OperationMeaning const& meaning)
{
    return meaning.nodes[*meaning.result].width;
}

/// Checks @p meaning against @p reference on every combination of @p row's operands' values.
/// @return How many combinations disagree.
unsigned disagreements(OperationMeaning const& meaning, FloatRow const& row, Reference reference)
{
    auto const first = valuesOf(row.operands[0]);
    auto const second = row.operandCount > 1 ? valuesOf(row.operands[1]) : std::vector<V128> { V128 {} };
    auto const third = row.operandCount > 2 ? valuesOf(row.operands[2]) : std::vector<V128> { V128 {} };
    auto const width = resultWidthOf(meaning);
    auto failures = 0U;
    for (auto const& a: first)
        for (auto const& b: second)
            for (auto const index:
                 std::views::iota(std::size_t { 0 }, row.operandCount > 2 ? std::size_t { 4 } : 1))
            {
                auto const& c =
                    third[((index * 5) + static_cast<std::size_t>(&b - second.data())) % third.size()];
                auto const operands = std::array { a, b, c };
                auto const variables = variablesOf(row, operands);
                auto const expected = reference(operands);
                auto const actual = outcomeOf(meaning, variables);
                auto const agreed = expected.trap == actual.trap
                                    && (expected.trap.has_value()
                                        || agrees(meaning,
                                                  variables,
                                                  bitsOf(actual.result, width),
                                                  bitsOf(expected.result, width),
                                                  row.laneBits));
                if (!agreed && failures++ < 4)
                {
                    CAPTURE(a.lanes[0], a.lanes[1], b.lanes[0], b.lanes[1], c.lanes[0]);
                    CAPTURE(actual.result.lanes[0],
                            actual.result.lanes[1],
                            expected.result.lanes[0],
                            expected.result.lanes[1],
                            actual.trap.has_value(),
                            expected.trap.has_value());
                    CHECK(agreed);
                }
            }
    return failures;
}

/// Whether @p row is a float operation: one whose operands or result are floats or float lanes, by its name.
bool isFloatOperation(isoline::compiler::intermediate::OperationRow const& row)
{
    auto const text = row.text;
    return text.starts_with("f32") || text.starts_with("f64") || text.contains("_f32")
           || text.contains("_f64") || text.starts_with("canonicalize_nan");
}

/// The relaxed instruction whose choices @p operation computes: its deterministic or its production
/// operation.
std::optional<Opcode> relaxedOpcodeOf(Operation operation)
{
    for (auto const& row: isoline::compiler::translation::RelaxedTranslationTable)
        if (row.deterministic == operation || row.production == operation)
            return row.opcode;
    return std::nullopt;
}

} // namespace

TEST_CASE("OperationMeanings.everyFloatOperationAgreesWithNumerics")
{
    for (auto const& row: FloatRows)
    {
        auto const meaning = meaningOf(row.operation);
        CAPTURE(isoline::compiler::intermediate::nameOf(row.operation));
        REQUIRE(meaning.has_value());
        CHECK(disagreements(*meaning, row, row.reference) == 0);
    }
    // canonicalizeNan of an f64, and canonicalizeNanVector of f64 lanes: the type and the lanes immediate
    // select.
    auto const f64Row = FloatRow { Operation::CanonicalizeNan, { Kind::F64 }, 1, 64, &canonicalized<F64> };
    auto const meaning = *meaningOf(Operation::CanonicalizeNan);
    for (auto const& value: valuesOf(Kind::F64))
    {
        auto variables = variablesOf(f64Row, std::array { value });
        variables[operationTypeVariableOf(0)] =
            BitVector { .low = std::to_underlying(Type::F64), .width = 8 };
        CHECK(bitsOf(outcomeOf(meaning, variables).result, 64)
              == bitsOf(canonicalized<F64>(std::array { value }).result, 64));
    }
    auto const vectorMeaning = *meaningOf(Operation::CanonicalizeNanVector);
    for (auto const& value: valuesOf(Kind::V64))
    {
        auto variables = variablesOf(f64Row, std::array { value });
        variables[operationVariableOf(ImmediateField::Lanes)] =
            BitVector { .low = std::to_underlying(Type::F64), .width = 8 };
        CHECK(bitsOf(outcomeOf(vectorMeaning, variables).result, 128)
              == bitsOf(canonicalizedLanes<F64>(std::array { value }).result, 128));
    }
}

TEST_CASE("OperationMeanings.everyRelaxedFloatChoiceAgreesWithNumerics")
{
    using isoline::compiler::intermediate::RelaxedOperationMeaningTable;
    auto checked = 0U;
    for (auto const& relaxed: RelaxedOperationMeaningTable)
    {
        auto const& meaning = relaxed.meaning;
        auto const text = isoline::compiler::intermediate::nameOf(meaning.operation);
        auto const opcode = relaxedOpcodeOf(meaning.operation);
        if (!opcode || !(text.starts_with("f32x4.") || text.starts_with("f64x2.")))
            continue;
        ++checked;
        CAPTURE(text, relaxed.choice);
        auto const lanes = text.starts_with("f64x2.") ? Kind::V64 : Kind::V32;
        auto const ternary = text.contains("madd") || text.contains("multiply_add");
        auto const row = FloatRow { meaning.operation,
                                    { lanes, lanes, lanes },
                                    ternary ? uint8_t { 3 } : uint8_t { 2 },
                                    lanes == Kind::V64 ? uint8_t { 64 } : uint8_t { 32 },
                                    nullptr };
        auto const first = valuesOf(lanes);
        auto failures = 0U;
        for (auto const& a: first)
            for (auto const index: std::views::iota(std::size_t { 0 }, first.size()))
            {
                auto const operands = std::array { a, first[index], first[((index * 3) + 1) % first.size()] };
                auto const variables = variablesOf(row, operands);
                auto const expected = numerics::evaluateRelaxed(
                    *opcode, relaxed.choice, std::span(operands).first(row.operandCount));
                auto const actual = outcomeOf(meaning, variables);
                if (!agrees(
                        meaning, variables, bitsOf(actual.result, 128), bitsOf(expected, 128), row.laneBits)
                    && failures++ < 4)
                {
                    CAPTURE(a.lanes[0], a.lanes[1], operands[1].lanes[0], operands[1].lanes[1]);
                    FAIL_CHECK("disagrees with numerics::evaluateRelaxed()");
                }
            }
        CHECK(failures == 0);
    }
    // madd, nmadd, min and max at both widths: their deterministic rows' one choice and their production
    // rows'.
    CHECK(checked == 2 * ((2 * (1 + 2)) + (2 * (1 + 4))));
}

TEST_CASE("OperationMeanings.everyRelaxedTruncationChoiceAgreesWithNumerics")
{
    // A relaxed truncation's rows, bit for bit: its deterministic row at choice 0 (trunc_sat), its production
    // row at choices 0 and 1 (NaN and out of range the indefinite), as numerics::evaluateRelaxed() computes
    // them.
    using isoline::compiler::intermediate::RelaxedOperationMeaningTable;
    auto checked = 0U;
    for (auto const& relaxed: RelaxedOperationMeaningTable)
    {
        auto const& meaning = relaxed.meaning;
        auto const text = isoline::compiler::intermediate::nameOf(meaning.operation);
        if (!text.contains("relaxed_trunc"))
            continue;
        ++checked;
        CAPTURE(text, relaxed.choice);
        auto const opcode = relaxedOpcodeOf(meaning.operation);
        REQUIRE(opcode.has_value());
        CHECK(meaning.nanRule == NanRule::Exact);
        auto const lanes = text.contains("_f64x2") ? Kind::V64 : Kind::V32;
        auto const row = FloatRow { meaning.operation, { lanes, lanes, lanes }, 1, 32, nullptr };
        auto failures = 0U;
        for (auto const& value: valuesOf(lanes))
        {
            auto const operands = std::array { value };
            auto const expected = numerics::evaluateRelaxed(*opcode, relaxed.choice, operands);
            auto const actual = outcomeOf(meaning, variablesOf(row, operands));
            if (bitsOf(actual.result, 128) != bitsOf(expected, 128) && failures++ < 4)
            {
                CAPTURE(value.lanes[0], value.lanes[1], actual.result.lanes[0], actual.result.lanes[1]);
                FAIL_CHECK("disagrees with numerics::evaluateRelaxed()");
            }
        }
        CHECK(failures == 0);
    }
    // Four operators: a deterministic row and two production rows each.
    CHECK(checked == 4 * (1 + 2));

    // Every choice either target's production rows take (x86_64/RelaxedChoices.hpp,
    // arm64/RelaxedChoices.hpp).
    using isoline::compiler::intermediate::relaxedMeaningOf;
    for (auto const operation: { Operation::I32x4RelaxedTruncF32x4SProduction,
                                 Operation::I32x4RelaxedTruncF32x4UProduction,
                                 Operation::I32x4RelaxedTruncF64x2SZeroProduction,
                                 Operation::I32x4RelaxedTruncF64x2UZeroProduction })
        for (auto const choice: { uint8_t { 0 }, uint8_t { 1 } })
            CHECK(relaxedMeaningOf(operation, choice).has_value());
}

TEST_CASE("OperationMeanings.truncationTrapIsTheBounds")
{
    // A checked truncation's trap conditions read only its operand's bits: evaluate() (no kernels) decides
    // them, at build time too, and they are TruncationBoundTable's open interval, a NaN first.
    using isoline::compiler::intermediate::TruncationBoundTable;
    static constexpr auto Row = *meaningOf(Operation::I32TruncF32S);
    static constexpr auto TrapsAt = [](uint64_t bits) {
        auto variables = Variables {};
        variables[operationVariableOf(0)] = BitVector { .low = bits, .width = 64 };
        auto const nan = isoline::compiler::machine::evaluate(Row.nodes, *Row.trapsWhen, variables).low;
        auto const outside =
            isoline::compiler::machine::evaluate(Row.nodes, *Row.secondTrapsWhen, variables).low;
        return (nan << 1U) | outside;
    };
    STATIC_REQUIRE(TrapsAt(0x4F00'0000) == 1);        // 2^31: overflow
    STATIC_REQUIRE(TrapsAt(0x4EFF'FFFF) == 0);        // the f32 below 2^31
    STATIC_REQUIRE(TrapsAt(0xCF00'0000) == 0);        // -2^31
    STATIC_REQUIRE(TrapsAt(0xCF00'0001) == 1);        // the f32 below -2^31
    STATIC_REQUIRE((TrapsAt(0x7FC0'0000) & 2U) != 0); // a NaN: invalid conversion
    STATIC_REQUIRE(Row.trap == TrapCode::InvalidConversionToInteger);
    STATIC_REQUIRE(Row.secondTrap == TrapCode::IntegerOverflow);

    for (auto const& bounds: TruncationBoundTable)
    {
        auto const meaning = *meaningOf(bounds.operation);
        CAPTURE(isoline::compiler::intermediate::nameOf(bounds.operation));
        auto const width = bounds.lower > 0xFFFF'FFFF ? 64U : 32U;
        auto const signBit = uint64_t { 1 } << (width - 1U);
        auto const exponentAllOnes =
            width == 32 ? uint64_t { 0x7F80'0000 } : uint64_t { 0x7FF0'0000'0000'0000 };
        auto const trapOf = [&](uint64_t bits) -> std::optional<TrapCode> {
            auto variables = Variables {};
            variables[operationVariableOf(0)] = BitVector { .low = bits, .width = 64 };
            auto const holds = [&](uint16_t node) {
                return isoline::compiler::machine::evaluate(meaning.nodes, node, variables).low != 0;
            };
            if (holds(*meaning.trapsWhen))
                return meaning.trap;
            if (holds(*meaning.secondTrapsWhen))
                return meaning.secondTrap;
            return std::nullopt;
        };
        // The bounds trap, the values one ulp inside them do not; one ulp beyond them traps too.
        CHECK(trapOf(bounds.lower) == TrapCode::IntegerOverflow);
        CHECK(trapOf(bounds.upper) == TrapCode::IntegerOverflow);
        CHECK(trapOf(bounds.lower - 1) == std::nullopt);
        CHECK(trapOf(bounds.upper - 1) == std::nullopt);
        CHECK(trapOf(bounds.lower + 1) == TrapCode::IntegerOverflow);
        CHECK(trapOf(bounds.upper + 1) == TrapCode::IntegerOverflow);
        // ±0 converts; ±inf overflow; every NaN, quiet or signalling, of either sign, is an invalid
        // conversion.
        CHECK(trapOf(0) == std::nullopt);
        CHECK(trapOf(signBit) == std::nullopt);
        CHECK(trapOf(exponentAllOnes) == TrapCode::IntegerOverflow);
        CHECK(trapOf(signBit | exponentAllOnes) == TrapCode::IntegerOverflow);
        for (auto const payload: { uint64_t { 1 }, signBit >> 1U, (signBit >> 1U) | 1U, exponentAllOnes - 1 })
        {
            auto const mantissa = payload & ~exponentAllOnes & ~signBit;
            if (mantissa == 0)
                continue;
            CHECK(trapOf(exponentAllOnes | mantissa) == TrapCode::InvalidConversionToInteger);
            CHECK(trapOf(signBit | exponentAllOnes | mantissa) == TrapCode::InvalidConversionToInteger);
        }
    }
}

TEST_CASE("OperationMeanings.everyFloatOperationHasAMeaning")
{
    using isoline::compiler::intermediate::relaxedMeaningOf;
    auto floatOperations = 0U;
    for (auto const& row: isoline::compiler::intermediate::OperationTable)
    {
        if (!isFloatOperation(row))
            continue;
        CAPTURE(row.text);
        if (auto const opcode = relaxedOpcodeOf(row.operation))
        {
            // A relaxed operation has a row per choice, its deterministic one at the text's profile's choice.
            auto const choices = numerics::relaxedChoiceCount(*opcode);
            auto const found =
                std::ranges::count_if(std::views::iota(uint8_t { 0 }, choices), [&](uint8_t choice) {
                    return relaxedMeaningOf(row.operation, choice).has_value();
                });
            CHECK(found >= 1);
            CHECK_FALSE(meaningOf(row.operation).has_value());
            continue;
        }
        ++floatOperations;
        CHECK(meaningOf(row.operation).has_value());
        CHECK(std::ranges::find(FloatRows, row.operation, &FloatRow::operation) != FloatRows.end());
    }
    // The table above checks each of them, and nothing else.
    CHECK(floatOperations == FloatRows.size());
}
