// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory_resource>
#include <ranges>
#include <string_view>

#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/intermediate/KnownBits.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/optimization/Rewrite.hpp>

using isoline::compiler::intermediate::Builder;
using isoline::compiler::intermediate::Function;
using isoline::compiler::intermediate::KnownBitsDepth;
using isoline::compiler::intermediate::knownBitsOf;
using isoline::compiler::intermediate::Operation;
using isoline::compiler::intermediate::Type;
using isoline::compiler::intermediate::ValueId;

namespace
{
/// One function under construction, its entry taking an I32 and an I64 parameter.
struct Expressions
{
    std::pmr::monotonic_buffer_resource memory {};
    Function function { memory };
    Builder builder { function };
    ValueId i32 {}; ///< The I32 parameter: nothing known.
    ValueId i64 {}; ///< The I64 parameter: nothing known.

    Expressions()
    {
        auto const entry = builder.createBlock();
        builder.switchTo(entry);
        i32 = builder.addParameter(entry, Type::I32);
        i64 = builder.addParameter(entry, Type::I64);
    }

    /// A constant of @p type with the bits @p bits.
    ValueId constant(Type type, uint64_t bits)
    {
        return builder.emit(type == Type::I32 ? Operation::I32Const : Operation::I64Const,
                            std::array { type },
                            {},
                            std::array { bits })[0];
    }

    /// @p operation of @p type over @p left and @p right.
    ValueId binary(Operation operation, Type type, ValueId left, ValueId right)
    {
        return builder.emit(operation, std::array { type }, std::array { left, right })[0];
    }

    /// @p operation of @p type over @p left and a constant @p right of the same type.
    ValueId withConstant(Operation operation, Type type, ValueId left, uint64_t right)
    {
        return binary(operation, type, left, constant(type, right));
    }
};

/// (i rem_u (2^63 + 1)) + 2^63 over the I64 parameter: bounds of 2^63 each, whose sum is 2^64.
ValueId wrappingSum(Expressions& e)
{
    constexpr auto Half = uint64_t { 1 } << 63;
    auto const bounded = e.withConstant(Operation::I64RemU, Type::I64, e.i64, Half + 1);
    return e.withConstant(Operation::I64Add, Type::I64, bounded, Half);
}

/// (i rem_u (2^62 + 1)) * 4 over the I64 parameter: a bound of 2^62 times 4, which is 2^64.
ValueId wrappingProduct(Expressions& e)
{
    constexpr auto Quarter = uint64_t { 1 } << 62;
    auto const bounded = e.withConstant(Operation::I64RemU, Type::I64, e.i64, Quarter + 1);
    return e.withConstant(Operation::I64Mul, Type::I64, bounded, 4);
}
} // namespace

