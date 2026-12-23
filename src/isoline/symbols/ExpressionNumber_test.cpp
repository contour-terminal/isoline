// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <format>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>

#include <isoline/symbols/Expression.hpp>
#include <isoline/symbols/detail/ExpressionNumber.hpp>
#include <isoline/symbols/detail/ExpressionOperators.hpp>

using namespace isoline::symbols;
using namespace isoline::symbols::detail;
using Code = ExpressionErrorCode;

namespace
{

constexpr auto LeastInt = std::numeric_limits<int32_t>::min();
constexpr auto LargestInt = std::numeric_limits<int32_t>::max();
constexpr auto LargestUnsignedInt = std::numeric_limits<uint32_t>::max();
constexpr auto Least = std::numeric_limits<int64_t>::min();
constexpr auto Largest = std::numeric_limits<int64_t>::max();
constexpr auto LargestUnsigned = std::numeric_limits<uint64_t>::max();

[[nodiscard]] constexpr Number i(int32_t value)
{
    return value;
}

[[nodiscard]] constexpr Number u(uint32_t value)
{
    return value;
}

[[nodiscard]] constexpr Number ll(int64_t value)
{
    return value;
}

[[nodiscard]] constexpr Number ull(uint64_t value)
{
    return value;
}

[[nodiscard]] constexpr Number at(uint64_t value)
{
    return Address { value };
}

/// A number with its type.
[[nodiscard]] std::string textOf(Number const& number)
{
    return std::visit(
        []<typename Type>(Type value) -> std::string {
            if constexpr (std::is_same_v<Type, bool>)
                return value ? "true" : "false";
            else if constexpr (std::is_same_v<Type, int32_t>)
                return std::format("{}", value);
            else if constexpr (std::is_same_v<Type, uint32_t>)
                return std::format("{}u", value);
            else if constexpr (std::is_same_v<Type, int64_t>)
                return std::format("{}ll", value);
            else if constexpr (std::is_same_v<Type, uint64_t>)
                return std::format("{}ull", value);
            else if constexpr (std::is_same_v<Type, float>)
                return std::format("{} float", value);
            else if constexpr (std::is_same_v<Type, double>)
                return std::format("{} double", value);
            else
                return std::format("at {}", value.value);
        },
        number);
}

struct ResultRow
{
    Number left;
    Operator op;
    Number right;
    std::string_view result;
};

void checkResults(std::span<ResultRow const> rows)
{
    for (auto const& row: rows)
    {
        INFO(textOf(row.left) << ' ' << rowOf(row.op).text << ' ' << textOf(row.right));
        auto const result = compute(row.op, row.left, row.right);
        REQUIRE(result.has_value());
        CHECK(textOf(*result) == row.result);
    }
}

struct ErrorRow
{
    Number left;
    Operator op;
    Number right;
    Code code;
};

void checkErrors(std::span<ErrorRow const> rows)
{
    for (auto const& row: rows)
    {
        INFO(textOf(row.left) << ' ' << rowOf(row.op).text << ' ' << textOf(row.right));
        auto const result = compute(row.op, row.left, row.right);
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error().code == row.code);
    }
}

} // namespace

