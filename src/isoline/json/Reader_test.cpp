// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <limits>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/json/Limits.hpp>
#include <isoline/json/Position.hpp>
#include <isoline/json/ReadError.hpp>
#include <isoline/json/Reader.hpp>
#include <isoline/json/Value.hpp>

using isoline::json::acceptedBytes;
using isoline::json::Array;
using isoline::json::Kind;
using isoline::json::Limits;
using isoline::json::Object;
using isoline::json::Position;
using isoline::json::read;
using isoline::json::ReadError;
using isoline::json::ReadErrorCode;
using isoline::json::Value;

namespace
{

/// A text that is refused, and why.
struct Refusal
{
    std::string_view text; ///< The text.
    ReadErrorCode code;    ///< The error.
    uint32_t column;       ///< Its column in the first line.
};

/// Checks that each of @p refusals is refused as it says.
template <std::size_t Count>
void checkRefusals(std::array<Refusal, Count> const& refusals)
{
    for (auto const& [text, code, column]: refusals)
    {
        CAPTURE(text);
        auto const value = read(text);
        REQUIRE_FALSE(value.has_value());
        CHECK(messageOf(value.error().code) == messageOf(code));
        CHECK(value.error().line == 1);
        CHECK(value.error().column == column);
    }
}

/// The value of @p text, which is JSON.
Value valueOf(std::string_view text)
{
    CAPTURE(text);
    auto value = read(text);
    REQUIRE(value.has_value());
    return *std::move(value);
}

/// The bits of @p text, which is a real number.
uint64_t realBitsOf(std::string_view text)
{
    auto const value = valueOf(text);
    CAPTURE(text);
    REQUIRE(value.kind() == Kind::Real);
    return std::bit_cast<uint64_t>(*value.asReal());
}

/// @p count times @p text.
std::string repeated(std::string_view text, std::size_t count)
{
    auto result = std::string {};
    result.reserve(text.size() * count);
    for ([[maybe_unused]] auto const index: std::views::iota(std::size_t { 0 }, count))
        result += text;
    return result;
}

/// The decimal digits of @p integer / 2^@p times, every one of them.
std::string halved(std::string_view integer, std::size_t times)
{
    auto digits = std::string { integer };
    for ([[maybe_unused]] auto const step: std::views::iota(std::size_t { 0 }, times))
    {
        digits += '0';
        auto remainder = 0;
        for (auto& digit: digits)
        {
            auto const dividend = (remainder * 10) + (digit - '0');
            digit = static_cast<char>('0' + (dividend / 2));
            remainder = dividend % 2;
        }
    }
    digits.erase(0, integer.size() - 1); // A quotient below one: its integral digits are zeros.
    return digits.insert(1, ".");
}

} // namespace

TEST_CASE("Reader.literals")
{
    CHECK(valueOf("null") == Value {});
    CHECK(valueOf("true") == Value(true));
    CHECK(valueOf("false") == Value(false));
    CHECK(valueOf(" \t\r\n null \t\r\n ") == Value {});
}

TEST_CASE("Reader.arraysAndObjects")
{
    CHECK(valueOf("[]") == Value(Array {}));
    CHECK(valueOf("[ ]") == Value(Array {}));
    CHECK(valueOf("{}") == Value(Object {}));
    CHECK(valueOf("{ }") == Value(Object {}));
    CHECK(valueOf("[1,[2,[]],{\"a\":[3]},4]")
          == Value(Array { 1, Array { 2, Array {} }, Object { { "a", Array { 3 } } }, 4 }));
    CHECK(valueOf(R"({ "b" : { "c" : 1 , "d" : { } } , "a" : [ { "b" : 2 } ] , "" : null })")
          == Value(Object { { "b", Object { { "c", 1 }, { "d", Object {} } } },
                            { "a", Array { Object { { "b", 2 } } } },
                            { "", nullptr } }));
}

TEST_CASE("Reader.objectKeepsItsOrder")
{
    auto const value = valueOf(R"({"z":1,"a":2,"m":3})");
    auto names = std::string {};
    if (auto const* const object = value.asObject())
        for (auto const& member: *object)
            names += member.name;
    CHECK(names == "zam");
}

