// SPDX-License-Identifier: Apache-2.0
#pragma once

// The executed SIMD cases every backend's SIMD tests run (P5b Tasks 22 and 25): every vector operation of
// SimdOperations.def of integer or float lanes, as one function each of its operands, run on vectors of edge
// lanes, its result compared with its numerics kernel (numerics/SimdKernels.hpp), lane by lane and NaN by NaN
// (P5b Decision D13). Test support.

#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/intermediate/SimdOperations.hpp>
#include <isoline/compiler/translation/VectorTranslation.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/numerics/SimdKernels.hpp>
#include <isoline/numerics/SimdShape.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::execution::testing::simd
{

using compiler::intermediate::Operation;
using compiler::intermediate::Type;
using runtime::ExecutionMode;
using runtime::F32;
using runtime::F64;
using runtime::I32;
using runtime::I64;
using runtime::V128;
using runtime::Value;

/// Which of the vector operations a case runs.
enum class Lanes : uint8_t
{
    Integer, ///< Those of integer lanes and the bitwise ones: no float in their text.
    Float,   ///< Those whose text names an f32 or f64 lane: the float arithmetic and the conversions.
};

/// One vector operation: its intermediate operation and the instruction it was generated from.
struct VectorCase
{
    Operation operation;            ///< The operation.
    isoline::binary::Opcode opcode; ///< Its instruction.
    std::string_view text;          ///< The instruction's name.
};

/// Every SIMD operation SimdOperations.def generated of @p lanes, relaxed SIMD's left out.
[[nodiscard]] inline std::vector<VectorCase> casesOf(Lanes lanes)
{
    auto cases = std::vector<VectorCase> {};
    auto const first = std::to_underlying(isoline::compiler::intermediate::FirstGeneratedVectorOperation);
    auto const last = std::to_underlying(isoline::compiler::intermediate::LastOperation);
    for (auto const index:
         std::views::iota(first, static_cast<std::remove_cvref_t<decltype(first)>>(last + 1)))
    {
        auto const operation = static_cast<Operation>(index);
        auto const opcode = isoline::compiler::intermediate::generatedFromOf(operation);
        REQUIRE(opcode.has_value());
        auto const& info = isoline::binary::opcodeInfo(*opcode);
        if (info.proposal != isoline::Feature::Simd)
            continue;
        auto const isFloat = info.text.contains("f32") || info.text.contains("f64");
        if (isFloat == (lanes == Lanes::Float))
            cases.push_back(VectorCase { .operation = operation, .opcode = *opcode, .text = info.text });
    }
    return cases;
}

/// The text format's name of @p type.
[[nodiscard]] inline std::string_view typeName(isoline::compiler::intermediate::OperandType type)
{
    using isoline::compiler::intermediate::OperandType;
    switch (type)
    {
        case OperandType::I32: return "i32";
        case OperandType::I64: return "i64";
        case OperandType::F32: return "f32";
        case OperandType::F64: return "f64";
        case OperandType::V128: return "v128";
        default: break;
    }
    FAIL("no vector operation takes a " << std::to_underlying(type));
    return "";
}

/// A module of one function per case, in order: its operands as parameters, its result returned.
[[nodiscard]] inline std::string moduleTextOf(std::span<VectorCase const> cases)
{
    auto text = std::string { "(module" };
    for (auto const& vectorCase: cases)
    {
        auto const& row = isoline::compiler::intermediate::operationRow(vectorCase.operation);
        auto params = std::string {};
        auto gets = std::string {};
        for (auto const [index, operand]: core::views::enumerate(
                 isoline::compiler::intermediate::operandSignatureRow(row.operands).fixed()))
        {
            params += std::format(" {}", typeName(operand));
            gets += std::format(" (local.get {})", index);
        }
        auto const result = vectorCase.text.ends_with("any_true") || vectorCase.text.ends_with("all_true")
                                    || vectorCase.text.ends_with("bitmask")
                                ? "i32"
                                : "v128";
        text += std::format(" (func (param{}) (result {}){} {})", params, result, gets, vectorCase.text);
    }
    return text + ")";
}

/// @p low and @p high as a vector.
[[nodiscard]] constexpr V128 vectorOf(uint64_t low, uint64_t high) noexcept
{
    return V128 { .lanes = { low, high } };
}

/// Two f32 lanes' bits as a word.
[[nodiscard]] constexpr uint64_t singles(uint32_t low, uint32_t high) noexcept
{
    return low | (uint64_t { high } << 32);
}

/// The vectors every operation runs on: zero, all ones, every lane's extremes, mixed signs, ascending bytes,
/// and float lanes of every class (zeros of both signs, infinities, quiet and signalling NaNs with payloads,
/// a subnormal, halves for rounding, values past the integer conversions' ranges).
[[nodiscard]] inline std::vector<V128> vectorsOfEdges()
{
    auto vectors = std::vector<V128> {
        vectorOf(0, 0),
        vectorOf(~uint64_t { 0 }, ~uint64_t { 0 }),
        vectorOf(0x8000'0000'0000'0000, 0x7FFF'FFFF'FFFF'FFFF),
        vectorOf(0x8080'8080'8080'8080, 0x7F7F'7F7F'7F7F'7F7F),
        vectorOf(0x8000'7FFF'0001'FFFF, 0x0080'FF7F'8001'7FFE),
        vectorOf(0x0807'0605'0403'0201, 0x100F'0E0D'0C0B'0A09),
        vectorOf(0x00FF'00FF'00FF'00FF, 0xFF00'FF00'00FF'FF00),
        vectorOf(singles(0x3FC0'0000, 0xC010'0000), singles(0x7FC0'0001, 0x8000'0000)), // 1.5, −2.25, NaN, −0
        vectorOf(singles(0x7F80'0000, 0xFF80'0000), singles(0x7F80'0001, 0x4F40'0000)), // ±∞, sNaN, 3·2^30
        vectorOf(singles(0x0000'0001, 0x3F00'0000),
                 singles(0x4020'0000, 0xC060'0000)), // subnormal, .5, 2.5, −3.5
        vectorOf(singles(0xCF00'0001, 0x4F80'0000),
                 singles(0xFFC1'2345, 0x0000'0000)),            // < −2^31, 2^32, −NaN, 0
        vectorOf(0x3FF8'0000'0000'0000, 0x8000'0000'0000'0000), // 1.5, −0
        vectorOf(0x7FF4'0000'0000'0001, 0x7FF0'0000'0000'0000), // sNaN with a payload, +∞
        vectorOf(0x4004'0000'0000'0000, 0xC00C'0000'0000'0000), // 2.5, −3.5
        vectorOf(0x41E0'0000'0000'0000, 0xC1E0'0000'0020'0000), // 2^31, just below −2^31
        vectorOf(0x0000'0000'0000'0001, 0xFFF8'0000'0000'0000), // a subnormal, −NaN
    };
    // A few of no pattern (a fixed LCG): lanes the edges do not line up.
    auto state = uint64_t { 0x9E37'79B9'7F4A'7C15 };
    auto const next = [&] {
        state = (state * 6'364'136'223'846'793'005) + 1'442'695'040'888'963'407;
        return state;
    };
    for ([[maybe_unused]] auto const index: std::views::iota(0, 4))
    {
        auto const low = next();
        vectors.push_back(vectorOf(low, next()));
    }
    return vectors;
}

/// Whether the @p bytes-byte lane of @p vector at @p index is a NaN.
[[nodiscard]] inline bool isNanLane(V128 vector, std::size_t index, Type lanes)
{
    if (lanes == Type::F32)
    {
        auto const bits = static_cast<uint32_t>(vector.lanes[index / 2] >> (32 * (index % 2)));
        return (bits & 0x7F80'0000) == 0x7F80'0000 && (bits & 0x007F'FFFF) != 0;
    }
    auto const bits = vector.lanes[index];
    return (bits & 0x7FF0'0000'0000'0000) == 0x7FF0'0000'0000'0000 && (bits & 0x000F'FFFF'FFFF'FFFF) != 0;
}

/// @p vector with lane @p index of @p lanes replaced by @p bits.
[[nodiscard]] inline V128 withLane(V128 vector, std::size_t index, Type lanes, uint64_t bits)
{
    if (lanes == Type::F64)
    {
        vector.lanes[index] = bits;
        return vector;
    }
    auto const shift = 32 * (index % 2);
    auto& word = vector.lanes[index / 2];
    word = (word & ~(uint64_t { 0xFFFF'FFFF } << shift)) | (bits << shift);
    return vector;
}

/// The bits of lane @p index of @p lanes of @p vector.
[[nodiscard]] inline uint64_t laneOf(V128 vector, std::size_t index, Type lanes)
{
    return lanes == Type::F32 ? static_cast<uint32_t>(vector.lanes[index / 2] >> (32 * (index % 2)))
                              : vector.lanes[index];
}

/// Whether @p actual is what an operation whose kernel computed @p expected may give in @p mode: equal, but
/// where the operation's NaN lanes (vectorNanLanesOf()) are concerned: a NaN lane of the kernel's is the
/// canonical NaN in Deterministic mode (canonicalizeNanVector); in Production mode the canonical NaN of
/// either sign where @p canonicalInProduction names the operation, any NaN where it does not.
[[nodiscard]] inline bool matches(V128 actual,
                                  V128 expected,
                                  Operation operation,
                                  ExecutionMode mode,
                                  std::span<Operation const> canonicalInProduction)
{
    auto const lanes = isoline::compiler::translation::vectorNanLanesOf(operation);
    if (!lanes)
        return actual == expected;
    auto const count = *lanes == Type::F32 ? std::size_t { 4 } : std::size_t { 2 };
    auto const canonical =
        *lanes == Type::F32 ? uint64_t { 0x7FC0'0000 } : uint64_t { 0x7FF8'0000'0000'0000 };
    auto const sign = *lanes == Type::F32 ? uint64_t { 0x8000'0000 } : uint64_t { 0x8000'0000'0000'0000 };
    auto const isCanonicalInProduction = std::ranges::contains(canonicalInProduction, operation);
    for (auto const index: std::views::iota(std::size_t { 0 }, count))
    {
        if (!isNanLane(expected, index, *lanes))
            continue;
        auto const actualLane = laneOf(actual, index, *lanes);
        if (mode == ExecutionMode::Deterministic)
            expected = withLane(expected, index, *lanes, canonical);
        else if (isCanonicalInProduction ? (actualLane & ~sign) == canonical
                                         : isNanLane(actual, index, *lanes))
            expected = withLane(expected, index, *lanes, actualLane);
    }
    return actual == expected;
}

/// Whether @p actual is what an operation whose kernel computed @p expected may give in @p mode: matches() of
/// no operation held to the canonical NaN in Production mode.
[[nodiscard]] inline bool matches(V128 actual, V128 expected, Operation operation, ExecutionMode mode)
{
    return matches(actual, expected, operation, mode, {});
}

/// A splat's argument for @p scalar, by the scalar type its instruction's text names.
[[nodiscard]] inline Value splatArgumentOf(std::string_view text, uint64_t scalar)
{
    if (text.starts_with("i64x2"))
        return Value { I64 { scalar } };
    if (text.starts_with("f64x2"))
        return Value { F64 { scalar } };
    if (text.starts_with("f32x4"))
        return Value { F32 { static_cast<uint32_t>(scalar) } };
    return Value { I32 { static_cast<uint32_t>(scalar) } };
}

/// A splat's vector of @p scalar, by the lane width its instruction's text names.
[[nodiscard]] inline V128 splatOf(std::string_view text, uint64_t scalar)
{
    auto const bits = [&] {
        if (text.starts_with("i8x16"))
            return 8U;
        if (text.starts_with("i16x8"))
            return 16U;
        if (text.starts_with("i32x4") || text.starts_with("f32x4"))
            return 32U;
        return 64U;
    }();
    auto const lane = bits == 64 ? scalar : scalar & ((uint64_t { 1 } << bits) - 1);
    auto word = uint64_t { 0 };
    for (auto const index: std::views::iota(0U, 64 / bits))
        word |= lane << (index * bits);
    return vectorOf(word, word);
}

/// The text's form of @p vector, for a failure's message.
[[nodiscard]] inline std::string show(V128 vector)
{
    return std::format("{:016x}:{:016x}", vector.lanes[1], vector.lanes[0]);
}

/// Every case of @p cases, compiled into @p instance in @p mode (function i the i-th case, as moduleTextOf()
/// writes them), run on every vector of edges (and every pair, and a triple per pair, a shift count or a
/// scalar of edges), each result compared with its kernel's.
/// A Production-mode NaN lane of an operation @p canonicalInProduction names must be the canonical NaN of
/// either sign (matches()).
/// @return How many calls it checked.
inline uint32_t runCasesOn(CompiledInstance& instance,
                           std::span<VectorCase const> cases,
                           ExecutionMode mode,
                           std::span<Operation const> canonicalInProduction)
{
    auto const vectors = vectorsOfEdges();
    auto const scalars = std::to_array<uint64_t>({ 0,
                                                   1,
                                                   7,
                                                   8,
                                                   15,
                                                   16,
                                                   31,
                                                   32,
                                                   33,
                                                   63,
                                                   64,
                                                   65,
                                                   0x80,
                                                   0x7FFF'FFFF,
                                                   0xFFFF'FFFF,
                                                   0x8000'0000'0000'0000,
                                                   0x3FC0'0000,
                                                   0x7FC0'0001,
                                                   0x7FF4'0000'0000'0001,
                                                   0x1234'5678'9ABC'DEF0 });
    auto checked = 0U;
    for (auto const [codeIndex, vectorCase]: core::views::enumerate(cases))
    {
        INFO(vectorCase.text);
        auto const call = [&](std::vector<Value> const& arguments) -> Value {
            auto const result = instance.call(static_cast<uint32_t>(codeIndex), arguments);
            REQUIRE(result.has_value());
            REQUIRE(result->size() == 1);
            ++checked;
            return result->front();
        };
        auto const expectVector = [&](Value const& actual, V128 expected, std::string const& operands) {
            auto const* vector = std::get_if<V128>(&actual);
            REQUIRE(vector != nullptr);
            INFO("operands " << operands << ": " << show(*vector) << ", the kernel " << show(expected));
            CHECK(matches(*vector, expected, vectorCase.operation, mode, canonicalInProduction));
        };
        switch (isoline::numerics::simdShape(vectorCase.opcode))
        {
            case isoline::numerics::SimdShape::Unary: {
                auto const kernel = isoline::numerics::simdUnaryKernel(vectorCase.opcode);
                for (auto const a: vectors)
                    expectVector(call({ a }), kernel(a), show(a));
            }
            break;
            case isoline::numerics::SimdShape::Binary: {
                auto const kernel = isoline::numerics::simdBinaryKernel(vectorCase.opcode);
                for (auto const a: vectors)
                    for (auto const b: vectors)
                        expectVector(call({ a, b }), kernel(a, b), show(a) + " " + show(b));
            }
            break;
            case isoline::numerics::SimdShape::Ternary: {
                auto const kernel = isoline::numerics::simdTernaryKernel(vectorCase.opcode);
                for (auto const [index, a]: core::views::enumerate(vectors))
                    for (auto const b: vectors)
                    {
                        auto const c = vectors[((static_cast<std::size_t>(index) * 7) + 3) % vectors.size()];
                        expectVector(
                            call({ a, b, c }), kernel(a, b, c), show(a) + " " + show(b) + " " + show(c));
                    }
            }
            break;
            case isoline::numerics::SimdShape::Test: {
                auto const kernel = isoline::numerics::simdTestKernel(vectorCase.opcode);
                for (auto const a: vectors)
                {
                    INFO("operand " << show(a));
                    CHECK(call({ a }) == Value { kernel(a) });
                }
            }
            break;
            case isoline::numerics::SimdShape::Shift: {
                auto const kernel = isoline::numerics::simdShiftKernel(vectorCase.opcode);
                for (auto const a: vectors)
                    for (auto const count: scalars)
                        expectVector(call({ a, I32 { static_cast<uint32_t>(count) } }),
                                     kernel(a, static_cast<uint32_t>(count)),
                                     show(a) + std::format(" {}", static_cast<uint32_t>(count)));
            }
            break;
            case isoline::numerics::SimdShape::Splat:
                for (auto const scalar: scalars)
                {
                    auto const argument = splatArgumentOf(vectorCase.text, scalar);
                    expectVector(
                        call({ argument }), splatOf(vectorCase.text, scalar), std::format("{:x}", scalar));
                }
                break;
            default: FAIL("no kernel of " << vectorCase.text); break;
        }
    }
    return checked;
}

/// runCasesOn() of no operation held to the canonical NaN in Production mode.
/// @return How many calls it checked.
inline uint32_t runCasesOn(CompiledInstance& instance, std::span<VectorCase const> cases, ExecutionMode mode)
{
    return runCasesOn(instance, cases, mode, {});
}

} // namespace isoline::execution::testing::simd