TEST_CASE("ExpressionNumber.integersHaveTheTypesOfC")
{
    using enum Operator;
    checkResults(std::to_array<ResultRow>({
        { i(2), Add, i(3), "5" },
        { i(2), Subtract, i(3), "-1" },
        { i(-2), Multiply, i(3), "-6" },
        { i(-7), Divide, i(2), "-3" },
        { i(-7), Remainder, i(2), "-1" },
        { i(7), Divide, i(-2), "-3" },
        { i(7), Remainder, i(-2), "1" },
        { u(7), Divide, i(2), "3u" },
        { i(7), Remainder, u(4), "3u" },
        // The common type: the wider one, and of two alike the unsigned one.
        { i(1), Add, ll(1), "2ll" },
        { u(1), Add, ll(-2), "-1ll" },
        { u(6), Divide, ll(-2), "-3ll" },
        { u(1), Add, ull(1), "2ull" },
        { i(-1), Add, ull(3), "2ull" },
        { ll(-1), Add, ull(3), "2ull" },
        { i(-1), Add, u(3), "2u" },
        { true, Add, true, "2" },
        { true, Subtract, u(1), "0u" },
        // An unsigned one wraps at its own bits.
        { u(LargestUnsignedInt), Add, i(1), "0u" },
        { u(0), Subtract, i(1), "4294967295u" },
        { u(LargestUnsignedInt), Multiply, u(LargestUnsignedInt), "1u" },
        { u(LargestUnsignedInt), Add, ll(1), "4294967296ll" },
        { ull(LargestUnsigned), Add, i(1), "0ull" },
        { ull(0), Subtract, u(1), "18446744073709551615ull" },
        { i(6), BitAnd, i(3), "2" },
        { i(6), BitOr, u(3), "7u" },
        { i(6), BitXor, i(3), "5" },
        { i(-1), BitAnd, i(0xff), "255" },
        { i(-1), BitAnd, u(LargestUnsignedInt), "4294967295u" },
        { i(-1), BitXor, ll(0), "-1ll" },
        // Up to the last number of a type.
        { i(LargestInt - 1), Add, i(1), "2147483647" },
        { i(LeastInt + 1), Subtract, i(1), "-2147483648" },
        { i(LeastInt), Add, i(LargestInt), "-1" },
        { i(0x4000'0000), Multiply, i(-2), "-2147483648" },
        { ll(Largest), Subtract, i(0), "9223372036854775807ll" },
        { ll(int64_t { 1 } << 62U), Multiply, i(-2), "-9223372036854775808ll" },
        { i(0), Multiply, i(LeastInt), "0" },
        { i(LeastInt), Multiply, i(1), "-2147483648" },
        // A shift has the type of what is shifted.
        { i(1), ShiftLeft, ll(4), "16" },
        { i(1), ShiftLeft, i(31), "-2147483648" },
        { u(1), ShiftLeft, i(31), "2147483648u" },
        { u(3), ShiftLeft, i(31), "2147483648u" },
        { ll(1), ShiftLeft, i(40), "1099511627776ll" },
        { i(-8), ShiftRight, u(1), "-4" },
        { u(8), ShiftRight, i(1), "4u" },
        { ull(LargestUnsigned), ShiftRight, i(63), "1ull" },
        { true, ShiftLeft, i(3), "8" },
        { true, ShiftRight, i(1), "0" },
    }));
    checkErrors(std::to_array<ErrorRow>({
        { i(LargestInt), Add, i(1), Code::Overflow },
        { i(LargestInt), Add, true, Code::Overflow },
        { i(LeastInt), Add, i(-1), Code::Overflow },
        { i(LeastInt), Subtract, i(1), Code::Overflow },
        { i(0), Subtract, i(LeastInt), Code::Overflow },
        { i(LeastInt), Multiply, i(-1), Code::Overflow },
        { i(-1), Multiply, i(LeastInt), Code::Overflow },
        { i(0x1'0000), Multiply, i(0x1'0000), Code::Overflow },
        { i(LeastInt), Divide, i(-1), Code::Overflow },
        { i(LeastInt), Remainder, i(-1), Code::Overflow },
        { ll(Largest), Add, i(1), Code::Overflow },
        { ll(Least), Subtract, i(1), Code::Overflow },
        { ll(Least), Multiply, i(-1), Code::Overflow },
        { i(-1), Multiply, ll(Least), Code::Overflow },
        { ll(int64_t { 1 } << 32U), Multiply, ll(int64_t { 1 } << 31U), Code::Overflow },
        { ll(Least), Divide, i(-1), Code::Overflow },
        { i(1), Divide, i(0), Code::DivisionByZero },
        { u(1), Remainder, u(0), Code::DivisionByZero },
        { i(-1), Divide, u(0), Code::DivisionByZero },
        { i(1), Divide, false, Code::DivisionByZero },
        { i(1), ShiftLeft, i(32), Code::ShiftOutOfRange },
        { u(1), ShiftRight, i(32), Code::ShiftOutOfRange },
        { ll(1), ShiftLeft, i(64), Code::ShiftOutOfRange },
        { i(1), ShiftLeft, i(-1), Code::ShiftOutOfRange },
        { u(1), ShiftRight, ull(LargestUnsigned), Code::ShiftOutOfRange },
        { i(-6), Divide, u(2), Code::MixedSigns },
        { u(6), Remainder, i(-2), Code::MixedSigns },
        { ll(-6), Divide, ull(2), Code::MixedSigns },
    }));
    CHECK(compute(Add, i(LargestInt), i(1)).error().detail
          == "it has 32 bits, write `ll` behind a number for 64");
}

TEST_CASE("ExpressionNumber.realsAreFloatsAmongFloats")
{
    using enum Operator;
    checkResults(std::to_array<ResultRow>({
        { 1.5, Add, i(1), "2.5 double" },
        { u(3), Divide, 2.0, "1.5 double" },
        { 0.1F, Add, 0.2F, "0.3 float" },
        { 0.5F, Multiply, i(3), "1.5 float" },
        { 0.5F, Subtract, 0.25, "0.25 double" },
        { 1.5F, Divide, true, "1.5 float" },
    }));
    checkErrors(std::to_array<ErrorRow>({
        { 1.0, Divide, i(0), Code::DivisionByZero },
        { 1.0F, Divide, -0.0F, Code::DivisionByZero },
        { 1.0, Remainder, i(2), Code::NeedsInteger },
        { 1.0, BitAnd, i(2), Code::NeedsInteger },
        { i(1), ShiftLeft, 2.0, Code::NeedsInteger },
    }));
}

TEST_CASE("ExpressionNumber.areComparedByWhatTheyAre")
{
    // In each row the left one is less.
    auto const ordered = std::to_array<std::pair<Number, Number>>({
        { i(-1), i(0) },
        { ll(Least), i(-1) },
        { i(-1), ll(0) },
        { u(LargestUnsignedInt), ll(int64_t { 1 } << 32U) },
        { ll(-1), u(0) },
        { i(LargestInt), u(1U << 31U) },
        { ll(Largest), ull(uint64_t { 1 } << 63U) },
        { false, true },
        { true, i(2) },
        { i(-1), false },
        { 1.5, 2.5 },
        { 1.5F, 2.5 },
        { i(1), 1.5 },
        { i(-2), -1.5 },
        { -1.5, i(-1) },
        { -0.5, i(0) },
        { i(0), 0.5F },
        { -0x1.8p63, ll(Least) },
        { i(0), std::numeric_limits<double>::infinity() },
        { -std::numeric_limits<double>::infinity(), ll(Least) },
        { at(0), at(16) },
        { at(16), i(17) },
        { i(0), at(16) },
    });
    auto const isHeld = [](Number const& left, Operator op, Number const& right) {
        auto const result = compute(op, left, right);
        return result.has_value() && std::get<bool>(*result);
    };
    using enum Operator;
    for (auto const& [less, greater]: ordered)
    {
        INFO(textOf(less) << " < " << textOf(greater));
        CHECK(isHeld(less, Less, greater));
        CHECK(isHeld(less, LessEqual, greater));
        CHECK(isHeld(less, NotEqual, greater));
        CHECK_FALSE(isHeld(less, Equal, greater));
        CHECK_FALSE(isHeld(less, Greater, greater));
        CHECK_FALSE(isHeld(less, GreaterEqual, greater));
        CHECK(isHeld(greater, Greater, less));
        CHECK(isHeld(greater, GreaterEqual, less));
        CHECK_FALSE(isHeld(greater, Less, less));
    }

    auto const equal = std::to_array<std::pair<Number, Number>>({
        { i(5), u(5) },
        { i(5), ull(5) },
        { ll(-5), i(-5) },
        { true, i(1) },
        { i(-3), -3.0 },
        { ull(uint64_t { 1 } << 63U), 0x1p63 },
        { ll(Least), -0x1p63 },
        { 0.0, -0.0 },
        { i(0), -0.0 },
        { 0.5F, 0.5 },
        { at(0), i(0) },
        { at(16), u(16) },
        { at(16), at(16) },
    });
    for (auto const& [left, right]: equal)
    {
        INFO(textOf(left) << " == " << textOf(right));
        for (auto const op: { Equal, LessEqual, GreaterEqual })
        {
            CHECK(isHeld(left, op, right));
            CHECK(isHeld(right, op, left));
        }
        for (auto const op: { NotEqual, Less, Greater })
            CHECK_FALSE(isHeld(left, op, right));
    }

    auto const nan = Number { std::numeric_limits<double>::quiet_NaN() };
    for (auto const& other: { nan, i(1), Number { 1.0 } })
    {
        CHECK(isHeld(nan, NotEqual, other));
        CHECK(isHeld(other, NotEqual, nan));
        for (auto const op: { Equal, Less, LessEqual, Greater, GreaterEqual })
        {
            CHECK_FALSE(isHeld(nan, op, other));
            CHECK_FALSE(isHeld(other, op, nan));
        }
    }
    // The nearest float is not the double.
    CHECK(isHeld(0.1F, NotEqual, 0.1));
    CHECK(isHeld(0.1F, Equal, static_cast<double>(0.1F)));
}

TEST_CASE("ExpressionNumber.aConversionThatDecidesIsNoAnswer")
{
    using enum Operator;
    struct ConversionRow
    {
        Number left;
        Operator op;
        Number right;
        Code code;
        std::string_view detail;
    };
    // `x == -1` of the largest one is true in C, and `i < size` of -1 is false.
    for (auto const& row: std::to_array<ConversionRow>({
             { u(LargestUnsignedInt), Equal, i(-1), Code::MixedSigns, "it is 4294967295 there" },
             { i(-1), NotEqual, u(LargestUnsignedInt), Code::MixedSigns, "it is 4294967295 there" },
             { i(-1), Less, u(3), Code::MixedSigns, "it is 4294967295 there" },
             { u(3), Greater, i(-2), Code::MixedSigns, "it is 4294967294 there" },
             { ll(-1), GreaterEqual, ull(3), Code::MixedSigns, "it is 18446744073709551615 there" },
             { ll((int64_t { 1 } << 53U) + 1), Equal, 0x1p53, Code::RoundedInteger, "" },
             { i((1 << 24U) + 1), Greater, 0x1p24F, Code::RoundedInteger, "" },
             { 0x1p63, Greater, ll(Largest), Code::RoundedInteger, "" },
         }))
    {
        INFO(textOf(row.left) << ' ' << rowOf(row.op).text << ' ' << textOf(row.right));
        auto const result = compute(row.op, row.left, row.right);
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error() == NumberError { .code = row.code, .detail = std::string { row.detail } });
    }
    // Where both say the same there is one.
    checkResults(std::to_array<ResultRow>({
        { u(3), Equal, i(-1), "false" },
        { u(3), NotEqual, i(-1), "true" },
        { u(LargestUnsignedInt), Equal, ll(-1), "false" },
        { i((1 << 24U) + 1), Equal, 0x1p24, "false" },
        { i((1 << 24U) + 1), GreaterEqual, 0x1p24F, "true" },
    }));
}

TEST_CASE("ExpressionNumber.addressesAreOnlyCompared")
{
    for (auto const& row: OperatorTable)
    {
        if (row.form != OperatorForm::Infix)
            continue;
        INFO("operator: " << row.text);
        auto const isCompared = row.precedence <= rowOf(Operator::Equal).precedence;
        for (auto const& other: { i(1), at(1) })
        {
            CHECK(compute(row.op, at(8), other).has_value() == isCompared);
            CHECK(compute(row.op, other, at(8)).has_value() == isCompared);
        }
    }
    CHECK(compute(Operator::Add, at(8), i(1)).error()
          == NumberError { .code = Code::PointerArithmetic, .detail = "an element is written `p[1]`" });
    checkErrors(std::to_array<ErrorRow>({
        { at(8), Operator::Equal, i(-1), Code::NegativeAddress },
        { i(-1), Operator::NotEqual, at(8), Code::NegativeAddress },
        { at(8), Operator::Less, 1.0, Code::NeedsInteger },
    }));
}

TEST_CASE("ExpressionNumber.prefixOperators")
{
    struct PrefixRow
    {
        Operator op;
        Number operand;
        std::string_view result;
    };
    using enum Operator;
    for (auto const& row: std::to_array<PrefixRow>({
             { Not, i(0), "true" },
             { Not, i(4), "false" },
             { Not, at(0), "true" },
             { Not, 0.5, "false" },
             { Not, false, "true" },
             { Negate, i(5), "-5" },
             { Negate, ll(5), "-5ll" },
             { Negate, u(1), "4294967295u" },
             { Negate, ull(1), "18446744073709551615ull" },
             { Negate, true, "-1" },
             { Negate, 1.5, "-1.5 double" },
             { Negate, 1.5F, "-1.5 float" },
             { Complement, i(0), "-1" },
             { Complement, u(0), "4294967295u" },
             { Complement, ll(0), "-1ll" },
             { Complement, ull(0), "18446744073709551615ull" },
             { Complement, true, "-2" },
         }))
    {
        INFO(rowOf(row.op).text << ' ' << textOf(row.operand));
        auto const result = compute(row.op, row.operand);
        REQUIRE(result.has_value());
        CHECK(textOf(*result) == row.result);
    }
    CHECK(compute(Negate, i(LeastInt)).error().code == Code::Overflow);
    CHECK(compute(Negate, ll(Least)).error().code == Code::Overflow);
    CHECK(compute(Complement, 1.5).error().code == Code::NeedsInteger);
    CHECK(compute(Complement, at(1)).error().code == Code::PointerArithmetic);
    CHECK(compute(Negate, at(1)).error().code == Code::PointerArithmetic);
}

TEST_CASE("ExpressionNumber.truth")
{
    for (auto const& number:
         { i(1), i(-1), u(1), ll(-1), ull(LargestUnsigned), at(4), Number { true }, Number { 0.5F } })
        CHECK(isTrue(number));
    for (auto const& number:
         { i(0), u(0), ll(0), ull(0), at(0), Number { false }, Number { -0.0 }, Number { 0.0F } })
        CHECK_FALSE(isTrue(number));
    // As in C.
    CHECK(isTrue(std::numeric_limits<double>::quiet_NaN()));

    using enum Operator;
    checkResults(std::to_array<ResultRow>({
        { i(2), LogicalAnd, at(4), "true" },
        { i(2), LogicalAnd, i(0), "false" },
        { 0.0, LogicalOr, i(4), "true" },
        { false, LogicalOr, at(0), "false" },
    }));
}