TEST_CASE("KnownBits.followsTheDefiningOperations")
{
    // Each row builds an expression over the parameters and asks for its known bits: the zeros below and the
    // bound above that its operations keep whatever the parameters hold.
    constexpr auto Ones32 = uint64_t { std::numeric_limits<uint32_t>::max() };
    constexpr auto Ones64 = std::numeric_limits<uint64_t>::max();
    struct Row
    {
        std::string_view name;
        std::function<ValueId(Expressions&)> build;
        uint8_t trailingZeros;
        uint64_t maximum;
    };
    auto const rows = std::to_array<Row>({
        { "a parameter", [](Expressions& e) { return e.i32; }, 0, Ones32 },
        { "an I64 parameter", [](Expressions& e) { return e.i64; }, 0, Ones64 },
        { "a constant", [](Expressions& e) { return e.constant(Type::I32, 24); }, 3, 24 },
        { "zero", [](Expressions& e) { return e.constant(Type::I64, 0); }, 64, 0 },
        { "an I32 constant's bits above 32 dropped",
          [](Expressions& e) { return e.constant(Type::I32, (uint64_t { 1 } << 40) | 8); },
          3,
          8 },
        { "(i << 2) & 252",
          [](Expressions& e) {
              auto const shifted = e.withConstant(Operation::I32Shl, Type::I32, e.i32, 2);
              return e.withConstant(Operation::I32And, Type::I32, shifted, 252);
          },
          2,
          252 },
        { "i << 34 shifts by 2",
          [](Expressions& e) { return e.withConstant(Operation::I32Shl, Type::I32, e.i32, 34); },
          2,
          Ones32 },
        { "i << j keeps i's zeros",
          [](Expressions& e) {
              auto const even = e.withConstant(Operation::I32Shl, Type::I32, e.i32, 1);
              return e.binary(Operation::I32Shl, Type::I32, even, e.i32);
          },
          1,
          Ones32 },
        { "(i & 15) << 2 is bounded",
          [](Expressions& e) {
              auto const low = e.withConstant(Operation::I32And, Type::I32, e.i32, 15);
              return e.withConstant(Operation::I32Shl, Type::I32, low, 2);
          },
          2,
          60 },
        { "(i & 12) >> 2",
          [](Expressions& e) {
              auto const masked = e.withConstant(Operation::I32And, Type::I32, e.i32, 12);
              return e.withConstant(Operation::I32ShrU, Type::I32, masked, 2);
          },
          0,
          3 },
        { "(i << 4) >> 1 keeps three zeros",
          [](Expressions& e) {
              auto const shifted = e.withConstant(Operation::I64Shl, Type::I64, e.i64, 4);
              return e.withConstant(Operation::I64ShrU, Type::I64, shifted, 1);
          },
          3,
          Ones64 >> 1 },
        { "i >> j",
          [](Expressions& e) { return e.binary(Operation::I32ShrU, Type::I32, e.i32, e.i32); },
          0,
          Ones32 },
        { "i rem_u 10",
          [](Expressions& e) { return e.withConstant(Operation::I32RemU, Type::I32, e.i32, 10); },
          0,
          9 },
        { "i rem_u j",
          [](Expressions& e) { return e.binary(Operation::I32RemU, Type::I32, e.i32, e.i32); },
          0,
          Ones32 },
        { "(i & 3) | 8",
          [](Expressions& e) {
              auto const low = e.withConstant(Operation::I32And, Type::I32, e.i32, 3);
              return e.withConstant(Operation::I32Or, Type::I32, low, 8);
          },
          0,
          15 },
        { "(i << 3) + (j << 2)",
          [](Expressions& e) {
              auto const octuple = e.withConstant(Operation::I32Shl, Type::I32, e.i32, 3);
              auto const quadruple = e.withConstant(Operation::I32Shl, Type::I32, e.i32, 2);
              return e.binary(Operation::I32Add, Type::I32, octuple, quadruple);
          },
          2,
          Ones32 },
        { "(i & 255) + 16",
          [](Expressions& e) {
              auto const low = e.withConstant(Operation::I32And, Type::I32, e.i32, 255);
              return e.withConstant(Operation::I32Add, Type::I32, low, 16);
          },
          0,
          271 },
        { "(i & 240) - 16",
          [](Expressions& e) {
              auto const low = e.withConstant(Operation::I32And, Type::I32, e.i32, 240);
              return e.withConstant(Operation::I32Sub, Type::I32, low, 16);
          },
          4,
          Ones32 },
        { "(i & 7) * 12",
          [](Expressions& e) {
              auto const low = e.withConstant(Operation::I32And, Type::I32, e.i32, 7);
              return e.withConstant(Operation::I32Mul, Type::I32, low, 12);
          },
          2,
          84 },
        { "i * 2^31 * 2 wraps",
          [](Expressions& e) {
              auto const high = e.withConstant(Operation::I32Mul, Type::I32, e.i32, uint64_t { 1 } << 31);
              return e.withConstant(Operation::I32Mul, Type::I32, high, 2);
          },
          32,
          0 },
        // The I64 rows whose bounds' sum or product passes 2^64: without the wrap checks it would wrap in the
        // rule's own arithmetic to 0, and i32.wrap_i64 would carry that into an I32 a br_table's guard
        // trusts.
        { "(i rem_u (2^63 + 1)) + 2^63 may wrap", [](Expressions& e) { return wrappingSum(e); }, 0, Ones64 },
        { "wrap((i rem_u (2^63 + 1)) + 2^63)",
          [](Expressions& e) {
              return e.builder.emit(
                  Operation::I32WrapI64, std::array { Type::I32 }, std::array { wrappingSum(e) })[0];
          },
          0,
          Ones32 },
        { "(i rem_u (2^62 + 1)) * 4 may wrap", [](Expressions& e) { return wrappingProduct(e); }, 2, Ones64 },
        { "wrap((i rem_u (2^62 + 1)) * 4)",
          [](Expressions& e) {
              return e.builder.emit(
                  Operation::I32WrapI64, std::array { Type::I32 }, std::array { wrappingProduct(e) })[0];
          },
          2,
          Ones32 },
        { "extend_u(i << 2)",
          [](Expressions& e) {
              auto const shifted = e.withConstant(Operation::I32Shl, Type::I32, e.i32, 2);
              return e.builder.emit(
                  Operation::I64ExtendI32U, std::array { Type::I64 }, std::array { shifted })[0];
          },
          2,
          Ones32 },
        { "wrap(i << 40)",
          [](Expressions& e) {
              auto const shifted = e.withConstant(Operation::I64Shl, Type::I64, e.i64, 40);
              return e.builder.emit(
                  Operation::I32WrapI64, std::array { Type::I32 }, std::array { shifted })[0];
          },
          32,
          0 },
        { "an operation without a rule",
          [](Expressions& e) {
              auto const shifted = e.withConstant(Operation::I32Shl, Type::I32, e.i32, 2);
              return e.builder.emit(
                  Operation::I32Rotl, std::array { Type::I32 }, std::array { shifted, shifted })[0];
          },
          0,
          Ones32 },
    });
    for (auto const& row: rows)
    {
        INFO(row.name);
        auto expressions = Expressions {};
        auto const value = row.build(expressions);
        auto const definitions =
            isoline::compiler::optimization::definitionsOf(expressions.function, expressions.memory);
        auto const known = knownBitsOf(expressions.function, definitions, value);
        CHECK(known.trailingZeros == row.trailingZeros);
        CHECK(known.maximum == row.maximum);
    }
}

TEST_CASE("KnownBits.stopsAtItsDepth")
{
    // A chain of shifts by one, each adding a zero: the walk follows KnownBitsDepth definitions, so a chain
    // one longer than that leaves its first shift unread.
    for (auto const length:
         std::to_array<uint32_t>({ KnownBitsDepth - 1, KnownBitsDepth, KnownBitsDepth + 1 }))
    {
        CAPTURE(length);
        auto expressions = Expressions {};
        auto value = expressions.i32;
        for ([[maybe_unused]] auto const step: std::views::iota(uint32_t { 0 }, length))
            value = expressions.withConstant(Operation::I32Shl, Type::I32, value, 1);
        auto const definitions =
            isoline::compiler::optimization::definitionsOf(expressions.function, expressions.memory);
        CHECK(knownBitsOf(expressions.function, definitions, value).trailingZeros
              == std::min(length, KnownBitsDepth));
    }
}
