// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <limits>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>

#include <isoline/json/Reader.hpp>
#include <isoline/json/Value.hpp>
#include <isoline/json/Writer.hpp>

using isoline::json::Array;
using isoline::json::Kind;
using isoline::json::Object;
using isoline::json::read;
using isoline::json::Value;
using isoline::json::write;

namespace
{

/// Makes values of every kind from a fixed seed.
class RandomValues
{
  public:
    /// The next value, which nests at most @p depth arrays and objects.
    Value next(std::size_t depth)
    {
        switch (below(depth == 0 ? 6 : 8))
        {
            case 0: return nullptr;
            case 1: return below(2) == 1;
            case 2: return random();
            case 3: return static_cast<int64_t>(below(1000)) - 500;
            case 4: return real();
            case 5: return text();
            case 6: {
                auto array = Array {};
                for ([[maybe_unused]] auto const index: std::views::iota(uint64_t { 0 }, below(6)))
                    array.push_back(next(depth - 1));
                return array;
            }
            default: {
                auto object = Object {};
                for ([[maybe_unused]] auto const index: std::views::iota(uint64_t { 0 }, below(12)))
                    object.set(text(), next(depth - 1));
                return object;
            }
        }
    }

    /// The next finite number, of any magnitude.
    double real()
    {
        auto const number = std::bit_cast<double>(random());
        return std::isfinite(number) ? number : 0.5;
    }

  private:
    /// The next word of a fixed sequence (splitmix64), the same on every host and run.
    uint64_t random() noexcept
    {
        _state += 0x9E37'79B9'7F4A'7C15U;
        auto word = _state;
        word = (word ^ (word >> 30U)) * 0xBF58'476D'1CE4'E5B9U;
        word = (word ^ (word >> 27U)) * 0x94D0'49BB'1331'11EBU;
        return word ^ (word >> 31U);
    }

    uint64_t below(uint64_t bound) { return random() % bound; }

    std::string text()
    {
        constexpr auto Pieces = std::to_array<std::string_view>({ "a",
                                                                  "name",
                                                                  "\"",
                                                                  "\\",
                                                                  "/",
                                                                  "\n",
                                                                  "\x01",
                                                                  "\x1F",
                                                                  "\x7F",
                                                                  "\xC3\xA9",
                                                                  "\xF0\x9F\x98\x80",
                                                                  " " });
        auto result = std::string {};
        for ([[maybe_unused]] auto const index: std::views::iota(uint64_t { 0 }, below(8)))
            result += Pieces[below(Pieces.size())];
        return result;
    }

    uint64_t _state = 17; ///< The state random() steps.
};

} // namespace

TEST_CASE("Writer.writesEachKind")
{
    CHECK(write(nullptr) == "null");
    CHECK(write(true) == "true");
    CHECK(write(false) == "false");
    CHECK(write(-12) == "-12");
    CHECK(write(std::numeric_limits<int64_t>::min()) == "-9223372036854775808");
    CHECK(write(0.1) == "0.1");
    CHECK(write("text") == R"("text")");
    CHECK(write(Array {}) == "[]");
    CHECK(write(Object {}) == "{}");
    CHECK(write(Array { 1, Array { 2, Array {} }, Object { { "a", Array { 3 } }, { "b", 4 } }, 5 })
          == R"([1,[2,[]],{"a":[3],"b":4},5])");
}

TEST_CASE("Writer.integersStayIntegers")
{
    CHECK(write(std::numeric_limits<uint64_t>::max()) == "18446744073709551615");
    // What stands for a huge integer is one, and is read as the same value.
    for (auto const* const text: { "18446744073709551616",
                                   "-9223372036854775809",
                                   "100000000000000000000000000001",
                                   "-100000000000000000000000000001" })
    {
        CAPTURE(text);
        auto const value = read(text);
        REQUIRE(value.has_value());
        CHECK(value->kind() == Kind::HugeInteger);
        CHECK(read(write(*value)) == *value);
    }
    // The largest numbers take the most digits.
    auto const largest = read("-1" + std::string(308, '0'));
    REQUIRE(largest.has_value());
    CHECK(read(write(*largest)) == *largest);
}

TEST_CASE("Writer.realNumbersStayReal")
{
    CHECK(write(1.0) == "1.0");
    CHECK(write(-0.0) == "-0.0");
    CHECK(write(1e300) == "1e+300");
    CHECK(write(std::numeric_limits<double>::infinity()) == "null");
    CHECK(write(-std::numeric_limits<double>::infinity()) == "null");
    CHECK(write(std::numeric_limits<double>::quiet_NaN()) == "null");
}

TEST_CASE("Writer.escapesWhatAStringCannotHold")
{
    // A constant of its own, not a raw string within CHECK's arguments, whose escapes MSVC's modules build
    // reads.
    constexpr auto Escaped = std::string_view { R"("\"\\/\b\f\n\r\t")" };
    CHECK(write("\"\\/\b\f\n\r\t") == Escaped);
    CHECK(write(Object { { "a\nb", 1 } }) == R"({"a\nb":1})");
    for (auto const byte: std::views::iota(0, 0x20))
        for (auto const offset: std::views::iota(std::size_t { 0 }, std::size_t { 9 }))
        {
            CAPTURE(byte, offset);
            auto const text = std::string(offset, 'a') + static_cast<char>(byte) + "tail";
            auto const written = write(text);
            CHECK(std::ranges::none_of(
                written, [](char character) { return static_cast<unsigned char>(character) < 0x20; }));
            CHECK(read(written) == Value(text));
        }
    CHECK(write(std::string_view("\0\x01\x1F\x7F", 4)) == "\"\\u0000\\u0001\\u001f\x7F\"");
}

TEST_CASE("Writer.replacesWhatIsNoUtf8")
{
    CHECK(write("a\xFFz") == "\"a\xEF\xBF\xBDz\"");
    CHECK(write("\xE2\x82") == "\"\xEF\xBF\xBD\xEF\xBF\xBD\"");
    CHECK(write("\xE2\x82\xAC") == "\"\xE2\x82\xAC\"");
    CHECK(write(Object { { "\x80", 1 } }) == "{\"\xEF\xBF\xBD\":1}");
}

TEST_CASE("Writer.readingGivesTheValueBack")
{
    auto random = RandomValues {};
    for (auto const round: std::views::iota(0, 2'000))
    {
        auto const value = random.next(5);
        auto const text = write(value);
        CAPTURE(round, text);
        auto const again = read(text);
        REQUIRE(again.has_value());
        CHECK(*again == value);
        CHECK(write(*again) == text);
    }
}

TEST_CASE("Writer.everyRealNumberComesBack")
{
    auto random = RandomValues {};
    for ([[maybe_unused]] auto const round: std::views::iota(0, 20'000))
    {
        auto const number = random.real();
        CAPTURE(number);
        // As short as can be, and with all 17 digits, which take the other ways through the reader.
        for (auto const& text: { write(number), std::format("{:.16e}", number) })
        {
            auto const again = read(text);
            REQUIRE(again.has_value());
            REQUIRE(again->kind() == Kind::Real);
            CHECK(std::bit_cast<uint64_t>(*again->asReal()) == std::bit_cast<uint64_t>(number));
        }
    }
}
