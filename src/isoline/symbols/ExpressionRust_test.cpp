// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <bit>
#include <cmath>
#include <concepts>
#include <cstdint>
#include <expected>
#include <format>
#include <fstream>
#include <functional>
#include <map>
#include <ranges>
#include <sstream>
#include <string>
#include <string_view>
#include <variant>

#include <isoline/symbols/Expression.hpp>
#include <isoline/symbols/detail/ExpressionNumber.hpp>
#include <isoline/symbols/detail/ExpressionParser.hpp>
#include <isoline/symbols/detail/ExpressionRust.hpp>
#include <isoline/symbols/detail/ExpressionTree.hpp>

using namespace isoline::symbols;
using namespace isoline::symbols::detail;
using Code = ExpressionErrorCode;

namespace
{

using Variables = std::map<std::string, Number, std::less<>>;

/// What Rust makes of an expression without `&&` and `||`.
[[nodiscard]] std::expected<Number, ExpressionError> evaluate(ExpressionTree const& tree,
                                                              Variables const& variables,
                                                              uint32_t addressBits = 32)
{
    auto reading = RustReading { tree, addressBits };
    auto index = NodeIndex { 0 };
    for (auto const& node: tree.nodes)
    {
        if (auto const* const name = std::get_if<NameNode>(&node.content))
        {
            auto const found = variables.find(name->name);
            REQUIRE(found != variables.end());
            reading.set(index, found->second);
        }
        else if (auto const* const truth = std::get_if<BoolNode>(&node.content))
            reading.set(index, truth->isTrue);
        else if (auto const computed = reading.compute(index); !computed)
            return std::unexpected { computed.error() };
        ++index;
    }
    return reading.numberOf(index - 1);
}

/// A number of the type `u8` or alike.
[[nodiscard]] Number numberOf(std::string_view type, uint64_t bits)
{
    struct TypeRow
    {
        std::string_view type;
        Number (*make)(uint64_t);
    };
    constexpr auto Types = std::to_array<TypeRow>({
        { .type = "bool", .make = [](uint64_t value) -> Number { return value != 0; } },
        { .type = "i8", .make = [](uint64_t value) -> Number { return static_cast<int8_t>(value); } },
        { .type = "u8", .make = [](uint64_t value) -> Number { return static_cast<uint8_t>(value); } },
        { .type = "i16", .make = [](uint64_t value) -> Number { return static_cast<int16_t>(value); } },
        { .type = "u16", .make = [](uint64_t value) -> Number { return static_cast<uint16_t>(value); } },
        { .type = "i32", .make = [](uint64_t value) -> Number { return static_cast<int32_t>(value); } },
        { .type = "u32", .make = [](uint64_t value) -> Number { return static_cast<uint32_t>(value); } },
        { .type = "i64", .make = [](uint64_t value) -> Number { return std::bit_cast<int64_t>(value); } },
        { .type = "u64", .make = [](uint64_t value) -> Number { return value; } },
        { .type = "f32",
          .make = [](uint64_t value) -> Number {
              return std::bit_cast<float>(static_cast<uint32_t>(value));
          } },
        { .type = "f64", .make = [](uint64_t value) -> Number { return std::bit_cast<double>(value); } },
    });
    auto const row = std::ranges::find(Types, type, &TypeRow::type);
    REQUIRE(row != Types.end());
    return row->make(bits);
}

/// Whether two numbers have one type and one value; a NaN is like another.
[[nodiscard]] bool isSame(Number const& left, Number const& right)
{
    return std::visit(
        [&]<typename Type>(Type value) {
            auto const* const other = std::get_if<Type>(&right);
            if constexpr (std::floating_point<Type>)
                if (other != nullptr && std::isnan(value) && std::isnan(*other))
                    return true;
            return other != nullptr && value == *other;
        },
        left);
}

} // namespace

TEST_CASE("ExpressionRust.agreesWithTheCompiler")
{
    // Rows of a type, the bits and an expression, which rustc and the program that it made have written:
    // `panic` where that has no result, `refused` where the compiler has none, and `let` for a variable.
    auto file = std::ifstream { ISOLINE_SOURCE_DIR "/src/isoline/symbols/testing/RustExpressions.txt" };
    REQUIRE(file.is_open());
    auto variables = Variables {};
    auto compared = 0;
    for (auto line = std::string {}; std::getline(file, line);)
    {
        if (line.starts_with('#'))
            continue;
        auto stream = std::istringstream { line };
        auto type = std::string {};
        std::getline(stream, type, '|');
        auto const isVariable = type == "let";
        if (isVariable)
            std::getline(stream, type, '|');
        auto bits = std::string {};
        std::getline(stream, bits, '|');
        auto text = std::string {};
        std::getline(stream, text);
        if (isVariable)
        {
            variables.emplace(text, numberOf(type, std::stoull(bits, nullptr, 16)));
            continue;
        }
        INFO(line);
        auto const tree = parseExpression(text);
        REQUIRE(tree.has_value());
        auto const result = evaluate(*tree, variables);
        INFO((result ? std::string { "a result" } : describe(result.error(), text)));
        auto const hasResult = type != "refused" && type != "panic";
        REQUIRE(result.has_value() == hasResult);
        if (hasResult)
            CHECK(isSame(*result, numberOf(type, std::stoull(bits, nullptr, 16))));
        else if (type == "panic")
            CHECK((result.error().code == Code::Overflow || result.error().code == Code::ShiftOutOfRange
                   || result.error().code == Code::DivisionByZero));
        ++compared;
    }
    CHECK(compared > 4000);
}

