// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include <isoline/symbols/detail/Characters.hpp>
#include <isoline/symbols/detail/Scalar.hpp>
#include <isoline/symbols/detail/Wide.hpp>

using namespace isoline::symbols::detail;
using isoline::symbols::NumberRole;
using isoline::symbols::SourceLanguage;

namespace
{

/// The text of the bytes of @p units, as a guest's memory holds them: little-endian on any host.
template <typename Character>
[[nodiscard]] std::string shown(std::basic_string_view<Character> units, uint32_t longest = 200)
{
    auto stored = std::basic_string<Character> { units };
    if constexpr (std::endian::native == std::endian::big && sizeof(Character) > 1)
        for (auto& unit: stored)
            unit = static_cast<Character>(std::byteswap(static_cast<uint32_t>(unit))
                                          >> (8U * (sizeof(uint32_t) - sizeof(Character))));
    return stringText(std::as_bytes(std::span { stored }), sizeof(Character), longest).text;
}

} // namespace

TEST_CASE("Wide.decimal", "[symbols]")
{
    auto const ones = Wide { .low = 1 }.negated();
    CHECK(Wide {}.decimal(Signedness::Signed) == "0");
    CHECK(ones.decimal(Signedness::Signed) == "-1");
    CHECK(ones.decimal(Signedness::Unsigned) == "340282366920938463463374607431768211455");
    auto const least = Wide { .high = uint64_t { 1 } << 63U };
    CHECK(least.decimal(Signedness::Signed) == "-170141183460469231731687303715884105728");
    CHECK(least.decimal(Signedness::Unsigned) == "170141183460469231731687303715884105728");
    CHECK(Wide { .low = 1'000'000'007 }.decimal(Signedness::Unsigned) == "1000000007");
}

TEST_CASE("Wide.bits", "[symbols]")
{
    auto const ones = Wide { .low = 1 }.negated();
    CHECK(ones.lowest(0).isZero());
    CHECK(ones.lowest(64) == Wide { .low = std::numeric_limits<uint64_t>::max() });
    CHECK(ones.lowest(65) == Wide { .low = std::numeric_limits<uint64_t>::max(), .high = 1 });
    CHECK(ones.lowest(128) == ones);
    CHECK(Wide { .low = 0xfb }.extended(8, Signedness::Signed) == Wide { .low = 5 }.negated());
    CHECK(Wide { .low = 0xfb }.extended(8, Signedness::Unsigned) == Wide { .low = 0xfb });
    CHECK(Wide { .low = 0x7b }.extended(8, Signedness::Signed) == Wide { .low = 0x7b });
    CHECK(Wide::of(ones.bytes()) == ones);
    CHECK(Wide::of(Wide { .low = 0x0102, .high = 3 }.bytes()) == Wide { .low = 0x0102, .high = 3 });
    CHECK(Wide {}.negated().isZero());
}

TEST_CASE("Wide.parse", "[symbols]")
{
    auto const ones = Wide { .low = 1 }.negated();
    CHECK(Wide::parse("340282366920938463463374607431768211455", 10) == ones);
    CHECK_FALSE(Wide::parse("340282366920938463463374607431768211456", 10).has_value());
    CHECK(Wide::parse("fF", 16) == Wide { .low = 255 });
    CHECK(Wide::parse("00000000000000000000000000000000000000000000001", 16) == Wide { .low = 1 });
    CHECK_FALSE(Wide::parse("", 10).has_value());
    CHECK_FALSE(Wide::parse("1a", 10).has_value());
    CHECK_FALSE(Wide::parse("1g", 16).has_value());
}

TEST_CASE("Characters.text", "[symbols]")
{
    CHECK(characterText('A', 1) == "'A'");
    CHECK(characterText('\'', 1) == "'\\''");
    CHECK(characterText('"', 1) == "'\"'");
    CHECK(characterText('\\', 1) == "'\\\\'");
    CHECK(characterText(0, 1) == "'\\0'");
    CHECK(characterText('\n', 1) == "'\\n'");
    CHECK(characterText(0x1b, 1) == "'\\x1b'");
    CHECK(characterText(0xfb, 1) == "'\\xfb'");
    CHECK(characterText(0xe9, 2) == "'\u00e9'");
    CHECK(characterText(0x85, 2) == "'\\u0085'");
    CHECK(characterText(0xd800, 2) == "'\\ud800'");
    CHECK(characterText(0x1f600, 4) == "'\U0001f600'");
    CHECK(characterText(0x110000, 4) == "'\\U00110000'");
}

TEST_CASE("Characters.string", "[symbols]")
{
    CHECK(shown<char>("a \"b\" 'c'\n") == "a \\\"b\\\" 'c'\\n");
    CHECK(shown<char>("\xe2\x82\xac") == "\u20ac");
    // Bytes that are no UTF-8: a lone one, a cut one, one too long, a surrogate, one beyond Unicode.
    CHECK(shown<char>("\xffz") == "\\xffz");
    CHECK(shown<char>("\xe2\x82") == "\\xe2\\x82");
    CHECK(shown<char>("\xc0\x80") == "\\xc0\\x80");
    CHECK(shown<char>("\xe0\x80\x80") == "\\xe0\\x80\\x80");
    CHECK(shown<char>("\xed\xa0\x80") == "\\xed\\xa0\\x80");
    CHECK(shown<char>("\xf4\x90\x80\x80") == "\\xf4\\x90\\x80\\x80");
    CHECK(shown<char16_t>(u"\u20ac\U0001f600") == "\u20ac\U0001f600");
    CHECK(shown<char16_t>(std::u16string_view { u"\xd800z" }) == "\\ud800z");
    CHECK(shown<char32_t>(U"\U0001f600") == "\U0001f600");
    auto const three = std::string_view { "\u20ac\u20ac\u20ac" };
    auto const cut = stringText(std::as_bytes(std::span { three }), 1, 2);
    CHECK(cut.text == "\u20ac\u20ac");
    CHECK(cut.characters == 2);
}

TEST_CASE("Characters.names", "[symbols]")
{
    CHECK(shownName("std::vector<int const*>") == "std::vector<int const*>");
    CHECK(shownName("operator\"\"_\u00e9 '\\''") == "operator\"\"_\u00e9 '\\''");
    CHECK(shownName("A\xff\xc3\n") == "A\\xff\\xc3\\x0a");
    CHECK(shownName("\u0085") == "\\u0085");
    CHECK(shownName("").empty());
}

TEST_CASE("Characters.parse", "[symbols]")
{
    // What characterText() writes is read back.
    for (auto const character: { 0U, 7U, 10U, 27U, 39U, 92U, 65U, 0x80U, 0xffU })
        CHECK(parseCharacter(characterText(character, 1), 1) == character);
    for (auto const character: { 0x20acU, 0xd800U, 0x85U })
        CHECK(parseCharacter(characterText(character, 2), 2) == character);
    CHECK(parseCharacter("'\U0001f600'", 4) == 0x1f600U);
    CHECK_FALSE(parseCharacter("'\U0001f600'", 2).has_value());
    CHECK_FALSE(parseCharacter("'\u00e9'", 1).has_value());
    CHECK_FALSE(parseCharacter("'\\u0100'", 1).has_value());
    for (auto const* const text:
         { "", "'", "''", "'''", "'ab'", "'a", "a'", "'\\'", "'\\q'", "'\\x'", "'\\x123'", "'\xff'" })
        CHECK_FALSE(parseCharacter(text, 1).has_value());
}

TEST_CASE("Scalars.pointerRoleOf", "[symbols]")
{
    for (auto const* const name: { "&i32", "&mut i32", "&&u8", "&*const i32" })
        CHECK(pointerRoleOf(name) == NumberRole::Reference);
    CHECK(pointerRoleOf("alloc::boxed::Box<i32, alloc::alloc::Global>") == NumberRole::Box);
    for (auto const* const name: { "*const i32", "*mut &i32" })
        CHECK(pointerRoleOf(name) == NumberRole::RawPointer);
    for (auto const* const name: { "", "int*", "fn(i32) -> i32", "Box<i32>", "*" })
        CHECK(pointerRoleOf(name) == NumberRole::Plain);
}

TEST_CASE("Scalars.languageOf", "[symbols]")
{
    for (auto const code: { 0x01U, 0x02U, 0x04U, 0x0cU, 0x1aU, 0x1dU, 0x21U, 0x2bU, 0x2cU, 0x3aU, 0x3eU })
        CHECK(languageOf(code) == SourceLanguage::C);
    CHECK(languageOf(0x1c) == SourceLanguage::Rust);
    // Swift, Go, assembler, and numbers that are none.
    for (auto const code: { 0x1eU, 0x16U, 0x8001U, 0U, 0xffff'ffffU })
        CHECK(languageOf(code) == SourceLanguage::Unknown);
}