TEST_CASE("Reader.integersThatFit")
{
    CHECK(valueOf("0") == Value(0));
    CHECK(valueOf("-0") == Value(0));
    CHECK(valueOf("-1") == Value(-1));
    CHECK(valueOf("9007199254740993") == Value(int64_t { 9'007'199'254'740'993 }));
    CHECK(valueOf("9223372036854775807") == Value(std::numeric_limits<int64_t>::max()));
    CHECK(valueOf("-9223372036854775808") == Value(std::numeric_limits<int64_t>::min()));
    // Beyond int64_t, uint64_t.
    CHECK(valueOf("9223372036854775808") == Value(uint64_t { 1 } << 63U));
    CHECK(valueOf("18446744073709551615") == Value(std::numeric_limits<uint64_t>::max()));
    CHECK(valueOf("18446744073709551615").kind() == Kind::UnsignedInteger);
    CHECK(valueOf("18446744073709551615").isExact());
}

TEST_CASE("Reader.integersThatFitNothingSaySo")
{
    for (auto const& [text, nearest]: std::to_array<std::pair<std::string_view, double>>({
             { "18446744073709551616", 0x1p64 },
             { "-9223372036854775809", -0x1p63 },
             { "100000000000000000000000000001", 1e29 },
         }))
    {
        CAPTURE(text);
        auto const value = valueOf(text);
        CHECK(value.kind() == Kind::HugeInteger);
        CHECK_FALSE(value.isExact());
        CHECK(value.asReal() == std::optional { nearest });
        CHECK(value.asInteger() == std::nullopt);
        CHECK(value.asUnsigned() == std::nullopt);
        CHECK(value != Value(nearest));
    }
}

TEST_CASE("Reader.numbersWrittenAsRealOnes")
{
    CHECK(valueOf("1.0") == Value(1.0));
    CHECK(valueOf("1e3") == Value(1000.0));
    CHECK(valueOf("1E+3") == Value(1000.0));
    CHECK(valueOf("125e-3") == Value(0.125));
    CHECK(valueOf("-2.5") == Value(-2.5));
    CHECK(valueOf("1e29").isExact());
    CHECK(realBitsOf("-0.0") == std::bit_cast<uint64_t>(-0.0));
    CHECK(realBitsOf("0e99999999999999999999") == std::bit_cast<uint64_t>(0.0));
}

TEST_CASE("Reader.aRoundedRealNumberIsNoInteger")
{
    CHECK(valueOf("9007199254740993.0").asInteger() == std::nullopt);
    CHECK(valueOf("18446744073709549999.0").asUnsigned() == std::nullopt);
    CHECK(valueOf("3.0").asInteger() == std::optional<int64_t> { 3 });
    // The nearest double counts, not the text.
    CHECK(valueOf("0.99999999999999999999").asInteger() == std::optional<int64_t> { 1 });
}

TEST_CASE("Reader.everythingKeepsItsPosition")
{
    auto const value =
        valueOf(" {\n  \"a\\n\": [1, -2.5,\r\n\t\"\xC3\xA9\", null], \"b\"\n:\ntrue, \"c\": {}}");
    CHECK(value.position() == Position { .line = 1, .column = 2 });
    auto const& array = value["a\n"];
    CHECK(array.position() == Position { .line = 2, .column = 10 });
    REQUIRE(array.asArray() != nullptr);
    REQUIRE(array.asArray()->size() == 4);
    CHECK((*array.asArray())[0].position() == Position { .line = 2, .column = 11 });
    CHECK((*array.asArray())[1].position() == Position { .line = 2, .column = 14 });
    CHECK((*array.asArray())[2].position() == Position { .line = 3, .column = 2 });
    CHECK((*array.asArray())[3].position() == Position { .line = 3, .column = 8 });
    CHECK(value["b"].position() == Position { .line = 5, .column = 1 });
    CHECK(value["c"].position() == Position { .line = 5, .column = 12 });
    CHECK(value["absent"].position() == Position {});

    // A copy keeps them, and so does what is moved out of its place.
    auto copy = value;
    CHECK(copy.position() == Position { .line = 1, .column = 2 });
    CHECK(Value(value["b"]).position() == Position { .line = 5, .column = 1 });
    auto assigned = Value {};
    assigned = value["c"];
    CHECK(assigned.position() == Position { .line = 5, .column = 12 });
    auto names = std::vector<Position> {};
    for (auto const& member: *copy.asObject())
        names.push_back(member.namePosition);
    CHECK(names
          == std::vector<Position> {
              { .line = 2, .column = 3 }, { .line = 3, .column = 15 }, { .line = 5, .column = 7 } });
    CHECK(copy["a\n"].asArray()->back().position() == Position { .line = 3, .column = 8 });
    auto const moved = std::move(*copy.asObject()->find("b"));
    CHECK(moved.position() == Position { .line = 5, .column = 1 });

    // They are no part of the value.
    CHECK(moved == Value(true));
    CHECK(Value(true).position() == Position {});
}

TEST_CASE("Reader.realNumbersRoundToTheNearest")
{
    CHECK(realBitsOf("0.1") == std::bit_cast<uint64_t>(0.1));
    CHECK(realBitsOf("3.141592653589793") == std::bit_cast<uint64_t>(3.141592653589793));
    CHECK(realBitsOf("0.30000000000000004") == std::bit_cast<uint64_t>(0.30000000000000004));
    CHECK(realBitsOf("123456789012345678e-30") == std::bit_cast<uint64_t>(123456789012345678e-30));
    CHECK(realBitsOf("1.7976931348623157e308")
          == std::bit_cast<uint64_t>(std::numeric_limits<double>::max()));
    CHECK(realBitsOf("2.2250738585072014e-308")
          == std::bit_cast<uint64_t>(std::numeric_limits<double>::min()));
    // The smallest subnormal, and what is nearer to zero than to it.
    CHECK(realBitsOf("5e-324") == 1);
    CHECK(realBitsOf("2e-324") == 0);
    CHECK(realBitsOf("1e-99999999999999999999") == 0);
    // 2^53 + 1, halfway between two doubles, goes to the even one; anything above it to the other.
    CHECK(realBitsOf("9007199254740993.0") == std::bit_cast<uint64_t>(0x1p53));
    CHECK(realBitsOf("9007199254740993.0000000001") == std::bit_cast<uint64_t>(0x1p53 + 2));
    // The digit that decides may lie behind any number of others.
    auto const zeros = repeated("0", 5'000);
    CHECK(realBitsOf(std::format("9007199254740993.{}", zeros)) == std::bit_cast<uint64_t>(0x1p53));
    CHECK(realBitsOf(std::format("9007199254740993.{}1", zeros)) == std::bit_cast<uint64_t>(0x1p53 + 2));
    CHECK(realBitsOf(std::format("9007199254740993{}1e-5001", zeros)) == std::bit_cast<uint64_t>(0x1p53 + 2));
    // The point halfway between two doubles that has the most digits: exactly it, and a little more.
    auto const halfway = halved("18014398509481983", 1075);
    CHECK(realBitsOf(halfway) == 0x20'0000'0000'0000);
    CHECK(realBitsOf(halfway.substr(0, halfway.size() - 1) + "4") == 0x1F'FFFF'FFFF'FFFF);
    auto const evenHalfway = halved("18014398509481981", 1075);
    CHECK(realBitsOf(evenHalfway) == 0x1F'FFFF'FFFF'FFFE);
    CHECK(realBitsOf(evenHalfway + "0000000001") == 0x1F'FFFF'FFFF'FFFF);
    // Many digits and an exponent that cancel out.
    CHECK(realBitsOf(std::format("0.{}1e5001", zeros)) == std::bit_cast<uint64_t>(1.0));
    CHECK(realBitsOf(std::format("1{}e-5000", zeros)) == std::bit_cast<uint64_t>(1.0));
}

TEST_CASE("Reader.refusesANumberBeyondADouble")
{
    checkRefusals(std::to_array<Refusal>({
        { .text = "1e309", .code = ReadErrorCode::NumberTooLarge, .column = 1 },
        { .text = "[-1.7976931348623159e308]", .code = ReadErrorCode::NumberTooLarge, .column = 2 },
        { .text = "1e99999999999999999999", .code = ReadErrorCode::NumberTooLarge, .column = 1 },
    }));
}

TEST_CASE("Reader.refusesMalformedNumbers")
{
    checkRefusals(std::to_array<Refusal>({
        { .text = "01", .code = ReadErrorCode::InvalidNumber, .column = 2 },
        { .text = "-01", .code = ReadErrorCode::InvalidNumber, .column = 3 },
        { .text = "-x", .code = ReadErrorCode::InvalidNumber, .column = 2 },
        { .text = "1.x", .code = ReadErrorCode::InvalidNumber, .column = 3 },
        { .text = "1.e1", .code = ReadErrorCode::InvalidNumber, .column = 3 },
        { .text = "1ex", .code = ReadErrorCode::InvalidNumber, .column = 3 },
        { .text = "1e+x", .code = ReadErrorCode::InvalidNumber, .column = 4 },
        { .text = "-", .code = ReadErrorCode::UnexpectedEnd, .column = 2 },
        { .text = "1.", .code = ReadErrorCode::UnexpectedEnd, .column = 3 },
        { .text = "1e", .code = ReadErrorCode::UnexpectedEnd, .column = 3 },
        { .text = "1e-", .code = ReadErrorCode::UnexpectedEnd, .column = 4 },
        { .text = "+1", .code = ReadErrorCode::UnexpectedCharacter, .column = 1 },
        { .text = ".5", .code = ReadErrorCode::UnexpectedCharacter, .column = 1 },
        { .text = "0x10", .code = ReadErrorCode::TrailingText, .column = 2 },
        { .text = "NaN", .code = ReadErrorCode::UnexpectedCharacter, .column = 1 },
        { .text = "Infinity", .code = ReadErrorCode::UnexpectedCharacter, .column = 1 },
    }));
}

// The JSON texts of these cases are constants of their own, never raw strings within a CHECK's arguments:
// MSVC's modules build reads the escapes of a raw string in a macro's arguments, \" and \u among them.
TEST_CASE("Reader.escapes")
{
    constexpr auto Simple = std::string_view { R"("\"\\\/\b\f\n\r\t")" };
    constexpr auto Basic = std::string_view { R"("a\u0041\u00e9\u00E9\u20AC\uFFFFz")" };
    constexpr auto Nul = std::string_view { R"("\u0000")" };
    constexpr auto Edges = std::string_view { R"("\u007F\u0080\u07FF\u0800")" };
    constexpr auto Name = std::string_view { R"({"\u0061":1})" };
    CHECK(valueOf(Simple) == Value("\"\\/\b\f\n\r\t"));
    CHECK(valueOf(Basic) == Value("aA\xC3\xA9\xC3\xA9\xE2\x82\xAC\xEF\xBF\xBFz"));
    CHECK(valueOf(Nul) == Value(std::string(1, '\0')));
    CHECK(valueOf(Edges) == Value("\x7F\xC2\x80\xDF\xBF\xE0\xA0\x80"));
    CHECK(valueOf(Name) == Value(Object { { "a", 1 } }));
}

TEST_CASE("Reader.surrogatePairs")
{
    constexpr auto Grinning = std::string_view { R"("\uD83D\uDE00")" };
    constexpr auto Lowest = std::string_view { R"("\ud800\udc00")" };
    constexpr auto Highest = std::string_view { R"("\uDBFF\uDFFF")" };
    constexpr auto Around = std::string_view { R"("\uD7FF\uE000")" };
    CHECK(valueOf(Grinning) == Value("\xF0\x9F\x98\x80"));
    CHECK(valueOf(Lowest) == Value("\xF0\x90\x80\x80"));
    CHECK(valueOf(Highest) == Value("\xF4\x8F\xBF\xBF"));
    CHECK(valueOf(Around) == Value("\xED\x9F\xBF\xEE\x80\x80"));
}

TEST_CASE("Reader.refusesMalformedEscapes")
{
    checkRefusals(std::to_array<Refusal>({
        { .text = R"("a\x")", .code = ReadErrorCode::InvalidEscape, .column = 4 },
        { .text = R"("\u12G4")", .code = ReadErrorCode::InvalidEscape, .column = 6 },
        { .text = R"("\u12")", .code = ReadErrorCode::InvalidEscape, .column = 6 },
        { .text = R"("\)", .code = ReadErrorCode::UnexpectedEnd, .column = 3 },
        { .text = R"("\u12)", .code = ReadErrorCode::UnexpectedEnd, .column = 6 },
        { .text = R"("a\uD800")", .code = ReadErrorCode::LoneSurrogate, .column = 3 },
        { .text = R"("\uD800\n")", .code = ReadErrorCode::LoneSurrogate, .column = 2 },
        { .text = R"("\uD800\u0041")", .code = ReadErrorCode::LoneSurrogate, .column = 2 },
        { .text = R"("\uD800\uE000")", .code = ReadErrorCode::LoneSurrogate, .column = 2 },
        { .text = R"("\uD800\uD800")", .code = ReadErrorCode::LoneSurrogate, .column = 2 },
        { .text = R"("\uDC00\uD800")", .code = ReadErrorCode::LoneSurrogate, .column = 2 },
        { .text = R"("\uD800\u00")", .code = ReadErrorCode::InvalidEscape, .column = 12 },
    }));
}

TEST_CASE("Reader.stringsHoldAnyUtf8")
{
    // The shortest and the last sequence of each length, at every offset in a word.
    for (auto const text: { "\xC2\x80",
                            "\xDF\xBF",
                            "\xE0\xA0\x80",
                            "\xED\x9F\xBF",
                            "\xEE\x80\x80",
                            "\xEF\xBF\xBF",
                            "\xF0\x90\x80\x80",
                            "\xF1\x80\x80\x80",
                            "\xF4\x8F\xBF\xBF",
                            "\x7F",
                            " " })
        for (auto const offset: std::views::iota(0U, 17U))
        {
            auto const padded = std::format("{}{}tail", repeated("a", offset), text);
            CHECK(valueOf(std::format("\"{}\"", padded)) == Value(padded));
        }
}

TEST_CASE("Reader.refusesInvalidUtf8")
{
    for (auto const text: { "\x80",             // a continuation byte alone
                            "\xC0\x80",         // overlong
                            "\xC1\xBF",         // overlong
                            "\xC2",             // cut short by the quote
                            "\xC2\x41",         // no continuation byte
                            "\xE0\x9F\xBF",     // overlong
                            "\xE2\x82",         // cut short
                            "\xE2\x82\x41",     // no continuation byte
                            "\xED\xA0\x80",     // a surrogate
                            "\xF0\x8F\xBF\xBF", // overlong
                            "\xF4\x90\x80\x80", // beyond U+10FFFF
                            "\xF5\x80\x80\x80", // beyond U+10FFFF
                            "\xFF" })
        for (auto const offset: std::views::iota(0U, 17U))
        {
            CAPTURE(text, offset);
            auto const value = read(std::format("\"{}{}\"", repeated("a", offset), text));
            REQUIRE_FALSE(value.has_value());
            CHECK(value.error()
                  == ReadError { .line = 1, .column = offset + 2U, .code = ReadErrorCode::InvalidUtf8 });
        }
}

TEST_CASE("Reader.refusesUtf8TheTextEndsIn")
{
    checkRefusals(std::to_array<Refusal>({
        { .text = "\"\xE2", .code = ReadErrorCode::InvalidUtf8, .column = 2 },
        { .text = "\"\xE2\x82", .code = ReadErrorCode::InvalidUtf8, .column = 2 },
        { .text = "\"\xE2\x82\xAC", .code = ReadErrorCode::UnexpectedEnd, .column = 5 },
    }));
}

TEST_CASE("Reader.refusesControlCharactersInStrings")
{
    for (auto const byte: std::views::iota(0, 0x20))
        for (auto const offset: std::views::iota(0U, 9U))
        {
            auto const value =
                read(std::format("\"{}{}bcdefghi\"", repeated("a", offset), static_cast<char>(byte)));
            CAPTURE(byte, offset);
            REQUIRE_FALSE(value.has_value());
            CHECK(value.error()
                  == ReadError { .line = 1, .column = offset + 2U, .code = ReadErrorCode::ControlCharacter });
        }
}

TEST_CASE("Reader.refusesWhatIsNoJson")
{
    checkRefusals(std::to_array<Refusal>({
        { .text = "", .code = ReadErrorCode::UnexpectedEnd, .column = 1 },
        { .text = "  ", .code = ReadErrorCode::UnexpectedEnd, .column = 3 },
        { .text = "\"abc", .code = ReadErrorCode::UnexpectedEnd, .column = 5 },
        { .text = "[", .code = ReadErrorCode::UnexpectedEnd, .column = 2 },
        { .text = "[1", .code = ReadErrorCode::UnexpectedEnd, .column = 3 },
        { .text = "[1,", .code = ReadErrorCode::UnexpectedEnd, .column = 4 },
        { .text = "[1,]", .code = ReadErrorCode::UnexpectedCharacter, .column = 4 },
        { .text = "[,1]", .code = ReadErrorCode::UnexpectedCharacter, .column = 2 },
        { .text = "[1 2]", .code = ReadErrorCode::UnexpectedCharacter, .column = 4 },
        { .text = "[1}", .code = ReadErrorCode::UnexpectedCharacter, .column = 3 },
        { .text = "]", .code = ReadErrorCode::UnexpectedCharacter, .column = 1 },
        { .text = "{", .code = ReadErrorCode::UnexpectedEnd, .column = 2 },
        { .text = "{1:2}", .code = ReadErrorCode::UnexpectedCharacter, .column = 2 },
        { .text = "{\"a\"}", .code = ReadErrorCode::UnexpectedCharacter, .column = 5 },
        { .text = "{\"a\"", .code = ReadErrorCode::UnexpectedEnd, .column = 5 },
        { .text = "{\"a", .code = ReadErrorCode::UnexpectedEnd, .column = 4 },
        { .text = "{\"a\":", .code = ReadErrorCode::UnexpectedEnd, .column = 6 },
        { .text = "{\"a\":1,}", .code = ReadErrorCode::UnexpectedCharacter, .column = 8 },
        { .text = "{\"a\":1]", .code = ReadErrorCode::UnexpectedCharacter, .column = 7 },
        { .text = "tru", .code = ReadErrorCode::UnexpectedEnd, .column = 4 },
        { .text = "nul!", .code = ReadErrorCode::UnexpectedCharacter, .column = 4 },
        { .text = "True", .code = ReadErrorCode::UnexpectedCharacter, .column = 1 },
        { .text = "'a'", .code = ReadErrorCode::UnexpectedCharacter, .column = 1 },
        { .text = "/*c*/1", .code = ReadErrorCode::UnexpectedCharacter, .column = 1 },
        { .text = "\xEF\xBB\xBF"
                  "1",
          .code = ReadErrorCode::UnexpectedCharacter,
          .column = 1 },
    }));
}

TEST_CASE("Reader.refusesTrailingText")
{
    checkRefusals(std::to_array<Refusal>({
        { .text = "1 2", .code = ReadErrorCode::TrailingText, .column = 3 },
        { .text = "{} {}", .code = ReadErrorCode::TrailingText, .column = 4 },
        { .text = "[]]", .code = ReadErrorCode::TrailingText, .column = 3 },
        { .text = "nulls", .code = ReadErrorCode::TrailingText, .column = 5 },
        { .text = std::string_view("1\0", 2), .code = ReadErrorCode::TrailingText, .column = 2 },
    }));
}

TEST_CASE("Reader.refusesDuplicateNames")
{
    checkRefusals(std::to_array<Refusal>({
        { .text = R"({"a":1,"a":2})", .code = ReadErrorCode::DuplicateName, .column = 8 },
        { .text = R"({"a":1,"\u0061":2})", .code = ReadErrorCode::DuplicateName, .column = 8 },
        { .text = R"({"b":{"a":1,"c":{"a":1},"a":2},"b":1})",
          .code = ReadErrorCode::DuplicateName,
          .column = 25 },
        // Enough members that the names are sorted: the first repetition is reported.
        { .text = R"({"i":0,"h":0,"g":0,"f":0,"e":0,"d":0,"c":0,"h":0,"b":0,"a":0,"a":0,"h":0})",
          .code = ReadErrorCode::DuplicateName,
          .column = 44 },
    }));
    // One name in different objects is no repetition.
    CHECK(read(R"({"a":{"a":{"a":1}},"b":[{"a":1},{"a":1}]})").has_value());
}

TEST_CASE("Reader.theFirstRepetitionAmongManyNamesIsReported")
{
    // One name three times among so many that a sort does not keep the order of equal ones by itself.
    constexpr auto Count = 500;
    for (auto const first: std::views::iota(0, 40))
    {
        auto const second = first + 50 + (first * 7);
        auto text = std::string { "{" };
        auto expected = std::size_t { 0 };
        for (auto const index: std::views::iota(0, Count))
        {
            if (index == second)
                expected = text.size() + 1;
            auto const isRepeated = index == first || index == second || index == Count - 1;
            text += std::format("\"n{}\":0,", isRepeated ? 1000 : (index * 37) % Count);
        }
        text.back() = '}';
        CAPTURE(first, second);
        auto const value = read(text);
        REQUIRE_FALSE(value.has_value());
        CHECK(value.error()
              == ReadError { .line = 1,
                             .column = static_cast<uint32_t>(expected),
                             .code = ReadErrorCode::DuplicateName });
    }
}

TEST_CASE("Reader.objectsOfManyMembers")
{
    auto text = std::string { "{" };
    for (auto const index: std::views::iota(0, 50'000))
        text += std::format("\"name{}\":{},", index, index);
    auto const value = valueOf(text + "\"last\":1}");
    CHECK(value.asObject()->size() == 50'001);
    CHECK(value["name49999"] == Value(49'999));

    auto const repeatedLast = read(text + "\"name0\":1}");
    REQUIRE_FALSE(repeatedLast.has_value());
    CHECK(repeatedLast.error()
          == ReadError { .line = 1,
                         .column = static_cast<uint32_t>(text.size()) + 1,
                         .code = ReadErrorCode::DuplicateName });
}

TEST_CASE("Reader.reportsLineAndColumn")
{
    auto const errorOf = [](std::string_view text) {
        auto const value = read(text);
        REQUIRE_FALSE(value.has_value());
        return value.error();
    };
    CHECK(errorOf("{\n  \"a\": 1,\n  \"b\": x\n}")
          == ReadError { .line = 3, .column = 8, .code = ReadErrorCode::UnexpectedCharacter });
    CHECK(errorOf("[\r\n1,\r\n?]")
          == ReadError { .line = 3, .column = 1, .code = ReadErrorCode::UnexpectedCharacter });
    CHECK(errorOf("[\n") == ReadError { .line = 2, .column = 1, .code = ReadErrorCode::UnexpectedEnd });
    // The column counts bytes.
    CHECK(errorOf("[\"\xC3\xA9\", ?]")
          == ReadError { .line = 1, .column = 8, .code = ReadErrorCode::UnexpectedCharacter });
    // A repeated name is found at the object's end, which may be lines later.
    CHECK(errorOf("{\"a\":1,\n \"a\":2,\n\n\"b\":3}")
          == ReadError { .line = 2, .column = 2, .code = ReadErrorCode::DuplicateName });
    CHECK(describe(errorOf("[\n ?]")) == "line 2, column 2: unexpected character");
}

TEST_CASE("Reader.depthLimit")
{
    auto const nested = [](std::size_t depth) {
        return repeated("[", depth) + repeated("]", depth);
    };
    CHECK(read(nested(128)).has_value());
    auto const tooDeep = read(nested(129));
    REQUIRE_FALSE(tooDeep.has_value());
    CHECK(tooDeep.error() == ReadError { .line = 1, .column = 129, .code = ReadErrorCode::TooDeep });

    // Objects count alike, and what is closed no longer counts.
    CHECK(read(repeated("{\"a\":", 128) + "1" + repeated("}", 128)).has_value());
    CHECK(read(repeated("[{\"a\":", 64) + "[" + repeated("}]", 64)).error().code == ReadErrorCode::TooDeep);
    CHECK(read("[[1],[2],[3]]", { .maxDepth = 2 }).has_value());
    CHECK(read("1", { .maxDepth = 0 }).has_value());
    CHECK(read("[]", { .maxDepth = 0 }).error().code == ReadErrorCode::TooDeep);
}

TEST_CASE("Reader.anyDepthACallerAllows")
{
    constexpr auto Depth = std::size_t { 300'000 };
    auto const value =
        read(repeated("[{\"a\":", Depth / 2) + "1" + repeated("}]", Depth / 2), { .maxDepth = Depth });
    CHECK(value.has_value());
}

TEST_CASE("Reader.sizeLimit")
{
    CHECK(Limits {}.maxBytes == std::size_t { 16 } * 1024 * 1024);
    CHECK(read("[10]", { .maxBytes = 4 }).has_value());
    auto const tooLarge = read("[100]", { .maxBytes = 4 });
    REQUIRE_FALSE(tooLarge.has_value());
    CHECK(tooLarge.error() == ReadError { .line = 1, .column = 1, .code = ReadErrorCode::TooLarge });

    auto text = std::string(Limits {}.maxBytes - 1, ' ');
    text += '1';
    CHECK(read(text).has_value());
    text += ' ';
    CHECK(read(text).error().code == ReadErrorCode::TooLarge);
}

// A text whose places a Position cannot hold is refused whatever its limit.
static_assert(acceptedBytes(Limits {}) == Limits {}.maxBytes);
static_assert(acceptedBytes({ .maxBytes = std::numeric_limits<std::size_t>::max() })
              == std::numeric_limits<uint32_t>::max() - 1);

TEST_CASE("Reader.valueLimit")
{
    CHECK(Limits {}.maxValues == 1'000'000);
    auto const arrays = [](std::size_t count) {
        return "[" + repeated("[],", count - 1) + "[]]";
    };
    CHECK(read(arrays(999'999)).has_value());
    CHECK(read(arrays(1'000'000)).error().code == ReadErrorCode::TooManyValues);

    // The array counts, and so does each value in it; names do not.
    CHECK(read("[1,2]", { .maxValues = 3 }).has_value());
    CHECK(read(R"({"a":1,"b":2})", { .maxValues = 3 }).has_value());
    auto const tooMany = read("[1,2,3]", { .maxValues = 3 });
    REQUIRE_FALSE(tooMany.has_value());
    CHECK(tooMany.error() == ReadError { .line = 1, .column = 6, .code = ReadErrorCode::TooManyValues });
}

TEST_CASE("Reader.everyPrefixIsRefused")
{
    // Whatever a text is cut at, the result is an error at its end, but in the middle of a character.
    constexpr auto Text =
        std::string_view { R"({"a":[true,false,null,-1.5e+3,"\u00e9\uD83D\uDE00\n"],"b":{"c":"x"}})" };
    REQUIRE(read(Text).has_value());
    for (auto const length: std::views::iota(std::size_t { 0 }, Text.size()))
    {
        CAPTURE(length);
        CHECK_FALSE(read(Text.substr(0, length)).has_value());
    }
}

TEST_CASE("Reader.anyByteAnywhereIsSafe")
{
    // Every byte in every place of a text that has a bit of everything: a value or an error, never more.
    constexpr auto Text = std::string_view { "{\"a\":[true,-1.5e+3,\"\\u00e9\\uD83D\\uDE00\xE2\x82\xAC\"]}" };
    auto accepted = std::size_t { 0 };
    for (auto const place: std::views::iota(std::size_t { 0 }, Text.size()))
        for (auto const byte: std::views::iota(0, 256))
        {
            auto changed = std::string { Text };
            changed[place] = static_cast<char>(byte);
            accepted += read(changed).has_value() ? 1U : 0U;
        }
    CHECK(accepted > Text.size());
}