TEST_CASE("ExpressionRust.aNodeThatIsNoNumberHasNone")
{
    auto const tree = parseExpression("name + 1");
    REQUIRE(tree.has_value());
    auto reading = RustReading { *tree, 32 };
    for (auto const node: { NodeIndex { 0 }, NodeIndex { 1 }, NodeIndex { 2 } })
        CHECK(reading.compute(node).has_value());
    CHECK(reading.numberOf(0).error().code == Code::NoNumber);
    CHECK(reading.numberOf(1) == Number { int32_t { 1 } });
    CHECK(reading.numberOf(2).error().code == Code::NoNumber);
}

TEST_CASE("ExpressionRust.saysWhatDoesNotFit")
{
    auto const variables = Variables { { "byte", uint8_t { 200 } },
                                       { "half", uint16_t { 1 } },
                                       { "neg", int32_t { -1 } },
                                       { "ratio", 0.5F },
                                       { "yes", true },
                                       { "p", Address { 16 } } };
    struct ErrorRow
    {
        std::string_view text;
        Code code;
        std::string_view part;
        std::string_view detail;
    };
    for (auto const& row: std::to_array<ErrorRow>({
             { "byte == half", Code::MixedTypes, "byte == half", "`u8` and `u16`" },
             { "byte == 256", Code::NumberTooLarge, "256", "it is no `u8`" },
             { "byte == 1 + (2 << 1) + 300", Code::NumberTooLarge, "300", "it is no `u8`" },
             { "byte == 300 + 1", Code::NumberTooLarge, "300", "it is no `u8`" },
             { "p << 1", Code::PointerArithmetic, "p << 1", "an element is written `p[1]`" },
             { "1 + p", Code::PointerArithmetic, "1 + p", "an element is written `p[1]`" },
             { "byte << p", Code::PointerArithmetic, "byte << p", "an element is written `p[1]`" },
             { "yes << 1", Code::MixedTypes, "yes << 1", "`bool` has no `<<`" },
             { "ratio == 1", Code::MixedTypes, "1", "write a fraction, as in `1.0`" },
             { "neg == 1.0", Code::MixedTypes, "1.0", "the other side is `i32`" },
             { "1 + 1.0", Code::MixedTypes, "1 + 1.0", "write a fraction, as in `1.0`" },
             { "yes == 1", Code::MixedTypes, "1", "the other side is `bool`" },
             { "-byte", Code::MixedTypes, "-byte", "`u8` has no `-`" },
             { "yes + yes", Code::MixedTypes, "yes + yes", "`bool` has no `+`" },
             { "byte + 56", Code::Overflow, "byte + 56", "it is `u8`" },
             { "byte << 8", Code::ShiftOutOfRange, "byte << 8", "it is `u8`" },
             { "p + 1", Code::PointerArithmetic, "p + 1", "an element is written `p[1]`" },
         }))
    {
        INFO("expression: " << row.text);
        auto const tree = parseExpression(row.text);
        REQUIRE(tree.has_value());
        auto const result = evaluate(*tree, variables);
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error().code == row.code);
        CHECK(row.text.substr(result.error().offset, result.error().length) == row.part);
        CHECK(result.error().detail == row.detail);
    }
}

TEST_CASE("ExpressionRust.takesWhatCanMeanOneThingOnly")
{
    auto const variables = Variables { { "byte", uint8_t { 200 } },
                                       { "word", uint32_t { 5 } },
                                       { "quad", uint64_t { 5 } },
                                       { "p", Address { 16 } } };
    auto const textOf = [&](std::string_view text, uint32_t addressBits = 32) {
        auto const tree = parseExpression(text);
        REQUIRE(tree.has_value());
        auto const result = evaluate(*tree, variables, addressBits);
        return result ? std::format("{}", std::get<bool>(*result)) : describe(result.error(), text);
    };
    CHECK(textOf("~byte == 55") == "true");
    CHECK(textOf("byte - 100 == 'd'") == "true");
    CHECK(textOf("word == 5usize") == "true");
    CHECK(textOf("quad == 5usize", 64) == "true");
    CHECK(textOf("p == 16") == "true");
    CHECK(textOf("p != null") == "true");
}
