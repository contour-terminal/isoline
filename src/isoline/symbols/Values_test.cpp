// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <limits>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/Expression.hpp>
#include <isoline/dwarf/testing/SectionBuilder.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/Target.hpp>
#include <isoline/symbols/detail/DwarfValue.hpp>
#include <isoline/symbols/detail/Names.hpp>
#include <isoline/symbols/detail/Place.hpp>
#include <isoline/symbols/detail/Type.hpp>
#include <isoline/symbols/testing/Description.hpp>
#include <isoline/symbols/testing/FakeGuest.hpp>
#include <isoline/symbols/testing/Stopped.hpp>

using namespace isoline::symbols;
using namespace isoline::symbols::testing;
namespace detail = isoline::symbols::detail;
namespace dwarf = isoline::dwarf;
using detail::Place;
using dwarf::At;
using dwarf::Encoding;
using dwarf::Tag;
using dwarf::testing::Bytes;

namespace
{

/// A location of pieces.
[[nodiscard]] Place pieces(std::vector<dwarf::Piece> parts)
{
    return Place::of({ .pieces = std::move(parts) });
}

/// A piece in a local.
[[nodiscard]] dwarf::Piece inLocal(uint32_t index, uint32_t bits = 0, uint32_t from = 0)
{
    return { .where = dwarf::InWasm { .space = dwarf::WasmSpace::Local, .index = index },
             .bitSize = bits,
             .bitOffset = from };
}

/// The names of a page's children.
[[nodiscard]] std::vector<std::string> namesOf(Children const& page)
{
    auto names = std::vector<std::string> {};
    for (auto const& child: page.values)
        names.push_back(child.name());
    return names;
}

using Texts = std::vector<std::string>;

} // namespace

TEST_CASE("Value.numbers", "[symbols]")
{
    auto made = Description {};
    auto const base = [&](Encoding encoding, uint64_t bytes) {
        return made.base("number", encoding, bytes);
    };
    auto const signed1 = base(Encoding::SignedChar, 1);
    auto const signed2 = base(Encoding::Signed, 2);
    auto const signed3 = base(Encoding::Signed, 3);
    auto const signed4 = base(Encoding::Signed, 4);
    auto const signed8 = base(Encoding::Signed, 8);
    auto const signed16 = base(Encoding::Signed, 16);
    auto const unsigned1 = base(Encoding::UnsignedChar, 1);
    auto const unsigned2 = base(Encoding::Unsigned, 2);
    auto const unsigned4 = base(Encoding::Unsigned, 4);
    auto const unsigned8 = base(Encoding::Unsigned, 8);
    auto const unsigned16 = base(Encoding::Unsigned, 16);
    auto const byte = base(Encoding::Unsigned, 1);
    auto const flagged = base(Encoding::Boolean, 1);
    auto const widestFlag = base(Encoding::Boolean, 16);
    auto const wideFlag = base(Encoding::Boolean, 4);
    auto const letter = made.base("char", Encoding::SignedChar, 1);
    auto const wideLetter = made.base("wchar_t", Encoding::Signed, 4);
    auto const letter16 = made.base("char16_t", Encoding::UTF, 2);
    auto const letter32 = made.base("char32_t", Encoding::UTF, 4);
    auto const tooLarge = base(Encoding::Unsigned, 17);
    auto const empty = base(Encoding::Unsigned, 0);
    auto const decimal = base(Encoding::PackedDecimal, 4);
    auto const complexNumber = base(Encoding::ComplexFloat, 8);
    auto const half = base(Encoding::Float, 2);
    auto const bigEndian = made.add(Tag::BaseType,
                                    { number(At::Encoding, std::to_underlying(Encoding::Unsigned)),
                                      number(At::ByteSize, 4),
                                      number(At::Endianity, 1) });
    auto const bits24 = made.add(Tag::BaseType,
                                 { number(At::Encoding, std::to_underlying(Encoding::Signed)),
                                   number(At::ByteSize, 4),
                                   number(At::BitSize, 24) });
    auto stopped = Stopped { made };

    struct Row
    {
        uint32_t type;
        uint64_t bits;
        std::string_view text;
    };
    auto const rows = std::to_array<Row>({
        { signed1, 0xfb, "-5 '\\xfb'" },
        { signed1, 0x7f, "127 '\\x7f'" },
        { signed2, 0x8000, "-32768" },
        { signed3, 0xffffff, "-1" },
        { signed3, 0x0affffff, "-1" },
        { signed4, 0x8000'0000, "-2147483648" },
        { signed8, 0x8000'0000'0000'0000, "-9223372036854775808" },
        { signed16, 0xffff'ffff'ffff'ffff, "18446744073709551615" },
        { unsigned1, 200, "200 '\\xc8'" },
        { unsigned2, 0xffff, "65535" },
        { unsigned4, 0xffff'ffff, "4294967295" },
        { unsigned8, 0xffff'ffff'ffff'ffff, "18446744073709551615" },
        { unsigned16, 1, "1" },
        { byte, 255, "255" },
        { flagged, 0, "false" },
        { flagged, 1, "true" },
        { flagged, 7, "7" },
        { flagged, 0x100, "false" },
        { wideFlag, 0x100, "256" },
        { letter, 65, "65 'A'" },
        { letter, 10, "10 '\\n'" },
        { letter, 0, "0 '\\0'" },
        { wideLetter, 0x20ac, "8364 '\u20ac'" },
        { letter16, 0xe9, "233 '\u00e9'" },
        { letter32, 0x1f600, "128512 '\U0001f600'" },
        { tooLarge, 1, "not available" },
        { empty, 1, "not available" },
        { decimal, 1, "not available" },
        { complexNumber, 1, "not available" },
        { half, 1, "not available" },
        { bigEndian, 1, "not available" },
        { bits24, 0x01ff'ffff, "-1" },
    });
    for (auto const& row: rows)
        CHECK(stopped.text(row.type, row.bits) == row.text);

    stopped.guest.put(0x80, 1, 8);
    stopped.guest.put(0x88, 1, 8);
    CHECK(stopped.at(widestFlag, 0x80)->text() == "18446744073709551617");
    stopped.guest.put(0x80, 0, 8);
    stopped.guest.put(0x88, 0xffff'fff0'0000'0000, 8);
    CHECK(stopped.at(signed16, 0x80)->text() == "-1267650600228229401496703205376");
    stopped.guest.put(0x80, ~uint64_t { 0 }, 8);
    stopped.guest.put(0x88, ~uint64_t { 0 }, 8);
    CHECK_FALSE(stopped.at(unsigned16, 0x80)->asSigned().has_value());
    CHECK_FALSE(stopped.at(unsigned16, 0x80)->asUnsigned().has_value());
    CHECK(stopped.at(unsigned16, 0x80)->text() == "340282366920938463463374607431768211455");
}

TEST_CASE("Value.reals", "[symbols]")
{
    auto made = Description {};
    auto const single = made.base("float", Encoding::Float, 4);
    auto const twice = made.base("double", Encoding::Float, 8);
    auto const quad = made.base("long double", Encoding::Float, 16);
    auto stopped = Stopped { made };
    auto const ofSingle = [&](float value) {
        return stopped.text(single, std::bit_cast<uint32_t>(value));
    };
    auto const ofDouble = [&](double value) {
        return stopped.text(twice, std::bit_cast<uint64_t>(value));
    };
    CHECK(ofSingle(1.5F) == "1.5");
    CHECK(ofSingle(0.1F) == "0.1");
    CHECK(ofSingle(16'777'216.0F) == "16777216");
    CHECK(ofDouble(1) == "1");
    CHECK(ofDouble(0.1) == "0.1");
    CHECK(ofDouble(-2.25) == "-2.25");
    CHECK(ofDouble(1e100) == "1e+100");
    CHECK(ofDouble(-0.0) == "-0");
    CHECK(ofDouble(std::numeric_limits<double>::infinity()) == "inf");
    CHECK(ofDouble(-std::numeric_limits<double>::infinity()) == "-inf");
    CHECK(ofDouble(std::numeric_limits<double>::quiet_NaN()) == "nan");
    CHECK(ofDouble(std::numeric_limits<double>::denorm_min()) == "5e-324");

    auto const ofQuad = [&](uint64_t high, uint64_t low) {
        stopped.guest.put(0x80, low, 8);
        stopped.guest.put(0x88, high, 8);
        return stopped.at(quad, 0x80)->text();
    };
    // As a compiler writes 1.5L, -2.0L, 0.1L, the least and the largest number.
    CHECK(ofQuad(0x3fff'8000'0000'0000, 0) == "1.5");
    CHECK(ofQuad(0xc000'0000'0000'0000, 0) == "-2");
    CHECK(ofQuad(0x3ffb'9999'9999'9999, 0x9999'9999'9999'999a) == "0x1.999999999999999999999999999ap-4");
    CHECK(ofQuad(0, 1) == "0x0.0000000000000000000000000001p-16382");
    CHECK(ofQuad(0x7ffe'ffff'ffff'ffff, ~uint64_t { 0 }) == "0x1.ffffffffffffffffffffffffffffp+16383");
    CHECK(ofQuad(0x4400'0000'0000'0000, 0) == "0x1p+1025");
    CHECK(ofQuad(0, 0) == "0");
    CHECK(ofQuad(0x8000'0000'0000'0000, 0) == "-0");
    CHECK(ofQuad(0x7fff'0000'0000'0000, 0) == "inf");
    CHECK(ofQuad(0x7fff'8000'0000'0000, 0) == "nan");
}

TEST_CASE("Value.enumerations", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    auto const byte = made.base("unsigned char", Encoding::UnsignedChar, 1);
    auto const natural = made.base("unsigned int", Encoding::Unsigned, 4);
    auto const enumeration = [&](std::initializer_list<Given> attributes,
                                 std::initializer_list<std::pair<std::string_view, int64_t>> values) {
        auto const entry = made.begin(Tag::EnumerationType, attributes);
        for (auto const& [name, value]: values)
            made.add(Tag::Enumerator, { named(name), negative(At::ConstValue, value) });
        made.end();
        return entry;
    };
    auto const color = enumeration({ named("Color"), ofType(byte), number(At::ByteSize, 1) },
                                   { { "Red", 0 }, { "Crimson", 0 }, { "Green", 1 }, { "Blue", 7 } });
    auto const level =
        enumeration({ ofType(integer), number(At::ByteSize, 4) }, { { "Low", -1 }, { "High", 5 } });
    auto const access = enumeration(
        { ofType(natural), number(At::ByteSize, 4) },
        { { "None", 0 }, { "Read", 1 }, { "Write", 2 }, { "Change", 2 }, { "Both", 3 }, { "Execute", 4 } });
    // As C had it before the underlying type was written: the enumerators alone tell the sign.
    auto const old = enumeration({ number(At::ByteSize, 4) }, { { "Least", -2 } });
    auto const one = enumeration({ ofType(natural), number(At::ByteSize, 4) }, { { "Only", 1 } });
    // Two single bits, and a value they do not make up: no flags.
    auto const codes = enumeration({ ofType(natural), number(At::ByteSize, 4) },
                                   { { "One", 1 }, { "Two", 2 }, { "Twelve", 12 } });
    auto const broken =
        enumeration({ ofType(natural), number(At::ByteSize, 4) }, { { "A\xff\xc3\n", 1 }, { "B\xff", 2 } });
    auto const inTypeUnit =
        made.add(Tag::EnumerationType, { number(At::ByteSize, 4), number(At::Signature, 1) });
    auto const declared = made.add(Tag::EnumerationType, { ofType(natural), flag(At::Declaration) });
    auto stopped = Stopped { made };

    CHECK(stopped.text(color, 7) == "Blue");
    CHECK(stopped.text(color, 0) == "Red");
    CHECK(stopped.text(color, 9) == "9");
    CHECK(stopped.text(color, 6) == "6");
    CHECK(stopped.text(color, 0xff) == "255");
    CHECK(stopped.text(level, 0xffff'ffff) == "Low");
    CHECK(stopped.text(level, 5) == "High");
    CHECK(stopped.text(level, 0xffff'fffd) == "-3");
    CHECK(stopped.text(access, 0) == "None");
    CHECK(stopped.text(access, 3) == "Both");
    CHECK(stopped.text(access, 5) == "Read | Execute");
    CHECK(stopped.text(access, 7) == "Read | Write | Execute");
    CHECK(stopped.text(access, 10) == "10");
    CHECK(stopped.text(old, 0xffff'fffe) == "Least");
    CHECK(stopped.text(old, 0xffff'ffff) == "-1");
    CHECK(stopped.text(one, 1) == "Only");
    CHECK(stopped.text(one, 2) == "2");
    CHECK(stopped.text(codes, 2) == "Two");
    CHECK(stopped.text(codes, 3) == "3");
    CHECK(stopped.text(broken, 1) == "A\\xff\\xc3\\x0a");
    CHECK(stopped.text(broken, 3) == "A\\xff\\xc3\\x0a | B\\xff");
    CHECK(stopped.text(inTypeUnit, 2) == "incomplete type");
    CHECK(stopped.text(declared, 2) == "incomplete type");
}

TEST_CASE("Value.bitFields", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    auto const natural = made.base("unsigned int", Encoding::Unsigned, 4);
    auto const wide = made.base("unsigned long long", Encoding::Unsigned, 8);
    auto const truth = made.base("bool", Encoding::Boolean, 1);
    auto const flags = made.begin(Tag::StructureType, { named("Flags"), number(At::ByteSize, 16) });
    auto const field = [&](std::string_view name, uint32_t type, uint64_t bits, uint64_t from) {
        made.add(Tag::Member,
                 { named(name), ofType(type), number(At::BitSize, bits), number(At::DataBitOffset, from) });
    };
    field("low", natural, 3, 0);
    field("middle", integer, 7, 3);
    field("across", natural, 30, 10); // Bytes 1 to 4.
    field("set", truth, 1, 40);
    field("wide", wide, 61, 67); // 9 bytes would hold it with what is before it.
    field("beyond", natural, 33, 0);
    made.end();
    // The same first three in DWARF 4's older form, which counts from the top of a unit of 4 or 8 bytes.
    auto const older = made.begin(Tag::StructureType, { named("Older"), number(At::ByteSize, 16) });
    auto const oldField =
        [&](std::string_view name, uint32_t type, uint64_t bits, uint64_t fromTop, uint64_t unit) {
            made.add(Tag::Member,
                     { named(name),
                       ofType(type),
                       number(At::ByteSize, unit),
                       number(At::BitSize, bits),
                       number(At::BitOffset, fromTop),
                       number(At::DataMemberLocation, 0) });
        };
    oldField("low", natural, 3, 29, 4);
    oldField("middle", integer, 7, 22, 4);
    oldField("across", natural, 30, 24, 8);
    oldField("beyond", natural, 30, 3, 4);
    made.end();
    auto stopped = Stopped { made };

    auto const across = uint64_t { 0x2aaa'aaaa };
    stopped.guest.put(0x40, 5U | (uint64_t { 0x77 } << 3U) | (across << 10U) | (uint64_t { 1 } << 40U), 8);
    stopped.guest.put(0x48, (uint64_t { 0x1edc'ba98'7654'3210 } << 3U) | 7U, 8);
    CHECK(
        shown(Value { stopped.at(flags, 0x40) })
        == "{ low = 5, middle = -9, across = 715827882, set = true, wide = 2223857479997207056, beyond = not "
           "available }");
    // A bit field has no address, not even at the start of a byte.
    CHECK(stopped.at(flags, 0x40)->address() == 0x40U);
    CHECK_FALSE(stopped.at(flags, 0x40)->member("low")->address().has_value());
    CHECK(shown(Value { stopped.at(older, 0x40) })
          == "{ low = 5, middle = -9, across = 715827882, beyond = not available }");
}

TEST_CASE("Value.pointers", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    auto const letter = made.base("char", Encoding::SignedChar, 1);
    auto const letter16 = made.base("char16_t", Encoding::UTF, 2);
    auto const byte = made.base("unsigned char", Encoding::UnsignedChar, 1);
    auto const pointer = made.leading(Tag::PointerType, integer);
    auto const indirect = made.leading(Tag::PointerType, pointer);
    auto const anything = made.add(Tag::PointerType, {});
    auto const text = made.leading(Tag::PointerType, made.leading(Tag::ConstType, letter));
    auto const text16 = made.leading(Tag::PointerType, letter16);
    auto const bytes = made.leading(Tag::PointerType, byte);
    auto const function = made.add(Tag::SubroutineType, {});
    auto const toFunction = made.leading(Tag::PointerType, function);
    auto const functionReference = made.leading(Tag::ReferenceType, function);
    auto const reference = made.leading(Tag::ReferenceType, integer);
    auto const twofold = made.leading(Tag::RvalueReferenceType, reference);
    auto const selfReference = made.leading(Tag::ReferenceType, 0);
    made.retarget(selfReference, selfReference);
    auto const hidden = made.add(Tag::StructureType, { named("Hidden"), flag(At::Declaration) });
    auto const toHidden = made.leading(Tag::PointerType, hidden);
    auto const elsewhere = made.add(Tag::PointerType, { number(At::LLVMAddressSpace, 10), ofType(integer) });
    auto const null = made.add(Tag::UnspecifiedType, { named("decltype(nullptr)") });
    auto const point = made.add(Tag::StructureType, { named("Point"), number(At::ByteSize, 8) });
    auto const toMember =
        made.add(Tag::PtrToMemberType, { ofType(integer), refers(At::ContainingType, point) });
    auto const toMethod =
        made.add(Tag::PtrToMemberType, { ofType(function), refers(At::ContainingType, point) });
    auto stopped = Stopped { made };
    auto& guest = stopped.guest;
    guest.put(0x100, 7, 4);
    guest.functions = { { 5, 0x100 }, { 6, 0x200 } };

    CHECK(stopped.text(pointer, 0) == "null");
    CHECK(stopped.at(pointer, 0x40)->childCount() == 0U);
    CHECK(stopped.text(pointer, 0x100) == "0x100");
    auto const target = stopped.at(pointer, 0x40)->children(0, 100);
    CHECK(target.end == WalkEnd::Complete);
    REQUIRE(target.values.size() == 1);
    CHECK(target.values.front().name() == "*");
    CHECK(target.values.front().typeName() == "int");
    CHECK(target.values.front().text() == "7");
    // A wild one shows its number, and its child why there is nothing.
    CHECK(stopped.text(pointer, 0xffff'fff0) == "0xfffffff0");
    CHECK(stopped.at(pointer, 0x40)->children(0, 1).values.at(0).text() == "outside of the memory");
    CHECK(stopped.text(indirect, 0x40) == "0x40");
    CHECK(stopped.text(anything, 0x100) == "0x100");
    CHECK(stopped.at(anything, 0x40)->childCount() == 0U);
    CHECK(stopped.text(toHidden, 0x100) == "0x100");
    CHECK(stopped.at(toHidden, 0x40)->children(0, 1).values.at(0).text() == "incomplete type");
    CHECK(stopped.at(toHidden, 0x40)->children(0, 1).values.at(0).childCount() == 0U);
    CHECK(stopped.text(elsewhere, 1) == "not available");
    CHECK(stopped.text(null, 1) == "null");

    CHECK(stopped.text(toFunction, 5) == "&Point::length");
    CHECK(stopped.at(toFunction, 0x40)->childCount() == 0U);
    CHECK(stopped.text(toFunction, 6) == "0x6");
    CHECK(stopped.text(toFunction, 7) == "0x7");
    CHECK(stopped.text(toFunction, 0) == "null");
    CHECK(stopped.text(functionReference, 5) == "&Point::length");

    CHECK(stopped.text(reference, 0x100) == "7");
    CHECK(stopped.at(reference, 0x40)->typeName() == "int&");
    CHECK(stopped.text(reference, 0) == "null");
    CHECK(stopped.text(reference, 0xffff'fff0) == "outside of the memory");
    guest.put(0x200, 0x100, 4);
    CHECK(stopped.text(twofold, 0x200) == "7");
    CHECK(stopped.text(selfReference, 0x40) == "not available");
    CHECK(stopped.at(selfReference, 0x40)->childCount() == 0U);

    CHECK(stopped.text(toMember, 8, 4) == "offset 8");
    CHECK(stopped.text(toMember, 0xffff'ffff) == "null");
    CHECK(stopped.text(toMethod, 5) == "&Point::length");
    CHECK(stopped.text(toMethod, 0) == "null");
    CHECK(stopped.text(toMethod, 8 | (uint64_t { 1 } << 32U)) == "virtual function at offset 8");
    CHECK(stopped.at(toMethod, 0x40)->typeName() == "void (Point::*)()");

    auto const put = [&](uint64_t address, std::string_view characters) {
        for (auto const [index, character]: std::views::zip(std::views::iota(0U), characters))
            guest.put(address + index, static_cast<uint8_t>(character), 1);
    };
    put(0x300, "a \"b\"\n");
    CHECK(stopped.text(text, 0x300) == "\"a \\\"b\\\"\\n\"");
    CHECK(stopped.at(text, 0x40)->children(0, 1).values.at(0).text() == "97 'a'");
    CHECK(stopped.text(text, 0x3ff) == "\"\"");
    CHECK(stopped.text(bytes, 0x300) == "0x300");
    put(0x320, "\xff\xc3\xa9");
    CHECK(stopped.text(text, 0x320) == "\"\\xff\u00e9\"");
    put(0x400, std::string(200, 'x'));
    CHECK(stopped.text(text, 0x400) == "\"" + std::string(200, 'x') + "\"");
    put(0x4c8, "y");
    CHECK(stopped.text(text, 0x400) == "\"" + std::string(200, 'x') + "\"...");
    put(0x600, std::string(5000, 'z'));
    guest.bytesRead = 0;
    CHECK(stopped.text(text, 0x600) == "\"" + std::string(200, 'z') + "\"...");
    CHECK(guest.bytesRead < 1200);
    guest.put(0x500, 0x0041'20ac, 4);
    CHECK(stopped.text(text16, 0x500) == "\"\u20acA\"");
    // One that ends with the memory: with an end it is a text, else its address says more.
    put(0xfffd, "ab");
    CHECK(stopped.text(text, 0xfffd) == "\"ab\"");
    put(0xffff, "c");
    CHECK(stopped.text(text, 0xfffd) == "0xfffd");
    CHECK(stopped.text(text, 0xffff'fff0) == "0xfffffff0");
}

TEST_CASE("Value.pointersWithAnAddressClass", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    struct Row
    {
        Tag tag;
        std::string_view text; ///< Of one to 0x100, where a 7 is.
    };
    auto const rows = std::to_array<Row>(
        { { Tag::PointerType, "0x100" }, { Tag::ReferenceType, "7" }, { Tag::RvalueReferenceType, "7" } });
    auto types = std::vector<std::pair<uint32_t, uint32_t>> {};
    for (auto const& row: rows)
        types.emplace_back(made.add(row.tag, { number(At::AddressClass, 0), ofType(integer) }),
                           made.add(row.tag, { number(At::AddressClass, 1), ofType(integer) }));
    // A class that is no number.
    auto const unclear = made.add(Tag::PointerType, { named("0", At::AddressClass), ofType(integer) });
    auto stopped = Stopped { made };
    stopped.guest.put(0x100, 7, 4);
    for (auto const index: std::views::iota(std::size_t { 0 }, rows.size()))
    {
        CAPTURE(index);
        CHECK(stopped.text(types[index].first, 0x100) == rows[index].text);
        CHECK(stopped.text(types[index].second, 0x100) == "not available");
    }
    CHECK(stopped.text(unclear, 0x100) == "not available");
}

TEST_CASE("Value.unit", "[symbols]")
{
    auto made = Description {};
    // rustc describes both with the encoding of a number, which they do not have.
    auto const unit = made.base("()", Encoding::Unsigned, 0);
    auto const never = made.base("!", Encoding::Unsigned, 0);
    auto const wide = made.base("()", Encoding::Unsigned, 4);
    auto const holder = made.begin(Tag::StructureType, { named("Holder"), number(At::ByteSize, 0) });
    made.member("nothing", unit, 0);
    made.end();
    auto stopped = Stopped { made };
    auto const value = Value { stopped.at(unit, 0x40) };
    CHECK(value.text() == "()");
    CHECK(value.childCount() == 0U);
    CHECK_FALSE(value.number().has_value());
    CHECK_FALSE(value.write("()").has_value());
    CHECK(stopped.text(never, 0) == "not available");
    CHECK(stopped.text(wide, 7) == "7");
    CHECK(shown(Value { stopped.at(holder, 0x40) }) == "{ nothing = () }");
}

TEST_CASE("Value.numberRole", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    auto const wide = made.base("u128", Encoding::Unsigned, 16);
    auto const pointerCalled = [&](std::string_view name) {
        return made.add(Tag::PointerType, { named(name), ofType(integer) });
    };
    auto const plain = made.leading(Tag::PointerType, integer);
    auto const reference = pointerCalled("&i32");
    auto const box = pointerCalled("alloc::boxed::Box<i32, alloc::alloc::Global>");
    auto const raw = pointerCalled("*mut i32");
    auto const alias = made.add(Tag::Typedef, { named("Alias"), ofType(reference) });
    auto stopped = Stopped { made };
    auto const roleOf = [&](uint32_t type, uint64_t address = 0x40) {
        return Value { stopped.at(type, address) }.numberRole();
    };
    CHECK(roleOf(integer) == NumberRole::Plain);
    CHECK(roleOf(plain) == NumberRole::Plain);
    CHECK(roleOf(wide) == NumberRole::Wide);
    CHECK(roleOf(reference) == NumberRole::Reference);
    CHECK(roleOf(alias) == NumberRole::Reference);
    CHECK(roleOf(box) == NumberRole::Box);
    CHECK(roleOf(raw) == NumberRole::RawPointer);
    // Also where it cannot be read.
    CHECK(roleOf(reference, 0xffff'fff0) == NumberRole::Reference);
}

TEST_CASE("Value.pointersOf64Bits", "[symbols]")
{
    auto made = Description { { .addressSize = 8 } };
    auto const integer = made.integer();
    auto const pointer = made.leading(Tag::PointerType, integer);
    auto const text = made.leading(Tag::PointerType, made.base("char", Encoding::SignedChar, 1));
    auto const function = made.add(Tag::SubroutineType, {});
    auto const toMethod = made.add(Tag::PtrToMemberType, { ofType(function) });
    auto stopped = Stopped { made };
    CHECK(stopped.text(pointer, 0x1'0000'0040) == "0x100000040");
    CHECK(stopped.at(pointer, 0x40)->children(0, 1).values.at(0).text() == "outside of the memory");
    stopped.guest.put(0x80, 24, 8);
    stopped.guest.put(0x88, 1, 8);
    CHECK(stopped.at(toMethod, 0x80)->text() == "virtual function at offset 24");
    // A text that would begin right before the last address.
    CHECK(stopped.text(text, ~uint64_t { 0 } - 7) == "0xfffffffffffffff8");
}

TEST_CASE("Value.structures", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    auto const constant = made.leading(Tag::ConstType, integer);
    auto const real = made.base("float", Encoding::Float, 4);
    made.begin(Tag::Namespace, { named("geometry") });
    auto const base = made.begin(Tag::StructureType, { named("Named"), number(At::ByteSize, 4) });
    made.member("id", integer, 0);
    made.end();
    auto const point = made.begin(Tag::StructureType, { named("Point"), number(At::ByteSize, 12) });
    made.add(Tag::Inheritance, { ofType(base), number(At::DataMemberLocation, 0) });
    made.member("x", integer, 4);
    // A type and a function in it are no members, and nor is what they hold.
    made.begin(Tag::StructureType, { named("Inner"), number(At::ByteSize, 4) });
    made.member("inner", integer, 0);
    made.end();
    made.begin(Tag::Subprogram, { named("length"), flag(At::Declaration) });
    made.add(Tag::FormalParameter, { ofType(integer) });
    made.end();
    auto const count =
        made.add(Tag::Member, { named("count"), ofType(integer), flag(At::External), flag(At::Declaration) });
    made.add(Tag::Member,
             { named("Dimensions"), ofType(constant), flag(At::Declaration), negative(At::ConstValue, -2) });
    auto const dropped =
        made.add(Tag::Variable, { named("dropped"), ofType(integer), flag(At::Declaration) });
    made.add(Tag::Variable, { named("elsewhere"), ofType(integer), flag(At::Declaration) });
    made.add(Tag::Variable, { named("__clang_vtable"), flag(At::Declaration), flag(At::Artificial) });
    made.member("y", integer, 8);
    made.end();
    made.end();
    made.add(Tag::Variable,
             { refers(At::Specification, count), expression(At::Location, Bytes {}.u8(3).u32(0x200)) });
    made.add(
        Tag::Variable,
        { refers(At::Specification, dropped), expression(At::Location, Bytes {}.u8(3).u32(0xffff'ffff)) });
    auto const inUnion = made.begin(Tag::StructureType, { number(At::ByteSize, 4) });
    made.member("first", integer, 0);
    made.end();
    auto const tagged = made.begin(Tag::StructureType, { named("Tagged"), number(At::ByteSize, 8) });
    auto const either = made.begin(Tag::UnionType, { number(At::ByteSize, 4) });
    made.add(Tag::Member, { named("bits"), ofType(integer) });
    made.add(Tag::Member, { named("real"), ofType(real) });
    made.add(Tag::Member, { ofType(inUnion) });
    made.end();
    made.member("tag", integer, 0);
    made.add(Tag::Member, { ofType(either), number(At::DataMemberLocation, 4) });
    made.end();
    auto const empty = made.add(Tag::StructureType, { named("Empty"), number(At::ByteSize, 1) });
    auto stopped = Stopped { made };
    auto& guest = stopped.guest;
    guest.put(0x40, 5, 4);
    guest.put(0x44, 10, 4);
    guest.put(0x48, 20, 4);
    guest.put(0x200, 2, 4);

    auto const value = Value { stopped.at(point, 0x40) };
    CHECK(value.typeName() == "geometry::Point");
    CHECK(value.text() == "{\u2026}");
    CHECK(value.childCount() == 7U);
    CHECK(shown(value)
          == "{ geometry::Named = { id = 5 }, x = 10, count = 2, Dimensions = -2, dropped = not available, "
             "elsewhere = not available, y = 20 }");
    // In pages, and past the end.
    auto const page = value.children(1, 2);
    CHECK(namesOf(page) == Texts { "x", "count" });
    CHECK(page.end == WalkEnd::PageFull);
    CHECK(namesOf(value.children(6, 5)) == Texts { "y" });
    CHECK(value.children(6, 5).end == WalkEnd::Complete);
    CHECK(value.children(7, 5).values.empty());
    CHECK(value.children(~uint64_t { 0 }, 5).values.empty());

    guest.put(0x80, 1, 4);
    guest.put(0x84, std::bit_cast<uint32_t>(1.0F), 4);
    CHECK(shown(Value { stopped.at(tagged, 0x80) })
          == "{ tag = 1, (anonymous union) = { bits = 1065353216, real = 1, (anonymous struct) = { first = "
             "1065353216 } } }");
    CHECK(stopped.at(empty, 0x40)->text() == "{}");

    // Half in the memory is not all of it.
    CHECK(stopped.at(point, 0xfffa)->text() == "outside of the memory");
    CHECK(stopped.at(point, 0xfffa)->childCount() == 0U);
    CHECK(stopped.at(point, ~uint64_t { 0 })->text() == "outside of the memory");
    guest.memory.clear();
    CHECK(stopped.at(point, 0x40)->text() == "no memory");
}

TEST_CASE("Value.virtualBase", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    auto const animal = made.begin(Tag::StructureType, { named("Animal"), number(At::ByteSize, 4) });
    made.member("legs", integer, 0);
    made.end();
    // The offset of the base stands 12 bytes before what the first word leads to, as clang writes it.
    using dwarf::Op;
    auto const code = [](Op op) {
        return std::to_underlying(op);
    };
    auto const lookUp = Bytes {}
                            .u8(code(Op::Dup))
                            .u8(code(Op::Deref))
                            .u8(code(Op::Constu))
                            .uleb(12)
                            .u8(code(Op::Minus))
                            .u8(code(Op::Deref))
                            .u8(code(Op::Plus));
    auto const swimmer = made.begin(Tag::StructureType, { named("Swimmer"), number(At::ByteSize, 12) });
    made.add(Tag::Inheritance,
             { ofType(animal), expression(At::DataMemberLocation, lookUp), number(At::Virtuality, 1) });
    made.member("fins", integer, 4);
    made.end();
    auto stopped = Stopped { made };
    stopped.guest.put(0x40, 0x210, 4);
    stopped.guest.put(0x44, 2, 4);
    stopped.guest.put(0x48, 4, 4);
    stopped.guest.put(0x204, 8, 4);
    CHECK(shown(Value { stopped.at(swimmer, 0x40) }) == "{ Animal = { legs = 4 }, fins = 2 }");
    // A damaged object has no base to find; and one that is in no memory has no address to start from.
    stopped.guest.put(0x40, 0xffff'0000, 4);
    CHECK(shown(Value { stopped.at(swimmer, 0x40) }) == "{ Animal = not available, fins = 2 }");
    stopped.guest.setLocal(0, 3, 4);
    CHECK(shown(Value { stopped.value(swimmer, pieces({ inLocal(0, 32), inLocal(0, 32) })) })
          == "{ Animal = not available, fins = 3 }");
}

TEST_CASE("Value.pieces", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    auto const shorter = made.base("short", Encoding::Signed, 2);
    auto const wide = made.base("long long", Encoding::Signed, 8);
    auto const three = made.begin(Tag::StructureType, { named("Three"), number(At::ByteSize, 12) });
    made.member("first", integer, 0);
    made.member("second", integer, 4);
    made.member("third", integer, 8);
    made.end();
    auto stopped = Stopped { made };
    auto& guest = stopped.guest;
    guest.setLocal(0, 6, 4);
    guest.setLocal(1, 0xffff'fffe'0000'0007, 8);
    guest.put(0x40, 9, 4);
    auto const missing = dwarf::Piece { .where = dwarf::Unavailable {}, .bitSize = 32 };

    CHECK(shown(Value { stopped.value(three, pieces({ inLocal(0, 32), missing, inLocal(1, 32, 32) })) })
          == "{ first = 6, second = not available, third = -2 }");
    CHECK(shown(Value { stopped.value(three, pieces({ inLocal(0, 32) })) })
          == "{ first = 6, second = not available, third = not available }");
    CHECK(shown(Value { stopped.value(
              three, pieces({ missing, missing, { .where = dwarf::InMemory { 0x40 }, .bitSize = 32 } })) })
          == "{ first = not available, second = not available, third = 9 }");
    CHECK(stopped.value(three, pieces({ missing, missing, missing }))->text() == "not available");
    CHECK(stopped.value(three, pieces({ { .where = dwarf::Unavailable {} } }))->childCount() == 0U);
    CHECK(stopped.value(three, Place {})->text() == "not available");

    // A number split in the middle of a byte, and one that is only known in part.
    CHECK(stopped
              .value(wide,
                     pieces({ inLocal(0, 4),
                              { .where = dwarf::Constant { .bytes = { std::byte { 0x12 } }, .size = 1 },
                                .bitSize = 8 },
                              { .where = dwarf::Constant { .bytes = {}, .size = 8 }, .bitSize = 52 } }))
              ->text()
          == "294");
    CHECK(stopped.value(shorter, Place::of({ .pieces = { inLocal(0) } }))->text() == "6");
    CHECK(stopped.value(wide, Place::of({ .pieces = { inLocal(1) } }))->text() == "-8589934585");
    CHECK(stopped.value(wide, Place::of({ .pieces = { inLocal(0) } }))->text() == "not available");
    CHECK(
        stopped
            .value(wide, Place::of({ .pieces = { { .where = dwarf::Constant { .bytes = {}, .size = 4 } } } }))
            ->text()
        == "not available");
    CHECK(stopped.value(integer, Place::of({ .pieces = { inLocal(9) } }))->text() == "not available");
}

TEST_CASE("Value.arraysHaveSoManyDimensionsAtMost", "[symbols]")
{
    for (auto const dimensions: { 64U, 65U })
    {
        CAPTURE(dimensions);
        auto made = Description {};
        auto const integer = made.integer();
        auto const type = made.begin(Tag::ArrayType, { ofType(integer) });
        for ([[maybe_unused]] auto const dimension: std::views::iota(0U, dimensions))
            made.add(Tag::SubrangeType, { number(At::Count, 1) });
        made.end();
        auto stopped = Stopped { made };
        auto const found = stopped.type(type);
        CHECK(found.kind == (dimensions == 64 ? detail::TypeKind::Array : detail::TypeKind::Unknown));
        CHECK(found.bytes == (dimensions == 64 ? std::optional { uint64_t { 4 } } : std::nullopt));
    }
}

TEST_CASE("Value.arrays", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    auto const letter = made.base("char", Encoding::SignedChar, 1);
    auto const grid = made.array(integer, { 2, 3 });
    auto const letters = made.array(letter, { 3 });
    auto const million = made.array(integer, { 1'000'000 });
    auto const none = made.array(integer, { 0 });
    auto const unbounded = made.begin(Tag::ArrayType, { ofType(integer) });
    made.add(Tag::SubrangeType, {});
    made.end();
    auto const older = made.begin(Tag::ArrayType, { ofType(integer) });
    made.add(Tag::SubrangeType, { number(At::UpperBound, 1) });
    made.end();
    auto const noneOlder = made.begin(Tag::ArrayType, { ofType(integer) });
    made.add(Tag::SubrangeType, { negative(At::UpperBound, -1) });
    made.end();
    auto const computed = made.begin(Tag::ArrayType, { ofType(integer) });
    made.add(Tag::SubrangeType, { refers(At::Count, integer) });
    made.end();
    auto const huge = made.array(integer, { uint64_t { 1 } << 62U, 8 });
    auto const empty = made.add(Tag::StructureType, { named("Empty"), number(At::ByteSize, 0) });
    auto const empties = made.array(empty, { ~uint64_t { 0 } });
    auto stopped = Stopped { made };
    auto& guest = stopped.guest;
    for (auto const index: std::views::iota(0U, 6U))
        guest.put(0x40 + (4 * uint64_t { index }), index + 1, 4);

    CHECK(shown(Value { stopped.at(grid, 0x40) })
          == "{ [0] = { [0] = 1, [1] = 2, [2] = 3 }, [1] = { [0] = 4, [1] = 5, [2] = 6 } }");
    CHECK(stopped.at(grid, 0x40)->children(1, 1).values.at(0).typeName() == "int[3]");
    guest.put(0x80, 0x636261, 3);
    CHECK(shown(Value { stopped.at(letters, 0x80) }) == "{ [0] = 97 'a', [1] = 98 'b', [2] = 99 'c' }");
    CHECK(stopped.at(none, 0x40)->text() == "{}");
    CHECK(stopped.at(noneOlder, 0x40)->text() == "{}");
    CHECK(stopped.at(older, 0x40)->childCount() == 2U);
    CHECK(stopped.at(unbounded, 0x40)->text() == "incomplete type");
    CHECK(stopped.at(computed, 0x40)->text() == "not available");
    CHECK(stopped.at(huge, 0x40)->text() == "not available");
    CHECK(stopped.at(empties, 0x40)->childCount() == ~uint64_t { 0 });
    CHECK(namesOf(stopped.at(empties, 0x40)->children(~uint64_t { 0 } - 1, 9))
          == Texts { "[18446744073709551614]" });

    // Of a million elements a page reads itself alone.
    guest.memory.resize(4'100'000);
    guest.put(0x100 + (4 * 999'999), 42, 4);
    auto const large = Value { stopped.at(million, 0x100) };
    guest.bytesRead = 0;
    auto const last = large.children(999'900, 100);
    REQUIRE(last.values.size() == 100);
    CHECK(last.end == WalkEnd::Complete);
    CHECK(last.values.front().name() == "[999900]");
    CHECK(last.values.back().name() == "[999999]");
    CHECK(last.values.back().text() == "42");
    CHECK(guest.bytesRead < 1000);
    auto const first = large.children(0, 1'000'000);
    CHECK(first.values.size() == 100);
    CHECK(first.end == WalkEnd::PageFull);
}

TEST_CASE("Value.hostileTypes", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    // A structure that holds itself, an array of itself, and members at the end of the address space.
    auto const itself = made.begin(Tag::StructureType, { named("Itself"), number(At::ByteSize, 4) });
    auto const member =
        made.add(Tag::Member, { named("again"), number(At::DataMemberLocation, 0), ofType(integer) });
    made.add(Tag::Inheritance, { number(At::DataMemberLocation, 0), ofType(itself) });
    made.member("far", integer, ~uint64_t { 0 });
    made.add(Tag::Member,
             { named("farther"),
               number(At::BitSize, 3),
               number(At::DataBitOffset, ~uint64_t { 0 }),
               ofType(integer) });
    made.end();
    made.retarget(member, itself);
    auto const array = made.begin(Tag::ArrayType, { ofType(integer) });
    made.add(Tag::SubrangeType, { number(At::Count, 2) });
    made.end();
    made.retarget(array, array);
    auto const alias = made.leading(Tag::Typedef, integer);
    made.retarget(alias, alias);
    auto const nowhere = made.leading(Tag::Typedef, 0xffff'0000);
    auto const enumeration = made.add(Tag::EnumerationType, { ofType(integer) });
    made.retarget(enumeration, enumeration);
    auto stopped = Stopped { made };

    auto const value = stopped.at(itself, 0x40);
    CHECK(value->childCount() == 4U);
    CHECK(shown(Value { value }, 1)
          == "{ again = {\u2026}, Itself = {\u2026}, far = outside of the memory, farther = outside of the "
             "memory }");
    CHECK(value->member("missing") == nullptr);
    for (auto const type: { array, alias, nowhere, enumeration })
    {
        CHECK(stopped.at(type, 0x40)->text() == "not available");
        CHECK(stopped.at(type, 0x40)->childCount() == 0U);
        CHECK_FALSE(stopped.at(type, 0x40)->write("1").has_value());
    }
}

TEST_CASE("Value.manyMembers", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    auto const large = made.begin(Tag::StructureType, { named("Large"), number(At::ByteSize, 4) });
    for ([[maybe_unused]] auto const index: std::views::iota(0U, 3000U))
        made.member("m", integer, 0);
    made.end();
    auto stopped = Stopped { made };
    auto const value = stopped.at(large, 0x40);
    CHECK(value->childCount() == 3000U);
    // The last page reads its own entries, not those before it.
    auto const before = stopped.info.counters()[dwarf::SectionId::Info];
    CHECK(value->children(2990, 10).values.size() == 10);
    CHECK(stopped.info.counters()[dwarf::SectionId::Info] - before < 1000);
}

TEST_CASE("Value.damagedMembers", "[symbols]")
{
    // The structure's entries end in the middle: the child behind the last one says that there is more.
    auto made = Description {};
    auto const integer = made.integer();
    auto const structure = made.begin(Tag::StructureType, { named("Cut"), number(At::ByteSize, 8) });
    made.member("x", integer, 0);
    made.builder().section(dwarf::SectionId::Info).uleb(9999);
    made.end();
    auto stopped = Stopped { made };
    CHECK(shown(Value { stopped.at(structure, 0x40) }) == "{ x = 0, ... = not available }");
}

TEST_CASE("Value.navigation", "[symbols]")
{
    // What a formatter goes by.
    auto made = Description {};
    auto const integer = made.integer();
    auto const base = made.begin(Tag::StructureType, { named("Base"), number(At::ByteSize, 4) });
    made.member("inBase", integer, 0);
    made.member("both", integer, 0);
    made.end();
    auto const unnamed = made.begin(Tag::UnionType, { number(At::ByteSize, 4) });
    made.add(Tag::Member, { named("inUnion"), ofType(integer) });
    made.end();
    auto const node = made.begin(Tag::StructureType, { named("Node<int, 3UL>"), number(At::ByteSize, 20) });
    made.add(Tag::Inheritance, { ofType(base), number(At::DataMemberLocation, 0) });
    made.add(Tag::Member, { ofType(unnamed), number(At::DataMemberLocation, 4) });
    auto const next = made.member("next", integer, 8);
    made.member("both", integer, 12);
    made.member("reference", integer, 16);
    made.end();
    auto const toNode = made.leading(Tag::PointerType, node);
    made.add(Tag::StructureType, { named("Other"), flag(At::Declaration) });
    auto const alias = made.add(Tag::Typedef, { named("Alias"), ofType(made.leading(Tag::ConstType, node)) });
    auto const reference = made.leading(Tag::ReferenceType, alias);
    auto const numbers = made.array(integer, { 2 });
    auto const unbounded = made.begin(Tag::ArrayType, { ofType(integer) });
    made.add(Tag::SubrangeType, {});
    made.end();
    auto const toInteger = made.leading(Tag::PointerType, integer);
    static_cast<void>(next);
    auto stopped = Stopped { made };
    auto& guest = stopped.guest;
    for (auto const index: std::views::iota(0U, 5U))
        guest.put(0x40 + (4 * uint64_t { index }), 10 + index, 4);
    guest.put(0x80, 0x40, 4);

    auto const value = stopped.at(reference, 0x80);
    CHECK(value->plainTypeName() == "Node<int, 3>");
    CHECK(value->typeName() == "Alias&");
    CHECK(value->address() == 0x40U);
    CHECK(value->byteSize() == 20U);
    CHECK(value->member("inBase")->asSigned() == 10);
    CHECK(value->member("inUnion")->asSigned() == 11);
    // The type's own member comes before that of its base.
    CHECK(value->member("both")->asSigned() == 13);
    CHECK(value->member("Base") == nullptr);
    CHECK(value->member("") == nullptr);
    CHECK(value->member("next")->member("x") == nullptr);
    REQUIRE(value->bases().size() == 1);
    CHECK(value->bases().front()->name() == "Base");
    CHECK(value->target() == nullptr);
    CHECK(value->element(0) == nullptr);

    auto const pointer = stopped.at(toNode, 0x80);
    CHECK(pointer->asUnsigned() == 0x40U);
    CHECK(pointer->target()->member("next")->text() == "12");
    CHECK(pointer->member("next") == nullptr);
    CHECK(stopped.at(toNode, 0x90)->target() == nullptr);

    auto const array = stopped.at(numbers, 0x40);
    CHECK(array->element(1)->asSigned() == 11);
    CHECK(array->element(1)->name() == "[1]");
    CHECK(array->element(2) == nullptr);
    CHECK(stopped.at(unbounded, 0x40)->element(3)->asSigned() == 13);
    auto const elements = stopped.at(toInteger, 0x80);
    CHECK(elements->element(4)->asSigned() == 14);
    CHECK(elements->element(~uint64_t { 0 }) == nullptr);
    CHECK(elements->element(~uint64_t { 0 } / 4)->text() == "outside of the memory");

    auto const other = elements->objectAt("Node< int,3 >", 0x40);
    REQUIRE(other != nullptr);
    CHECK(other->member("next")->asSigned() == 12);
    CHECK(elements->objectAt("Other", 0x40) == nullptr);
    CHECK(elements->objectAt("Missing", 0x40) == nullptr);
    CHECK(other->named("[7]")->name() == "[7]");
    CHECK(other->named("[7]")->member("next")->asSigned() == 12);

    guest.put(0xa0, 0xffff'fffe, 4);
    CHECK(stopped.at(integer, 0xa0)->asSigned() == -2);
    CHECK_FALSE(stopped.at(integer, 0xa0)->asUnsigned().has_value());
    CHECK_FALSE(stopped.at(integer, 0xffff'0000)->asSigned().has_value());
    CHECK_FALSE(value->asSigned().has_value());
}

TEST_CASE("Value.constants", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    auto const natural = made.base("unsigned int", Encoding::Unsigned, 4);
    auto const wideInteger = made.base("long long", Encoding::Signed, 8);
    auto const wideNatural = made.base("unsigned long long", Encoding::Unsigned, 8);
    auto const byte = made.base("unsigned char", Encoding::UnsignedChar, 1);
    auto const truth = made.base("bool", Encoding::Boolean, 1);
    auto const wide = made.base("__int128", Encoding::Signed, 16);
    auto const real = made.base("double", Encoding::Float, 8);
    auto const quad = made.base("long double", Encoding::Float, 16);
    auto const letter = made.base("char", Encoding::SignedChar, 1);
    using dwarf::Form;
    struct Row
    {
        uint32_t type;
        Form form;
        Bytes value;
        std::string_view text;
        uint32_t holder = 0;
    };
    auto rows = std::vector<Row> {
        { integer, Form::Sdata, Bytes {}.sleb(-3), "-3" },
        { integer, Form::Udata, Bytes {}.uleb(12), "12" },
        { integer, Form::Data1, Bytes {}.u8(12), "12" },
        // 255 or -1: the form does not say.
        { integer, Form::Data1, Bytes {}.u8(255), "not available" },
        { natural, Form::Data1, Bytes {}.u8(255), "255" },
        { integer, Form::Data4, Bytes {}.u32(0xffff'ffff), "-1" },
        { integer, Form::Udata, Bytes {}.uleb(uint64_t { 1 } << 32U), "not available" },
        // clang writes the constants of signed types, too, as the bits of a number without a sign.
        { wideInteger, Form::Udata, Bytes {}.uleb(uint64_t { 1 } << 63U), "-9223372036854775808" },
        { wideInteger, Form::Udata, Bytes {}.uleb(~uint64_t { 0 }), "-1" },
        { integer, Form::Udata, Bytes {}.uleb(~uint64_t { 0 } << 31U), "-2147483648" },
        { integer, Form::Udata, Bytes {}.uleb(uint64_t { 1 } << 31U), "-2147483648" },
        { integer, Form::Udata, Bytes {}.uleb(~uint64_t { 0 } << 32U), "not available" },
        { letter, Form::Udata, Bytes {}.uleb(0xfb), "-5 '\\xfb'" },
        { natural, Form::Udata, Bytes {}.uleb(uint64_t { 1 } << 63U), "not available" },
        // Those of unsigned types may have their highest bit repeated up to 64 bits.
        { natural, Form::Udata, Bytes {}.uleb(~uint64_t { 0 }), "4294967295" },
        { natural, Form::Udata, Bytes {}.uleb(~uint64_t { 0 } << 31U), "2147483648" },
        { natural, Form::Udata, Bytes {}.uleb(~uint64_t { 0 } << 32U), "not available" },
        { natural, Form::Udata, Bytes {}.uleb(0x1'ffff'ffff), "not available" },
        { byte, Form::Udata, Bytes {}.uleb(~uint64_t { 0 }), "255 '\\xff'" },
        { wideNatural, Form::Udata, Bytes {}.uleb(~uint64_t { 0 }), "18446744073709551615" },
        { truth, Form::Udata, Bytes {}.uleb(~uint64_t { 0 }), "not available" },
        // -1, or 2^64 - 1: 16 bytes have both.
        { wide, Form::Udata, Bytes {}.uleb(~uint64_t { 0 }), "not available" },
        { wide, Form::Udata, Bytes {}.uleb(7), "7" },
        { natural, Form::Sdata, Bytes {}.sleb(-1), "4294967295" },
        { natural, Form::Sdata, Bytes {}.sleb(-(int64_t { 1 } << 31U) - 1), "not available" },
        { wide, Form::Sdata, Bytes {}.sleb(-7), "-7" },
        { real, Form::Data8, Bytes {}.u64(std::bit_cast<uint64_t>(-2.5)), "-2.5" },
        { real, Form::Udata, Bytes {}.uleb(std::bit_cast<uint64_t>(-2.5)), "-2.5" },
        { real, Form::Block1, Bytes {}.u8(8).u64(std::bit_cast<uint64_t>(0.5)), "0.5" },
        { real, Form::Block1, Bytes {}.u8(4).u32(0), "not available" },
        { real, Form::Data4, Bytes {}.u32(0x3f80'0000), "not available" },
        { quad, Form::Data8, Bytes {}.u64(1), "not available" },
        // More bytes than any value has.
        { real, Form::Block1, Bytes {}.u8(24).u64(0).u64(0).u64(0), "not available" },
        { quad, Form::Udata, Bytes {}.uleb(1), "not available" },
        { quad, Form::Data16, Bytes {}.u64(0).u64(0x3fff'8000'0000'0000), "1.5" },
        { letter, Form::Sdata, Bytes {}.sleb(-5), "-5 '\\xfb'" },
        { integer, Form::String, Bytes {}.string("text"), "not available" },
    };
    for (auto& row: rows)
        row.holder = made.add(Tag::Variable, { { At::ConstValue, row.form, row.value } });
    auto stopped = Stopped { made };
    for (auto const& row: rows)
    {
        auto const constant = stopped.info.entryAt(row.holder).value().attribute(At::ConstValue).value();
        auto const type = stopped.type(row.type);
        auto const value = stopped.value(row.type, detail::constantPlace(constant.value(), type));
        CHECK(value->text() == row.text);
        CHECK(value->write("1").error().code == SymbolErrorCode::NotWritable);
    }
}

TEST_CASE("Value.unusualDescriptions", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    auto const letter = made.base("char", Encoding::SignedChar, 1);
    // An array whose bound only its definition has, and a base in a namespace without a name.
    auto const open = made.begin(Tag::ArrayType, { ofType(integer) });
    made.add(Tag::SubrangeType, {});
    made.end();
    auto const bounded = made.array(integer, { 2 });
    made.begin(Tag::Namespace, {});
    auto const base = made.begin(Tag::StructureType, { named("Base"), number(At::ByteSize, 4) });
    made.member("id", integer, 0);
    made.end();
    made.end();
    auto const structure = made.begin(Tag::StructureType, { named("Unusual"), number(At::ByteSize, 8) });
    made.add(Tag::Inheritance, { ofType(base), number(At::DataMemberLocation, 0) });
    auto const table = made.add(Tag::Variable, { named("table"), ofType(open), flag(At::Declaration) });
    made.add(Tag::VariantPart, {});
    // A bit field that says no place is at the start; one whose place cannot be read is nowhere.
    made.add(Tag::Member, { named("first"), ofType(integer), number(At::BitSize, 4) });
    made.add(Tag::Member,
             { named("lost"),
               ofType(integer),
               { At::DataMemberLocation, dwarf::Form::GNURefAlt, Bytes {}.u32(0) } });
    made.end();
    made.add(Tag::Variable,
             { refers(At::Specification, table),
               ofType(bounded),
               expression(At::Location, Bytes {}.u8(3).u32(0x200)) });
    auto const shortText = made.leading(Tag::PointerType, letter);
    auto const toInteger = made.leading(Tag::PointerType, integer);
    auto const toMember = made.add(Tag::PtrToMemberType, { ofType(integer) });
    auto const reference = made.leading(Tag::ReferenceType, structure);
    auto const complete = made.add(Tag::BaseType, { named("char"), number(At::ByteSize, 1) });
    auto const oddLetter = made.base("char", Encoding::SignedChar, 3);
    auto stopped = Stopped { made };
    auto& guest = stopped.guest;
    guest.put(0x40, 0x25, 4);
    guest.put(0x200, 8, 4);
    guest.put(0x204, 9, 4);

    CHECK(shown(Value { stopped.at(structure, 0x40) })
          == "{ Base = { id = 37 }, table = { [0] = 8, [1] = 9 }, ... = not available, first = 5, lost = not "
             "available }");
    // What cannot be read has no members, elements, targets or numbers.
    for (auto const type: { reference, toInteger, shortText })
    {
        auto const value = stopped.at(type, 0xffff'0000);
        CHECK(value->text() == "outside of the memory");
        CHECK(value->member("id") == nullptr);
        CHECK(value->bases().empty());
        CHECK(value->target() == nullptr);
        CHECK(value->element(0) == nullptr);
        CHECK_FALSE(value->asUnsigned().has_value());
        CHECK(value->children(0, 1).values.empty());
    }
    CHECK(stopped.at(toMember, 0xffff'0000)->text() == "outside of the memory");
    CHECK(stopped.at(complete, 0x40)->text() == "not available");
    CHECK(stopped.text(oddLetter, 0x41) == "65");
    CHECK(Value { stopped.at(integer, 0x40) }.raw().text() == "65");
    CHECK(stopped.at(bounded, 0x200)->children(0, 9).values.at(1).text() == "9");
    CHECK(stopped.at(bounded, 0x200)->plainTypeName() == "int[2]");
}

TEST_CASE("Value.brokenNames", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    auto const structure = made.begin(Tag::StructureType, { named("S\xff"), number(At::ByteSize, 4) });
    made.member("m\xc3", integer, 0);
    made.add(Tag::Variable, { named("s\xff"), ofType(integer), flag(At::Declaration) });
    made.end();
    auto stopped = Stopped { made };
    CHECK(stopped.at(structure, 0x40)->typeName() == "S\\xff");
    CHECK(shown(Value { stopped.at(structure, 0x40) }) == "{ m\\xc3 = 0, s\\xff = not available }");
}

TEST_CASE("Value.staticMemberOfComputedWidth", "[symbols]")
{
    // Before DWARF 5 the size of the variable alone tells that a quotient is one of 8 bytes.
    auto made = Description { { .version = 4 } };
    auto const wide = made.base("long long", Encoding::Signed, 8);
    auto const structure = made.begin(Tag::StructureType, { named("S"), number(At::ByteSize, 1) });
    auto const member = made.add(Tag::Member, { named("part"), ofType(wide), flag(At::Declaration) });
    made.end();
    made.add(Tag::Variable,
             { refers(At::Specification, member), expression(At::Location, quotientOfLocal(0)) });
    auto stopped = Stopped { made };
    stopped.guest.setLocal(0, 600'000'000'000, 8);
    CHECK(shown(Value { stopped.at(structure, 0x40) }) == "{ part = -200000000000 }");
}

TEST_CASE("Value.largeTypes", "[symbols]")
{
    // The types of a page share what they may read; one that is met again is not read again.
    auto made = Description {};
    auto const natural = made.base("unsigned int", Encoding::Unsigned, 4);
    auto const enumeration = [&](uint32_t values) {
        auto const entry = made.begin(Tag::EnumerationType, { ofType(natural), number(At::ByteSize, 4) });
        for (auto const value: std::views::iota(0U, values))
            made.add(Tag::Enumerator, { named("E"), number(At::ConstValue, value) });
        made.end();
        return entry;
    };
    // Asked for once, it is kept for the texts of all its values.
    auto const large = enumeration(5'000);
    auto const small = enumeration(1'000);
    auto stopped = Stopped { made };
    auto const& types = stopped.context->types;
    auto const bytes = [&] {
        return stopped.info.counters()[dwarf::SectionId::Info];
    };
    CHECK(types.enumeratorsOf(stopped.type(large))->size() == 5'000);
    auto const before = bytes();
    for ([[maybe_unused]] auto const step: std::views::iota(0, 100))
        CHECK(stopped.text(large, 4'999) == "E");
    CHECK(bytes() - before < 20'000);

    // A page that spent its share still knows what small types are; a new one knows all again.
    auto spent = detail::Types { stopped.names };
    spent.beginPage(10);
    CHECK(spent.enumeratorsOf(stopped.type(large))->empty());
    CHECK(spent.enumeratorsOf(stopped.type(small))->size() == 1'000);
    spent.beginPage();
    CHECK(spent.enumeratorsOf(stopped.type(large))->size() == 5'000);
}

TEST_CASE("Value.pagesRenewTheirShare", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    auto const large = made.begin(Tag::StructureType, { named("Large"), number(At::ByteSize, 4) });
    for ([[maybe_unused]] auto const index: std::views::iota(0U, 3000U))
        made.member("m", integer, 0);
    made.end();
    auto const pair = made.array(large, { 2 });
    auto stopped = Stopped { made };
    // With nothing left the members are cut short, and the last child says so.
    stopped.context->types.beginPage(0);
    auto const cut = stopped.at(large, 0x40);
    auto const count = cut->childCount();
    REQUIRE(count.has_value());
    CHECK(*count > 1);
    CHECK(*count < 3000);
    // Reading a page of children gives a new share, and what was cut before is not taken for the whole.
    auto const page = stopped.at(pair, 0x40)->children(0, 1);
    REQUIRE(page.values.size() == 1);
    CHECK(page.values.front().childCount() == 3000U);
}

TEST_CASE("Value.membersAreFoundWhateverThePageSpent", "[symbols]")
{
    // Formatters look members up outside of any page: what others have spent is not theirs to bear.
    auto made = Description {};
    auto const integer = made.integer();
    auto const base = made.begin(Tag::StructureType, { named("Base"), number(At::ByteSize, 4) });
    made.member("inBase", integer, 0);
    made.end();
    auto const large = [&](std::string_view last) {
        auto const entry = made.begin(Tag::StructureType, { named("Large"), number(At::ByteSize, 4) });
        for ([[maybe_unused]] auto const index: std::views::iota(0U, 3000U))
            made.member("m", integer, 0);
        made.member(last, integer, 0);
        made.add(Tag::Inheritance, { ofType(base), number(At::DataMemberLocation, 0) });
        made.end();
        return entry;
    };
    auto const first = large("last");
    auto const second = large("last");
    auto const third = large("last");
    auto stopped = Stopped { made };
    stopped.guest.put(0x40, 7, 4);
    auto const& types = stopped.context->types;
    types.beginPage(0);
    CHECK(stopped.at(first, 0x40)->member("last") != nullptr);
    CHECK(stopped.at(second, 0x40)->member("inBase") != nullptr);
    CHECK(stopped.at(third, 0x40)->bases().size() == 1);
    CHECK(stopped.at(first, 0x40)->member("missing") == nullptr);
    // And what a look-up reads is kept for the next.
    auto const before = stopped.info.counters()[dwarf::SectionId::Info];
    CHECK(types.membersOf(stopped.type(first))->places.size() == 3002);
    CHECK(stopped.info.counters()[dwarf::SectionId::Info] - before < 100);
}

TEST_CASE("Value.endlessStructuresAreWalkedOnce", "[symbols]")
{
    // One with more entries than a whole share is cut once and for all, and not read again at each step.
    auto made = Description {};
    auto const integer = made.integer();
    auto const large = made.begin(Tag::StructureType, { named("Large"), number(At::ByteSize, 4) });
    made.member("m", integer, 0);
    auto& section = made.builder().section(dwarf::SectionId::Info);
    auto const block = made.add(Tag::LexicalBlock, {});
    auto const code = std::to_integer<uint8_t>(section.view()[block]);
    REQUIRE(section.size() == block + 1);
    for ([[maybe_unused]] auto const index: std::views::iota(0U, detail::Types::MostEntries + 2000))
        section.u8(code);
    made.member("behind", integer, 0);
    made.end();
    auto stopped = Stopped { made };
    auto const value = stopped.at(large, 0x40);
    CHECK(value->member("m") != nullptr);
    CHECK(value->member("behind") == nullptr);
    auto const before = stopped.info.counters()[dwarf::SectionId::Info];
    CHECK(value->member("m") != nullptr);
    CHECK(stopped.info.counters()[dwarf::SectionId::Info] - before < 1000);
    CHECK(shown(Value { value }) == "{ m = 0, ... = not available }");
}

TEST_CASE("Value.isTheNumberThatItsTypeHas", "[symbols]")
{
    auto made = Description {};
    auto const base = [&](Encoding encoding, uint64_t bytes) {
        return made.base("number", encoding, bytes);
    };
    auto const signed1 = base(Encoding::SignedChar, 1);
    auto const signed8 = base(Encoding::Signed, 8);
    auto const signed16 = base(Encoding::Signed, 16);
    auto const unsigned8 = base(Encoding::Unsigned, 8);
    auto const unsigned16 = base(Encoding::Unsigned, 16);
    auto const flagged = base(Encoding::Boolean, 1);
    auto const single = base(Encoding::Float, 4);
    auto const real = base(Encoding::Float, 8);
    auto const quad = base(Encoding::Float, 16);
    auto const null = made.add(Tag::UnspecifiedType, { named("decltype(nullptr)") });
    auto const pointer = made.leading(Tag::PointerType, signed1);
    auto const reference = made.leading(Tag::ReferenceType, signed8);
    auto const structure = made.begin(Tag::StructureType, { named("S"), number(At::ByteSize, 8) });
    made.end();
    auto stopped = Stopped { made };
    auto const numberOf = [&](uint32_t type, uint64_t low, uint64_t high = 0) {
        stopped.guest.put(0x40, low, 8);
        stopped.guest.put(0x48, high, 8);
        return stopped.at(type, 0x40)->number();
    };
    CHECK(numberOf(signed1, 0xfb) == AnyNumber { int8_t { -5 } });
    CHECK(numberOf(signed8, 7) == AnyNumber { int64_t { 7 } });
    CHECK(numberOf(unsigned8, ~uint64_t { 0 }) == AnyNumber { ~uint64_t { 0 } });
    CHECK(numberOf(flagged, 1) == AnyNumber { true });
    CHECK(numberOf(single, std::bit_cast<uint32_t>(0.1F)) == AnyNumber { 0.1F });
    CHECK(numberOf(real, std::bit_cast<uint64_t>(-2.5)) == AnyNumber { -2.5 });
    CHECK(numberOf(null, 5) == AnyNumber { Address {} });
    CHECK(numberOf(pointer, 0x1234) == AnyNumber { Address { 0x1234 } });
    stopped.guest.put(0x80, 9, 8);
    CHECK(numberOf(reference, 0x80) == AnyNumber { int64_t { 9 } });
    CHECK(stopped.at(reference, 0x40)->address() == 0x80U);

    // Of 128 bits those that 64 hold, with a sign or without.
    CHECK(numberOf(signed16, ~uint64_t { 0 }, ~uint64_t { 0 }) == AnyNumber { int64_t { -1 } });
    CHECK(numberOf(signed16, ~uint64_t { 0 }) == AnyNumber { ~uint64_t { 0 } });
    CHECK_FALSE(numberOf(signed16, 0, 1).has_value());
    CHECK_FALSE(numberOf(unsigned16, ~uint64_t { 0 }, ~uint64_t { 0 }).has_value());

    CHECK_FALSE(numberOf(quad, 0).has_value());
    CHECK_FALSE(numberOf(structure, 0).has_value());
    CHECK_FALSE(numberOf(reference, 0).has_value());
    CHECK_FALSE(stopped.value(signed8, Place {})->number().has_value());
    CHECK_FALSE(stopped.value(real, Place {})->number().has_value());
}

TEST_CASE("Value.isANumberOfTheWidthOfItsType", "[symbols]")
{
    /// A type, all of whose bits are set, or all but the highest.
    struct Row
    {
        std::string_view name;
        Encoding encoding;
        uint64_t bytes;
        AnyNumber all;
        AnyNumber largestSigned;
    };
    constexpr auto Largest8 = std::numeric_limits<int64_t>::max();
    constexpr auto All8 = std::numeric_limits<uint64_t>::max();
    // C++'s types as clang describes them, then Rust's as rustc does.
    auto const rows = std::to_array<Row>({
        { "signed char", Encoding::SignedChar, 1, int8_t { -1 }, int8_t { 0x7f } },
        { "unsigned char", Encoding::UnsignedChar, 1, uint8_t { 0xff }, uint8_t { 0x7f } },
        { "char8_t", Encoding::UTF, 1, uint8_t { 0xff }, uint8_t { 0x7f } },
        { "short", Encoding::Signed, 2, int16_t { -1 }, int16_t { 0x7fff } },
        { "unsigned short", Encoding::Unsigned, 2, uint16_t { 0xffff }, uint16_t { 0x7fff } },
        { "char16_t", Encoding::UTF, 2, uint16_t { 0xffff }, uint16_t { 0x7fff } },
        { "int", Encoding::Signed, 4, -1, 0x7fff'ffff },
        { "unsigned int", Encoding::Unsigned, 4, 0xffff'ffffU, 0x7fff'ffffU },
        { "char32_t", Encoding::UTF, 4, 0xffff'ffffU, 0x7fff'ffffU },
        { "long long", Encoding::Signed, 8, int64_t { -1 }, Largest8 },
        { "unsigned long long", Encoding::Unsigned, 8, All8, uint64_t { Largest8 } },
        { "i8", Encoding::Signed, 1, int8_t { -1 }, int8_t { 0x7f } },
        { "u8", Encoding::Unsigned, 1, uint8_t { 0xff }, uint8_t { 0x7f } },
        { "i16", Encoding::Signed, 2, int16_t { -1 }, int16_t { 0x7fff } },
        { "u16", Encoding::Unsigned, 2, uint16_t { 0xffff }, uint16_t { 0x7fff } },
        { "i32", Encoding::Signed, 4, -1, 0x7fff'ffff },
        { "u32", Encoding::Unsigned, 4, 0xffff'ffffU, 0x7fff'ffffU },
        { "usize", Encoding::Unsigned, 4, 0xffff'ffffU, 0x7fff'ffffU },
        { "i64", Encoding::Signed, 8, int64_t { -1 }, Largest8 },
        { "u64", Encoding::Unsigned, 8, All8, uint64_t { Largest8 } },
    });
    auto made = Description {};
    auto types = std::vector<uint32_t> {};
    for (auto const& row: rows)
        types.push_back(made.base(row.name, row.encoding, row.bytes));
    auto const integer = made.integer();
    auto const word = made.base("unsigned int", Encoding::Unsigned, 4);
    auto const wide = made.base("unsigned long long", Encoding::Unsigned, 8);
    auto const signedWide = made.base("long long", Encoding::Signed, 8);
    auto const small =
        made.begin(Tag::EnumerationType,
                   { named("Small"), ofType(types.at(1)), number(At::ByteSize, 1), flag(At::EnumClass) });
    made.add(Tag::Enumerator, { named("Last"), number(At::ConstValue, 0xff) });
    made.end();
    auto stopped = Stopped { made };
    for (auto const& [row, type]: std::views::zip(rows, types))
    {
        CAPTURE(row.name);
        auto const bits = 8 * row.bytes;
        stopped.guest.put(0x40, All8, 8);
        CHECK(stopped.at(type, 0x40)->number() == row.all);
        stopped.guest.put(0x40, All8 >> (65 - bits), 8);
        CHECK(stopped.at(type, 0x40)->number() == row.largestSigned);
    }
    stopped.guest.put(0x40, All8, 8);
    CHECK(stopped.at(small, 0x40)->number() == AnyNumber { uint8_t { 0xff } });

    // A bit field counts by its own width, whatever its type is.
    auto const field = [&](uint32_t type, uint32_t width) {
        return detail::DwarfValue { stopped.context, "field", stopped.type(type), Place::at(0x40), width }
            .number();
    };
    CHECK(field(integer, 3) == AnyNumber { -1 });
    CHECK(field(word, 3) == AnyNumber { 7 });
    CHECK(field(word, 31) == AnyNumber { 0x7fff'ffff });
    CHECK(field(word, 32) == AnyNumber { 0xffff'ffffU });
    CHECK(field(wide, 3) == AnyNumber { 7 });
    CHECK(field(wide, 32) == AnyNumber { 0xffff'ffffU });
    CHECK(field(wide, 33) == AnyNumber { uint64_t { 0x1'ffff'ffff } });
    CHECK(field(signedWide, 32) == AnyNumber { -1 });
    CHECK(field(signedWide, 40) == AnyNumber { int64_t { -1 } });
}

TEST_CASE("Value.childrenAreFoundByTheirNames", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    auto const base = made.begin(Tag::StructureType, { named("Base"), number(At::ByteSize, 4) });
    made.member("inherited", integer, 0);
    made.end();
    auto const structure = made.begin(Tag::StructureType, { named("S"), number(At::ByteSize, 8) });
    made.add(Tag::Inheritance, { ofType(base), number(At::DataMemberLocation, 0) });
    made.member("own", integer, 4);
    made.end();
    auto const grid = made.array(integer, { 2, 3 });
    auto const longRow = made.array(integer, { 20'000 });
    auto const pointer = made.leading(Tag::PointerType, structure);
    auto const reference = made.leading(Tag::ReferenceType, pointer);
    auto const toReference = made.leading(Tag::PointerType, reference);
    // More members than are looked at.
    auto const huge = made.begin(Tag::StructureType, { named("Huge"), number(At::ByteSize, 4) });
    for ([[maybe_unused]] auto const index: std::views::iota(0U, detail::Types::MostMembers + 1))
        made.member("m", integer, 0);
    made.end();
    auto stopped = Stopped { made };
    for (auto const index: std::views::iota(0U, 8U))
        stopped.guest.put(0x40 + (4 * uint64_t { index }), index + 1, 4);
    stopped.guest.put(0x80, 0x48, 4);
    auto const childOf = [](std::shared_ptr<IValue> const& value, std::string_view name) {
        auto const found = value->child(name);
        CHECK(found.certainty == Certainty::Certain);
        return found.value.has_value() ? found.value->text() : std::string { "-" };
    };
    auto const object = stopped.at(structure, 0x40);
    CHECK(childOf(object, "own") == "2");
    CHECK(childOf(object, "inherited") == "1");
    CHECK(shown(object->child("Base").value.value()) == "{ inherited = 1 }");
    for (auto const* const none: { "", "other", "[0]", "*", "Base::inherited" })
        CHECK(childOf(object, none) == "-");
    auto const array = stopped.at(grid, 0x40);
    CHECK(shown(array->child("[1]").value.value()) == "{ [0] = 4, [1] = 5, [2] = 6 }");
    for (auto const* const none:
         { "[2]", "[-1]", "[01]", "[]", "[x]", "[1", "1]", "[18446744073709551616]", "own" })
        CHECK(childOf(array, none) == "-");
    // However long it is, no element has another name than its number.
    auto const longArray = stopped.at(longRow, 0);
    CHECK(childOf(longArray, "own") == "-");
    CHECK(childOf(longArray, "[20000]") == "-");
    CHECK(array->elementAt(1).value().name() == "[1]");
    CHECK_FALSE(array->elementAt(2).has_value());

    // Why a pointer leads nowhere.
    auto const whyNone = [&](std::shared_ptr<IValue> const& value) {
        auto const found = value->child("*");
        CHECK_FALSE(found.value.has_value());
        return found.detail;
    };
    stopped.guest.put(0x90, 0, 4);
    CHECK(whyNone(stopped.at(pointer, 0x90)) == "null");
    CHECK(whyNone(stopped.at(pointer, 0xffff'fff0)) == "outside of the memory");
    CHECK(whyNone(stopped.value(pointer, Place {})) == "not available");
    CHECK(whyNone(stopped.value(reference, Place {})) == "not available");
    CHECK(whyNone(stopped.at(structure, 0x40)).empty());

    // As a pointer into an array, on both sides of what it leads to.
    auto const second = stopped.at(pointer, 0x80);
    CHECK(shown(second->child("*").value.value()) == "{ Base = { inherited = 3 }, own = 4 }");
    CHECK(shown(second->elementAt(1).value()) == "{ Base = { inherited = 5 }, own = 6 }");
    CHECK(shown(second->elementAt(-1).value()) == "{ Base = { inherited = 1 }, own = 2 }");
    // The memory has nothing before its first byte.
    CHECK(second->elementAt(-9).value().address() == 0U);
    CHECK_FALSE(second->elementAt(-10).has_value());
    // Nor before a reference that leads nowhere, whose own place nobody can name.
    stopped.guest.put(0x98, 0x90, 4);
    CHECK_FALSE(stopped.at(toReference, 0x98)->elementAt(-1).has_value());

    auto const cut = stopped.at(huge, 0x40)->child("other");
    CHECK_FALSE(cut.value.has_value());
    CHECK(cut.certainty == Certainty::Uncertain);
    CHECK_FALSE(cut.detail.empty());
}

TEST_CASE("Value.aLongStringIsReadWhole", "[symbols]")
{
    auto made = Description {};
    auto const letter = made.base("char", Encoding::SignedChar, 1);
    auto const wide = made.base("char16_t", Encoding::UTF, 2);
    auto const pointer = made.leading(Tag::PointerType, letter);
    auto const widePointer = made.leading(Tag::PointerType, wide);
    auto stopped = Stopped { made };
    constexpr auto Size = uint64_t { 70'000 };
    stopped.guest.memory.assign(0x2'0000, std::byte { 0 });
    for (auto const index: std::views::iota(uint64_t { 0 }, Size))
        stopped.guest.put(0x100 + index, 'a' + (index % 26), 1);
    stopped.guest.put(0x40, 0x100, 4);
    auto const value = Value { stopped.at(pointer, 0x40) };
    CHECK(value.text().ends_with("\"..."));
    auto const cut = value.quoted(4096).value();
    CHECK(cut.text.size() == 4096);
    CHECK(cut.extent == TextExtent::Cut);
    // No more than the most that is ever given.
    CHECK(value.quoted(std::numeric_limits<uint32_t>::max()).value().text.size() == LongestQuoted);
    stopped.guest.put(0x100 + 5000, 0, 1);
    auto const whole = value.quoted(5000).value();
    CHECK(whole.text.size() == 5000);
    CHECK(whole.extent == TextExtent::Whole);
    CHECK(value.quoted(4999).value().extent == TextExtent::Cut);
    CHECK(value.quoted(0) == QuotedString { "", TextExtent::Cut });

    stopped.guest.put(0x40, 0x100 + 5000 - 2, 4);
    CHECK_FALSE(Value { stopped.at(widePointer, 0x40) }.quoted(9).value().text.empty());
    // Without an end in the memory it is no string.
    std::ranges::fill(stopped.guest.memory, std::byte { 'x' });
    stopped.guest.put(0x40, 0x2'0000 - 5, 4);
    CHECK_FALSE(value.quoted(100).has_value());
    CHECK(value.quoted(5) == QuotedString { "xxxxx", TextExtent::Cut });
}

TEST_CASE("Value.atTheEndOfTheAddressesIsNoValue", "[symbols]")
{
    auto made = Description { { .addressSize = 8 } };
    auto const letter = made.base("char", Encoding::SignedChar, 1);
    auto const text = made.add(Tag::PointerType, { ofType(letter), number(At::ByteSize, 8) });
    auto const wide = made.base("long long", Encoding::Signed, 8);
    auto const toWide = made.add(Tag::PointerType, { ofType(wide), number(At::ByteSize, 8) });
    auto const reference = made.add(Tag::ReferenceType, { ofType(wide), number(At::ByteSize, 8) });
    auto const unbound = made.begin(Tag::ArrayType, { ofType(wide) });
    made.add(Tag::SubrangeType, {});
    made.end();
    auto stopped = Stopped { made };
    constexpr auto Last = std::numeric_limits<uint64_t>::max();
    for (auto const before:
         { uint64_t { 0 }, uint64_t { 1 }, uint64_t { 9 }, uint64_t { 64 }, uint64_t { 100 } })
    {
        CAPTURE(before);
        stopped.guest.put(0x40, Last - before, 8);
        auto const string = Value { stopped.at(text, 0x40) };
        CHECK(string.text() == std::format("0x{:x}", Last - before));
        CHECK_FALSE(string.quoted(200).has_value());
        CHECK(string.number() == AnyNumber { Address { Last - before } });
        CHECK(string.element(0).value().text() == "outside of the memory");
    }
    // No element is behind the last address, nor so far away that its place wraps around.
    auto const pointer = stopped.at(toWide, 0x40);
    CHECK(pointer->element(Last) == nullptr);
    CHECK(pointer->element(Last / 8)->text() == "outside of the memory");
    CHECK(stopped.at(unbound, 0x40)->element(Last) == nullptr);
    // A reference that refers to nothing, and one whose own place nobody knows.
    stopped.guest.put(0x40, 0, 8);
    for (auto const& value: { stopped.at(reference, 0x40), stopped.value(reference, Place {}) })
    {
        CHECK_FALSE(value->probe().has_value());
        CHECK(value->element(0) == nullptr);
        CHECK(value->bases().empty());
        CHECK_FALSE(value->child("x").value.has_value());
        CHECK(value->write("1").error().code == SymbolErrorCode::NotWritable);
        CHECK(value->children(0, 1).values.empty());
    }
}

TEST_CASE("Value.typesThatSayTooLittle", "[symbols]")
{
    // Each leaves out, or gets wrong, what its values need: a person sees why there is none, or a number.
    auto made = Description {};
    auto const integer = made.integer();
    auto const natural = made.base("unsigned int", Encoding::Unsigned, 4);
    auto const enumeration = [&](std::initializer_list<Given> attributes, Given const& lastValue) {
        auto const entry = made.begin(Tag::EnumerationType, attributes);
        made.add(Tag::Enumerator, { named("One"), number(At::ConstValue, 1) });
        made.add(Tag::Enumerator, { named("Last"), lastValue });
        made.end();
        return entry;
    };
    auto const typed = { ofType(natural), number(At::ByteSize, 4) };
    // An enumerator without a value, and one whose value is no number: no name is believed.
    auto const withoutValue = enumeration(typed, number(At::DeclLine, 7));
    auto const withBytes = enumeration(typed, { At::ConstValue, dwarf::Form::Block1, Bytes {}.u8(1).u8(2) });
    auto const large = made.begin(Tag::EnumerationType, { number(At::ByteSize, 4) });
    for (auto const value: std::views::iota(0U, detail::Types::FreeEntries + 1))
        made.add(Tag::Enumerator, { named("E"), number(At::ConstValue, value) });
    made.end();
    auto const narrowPointer = made.add(Tag::PointerType, { ofType(integer), number(At::ByteSize, 2) });
    auto const overfull = made.add(Tag::BaseType,
                                   { number(At::Encoding, std::to_underlying(Encoding::Signed)),
                                     number(At::ByteSize, 4),
                                     number(At::BitSize, 40) });
    auto const strided = made.begin(Tag::ArrayType, { ofType(integer), number(At::ByteStride, 8) });
    made.add(Tag::SubrangeType, { number(At::Count, 2) });
    made.end();
    auto const backwards = made.begin(Tag::ArrayType, { ofType(integer) });
    made.add(Tag::SubrangeType, { number(At::LowerBound, 5), number(At::UpperBound, 3) });
    made.end();
    auto const crowded = made.begin(Tag::ArrayType, { ofType(integer) });
    for ([[maybe_unused]] auto const each: std::views::iota(0, 200))
        made.add(Tag::Typedef, { ofType(integer) });
    made.add(Tag::SubrangeType, { number(At::Count, 2) });
    made.end();
    auto const toNoMember = made.add(Tag::PtrToMemberType, {});
    auto stopped = Stopped { made };

    CHECK(stopped.text(withoutValue, 1) == "1");
    CHECK(stopped.text(withBytes, 1) == "1");
    CHECK(stopped.text(large, 1) == "not available");
    CHECK(stopped.text(narrowPointer, 0x100) == "not available");
    CHECK(stopped.text(overfull, 1) == "not available");
    CHECK(stopped.text(strided, 1) == "not available");
    CHECK(stopped.text(backwards, 1) == "not available");
    CHECK(stopped.text(crowded, 1) == "not available");
    CHECK(stopped.text(toNoMember, 1) == "not available");
}

TEST_CASE("Value.whatHasNoElements", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    auto const enumeration = made.add(Tag::EnumerationType, { ofType(integer), number(At::ByteSize, 4) });
    auto const declared = made.add(Tag::StructureType, { named("Declared"), flag(At::Declaration) });
    auto stopped = Stopped { made };
    CHECK(stopped.at(enumeration, 0x40)->element(0) == nullptr);
    CHECK(stopped.at(declared, 0x40)->element(0) == nullptr);
    // What `void*` leads to, if anybody asks.
    auto const nothing = std::make_shared<detail::DwarfValue>(
        stopped.context, "value", stopped.context->types.of(std::nullopt), Place::at(0x40));
    CHECK(nothing->typeName() == "void");
    CHECK(nothing->text() == "not available");
    CHECK(nothing->element(0) == nullptr);
    CHECK(nothing->objectAt("int", 0x40) == nullptr);
}

TEST_CASE("Value.attributesThatCannotBeRead", "[symbols]")
{
    // Behind a form that nobody knows nothing of an entry can be read.
    auto const unknown = [](At name) {
        return Given { .name = name, .form = static_cast<dwarf::Form>(0x99), .value = {} };
    };
    auto made = Description {};
    auto const integer = made.integer();
    auto const withoutType = made.begin(Tag::StructureType, { named("A"), number(At::ByteSize, 4) });
    made.add(Tag::Member, { named("x"), unknown(At::DeclLine), ofType(integer) });
    made.end();
    auto const withoutPlace = made.begin(Tag::StructureType, { named("B"), number(At::ByteSize, 4) });
    made.add(Tag::Member, { named("x"), ofType(integer), unknown(At::DataMemberLocation) });
    made.end();
    auto stopped = Stopped { made };
    stopped.guest.put(0x40, 7, 4);
    CHECK(shown(Value { stopped.at(withoutType, 0x40) }) == "{ x = not available, ... = not available }");
    CHECK(shown(Value { stopped.at(withoutPlace, 0x40) }) == "{ x = not available, ... = not available }");
    CHECK(stopped.at(withoutPlace, 0x40)->children(0, 1).values.at(0).typeName() == "int");
}

TEST_CASE("Value.aConstantOfNoScalar", "[symbols]")
{
    // A number for a structure does not tell its members.
    auto made = Description {};
    auto const integer = made.integer();
    auto const pair = made.begin(Tag::StructureType, { named("Pair"), number(At::ByteSize, 8) });
    made.member("first", integer, 0);
    made.end();
    auto const holder = made.begin(Tag::StructureType, { named("Holder"), number(At::ByteSize, 4) });
    made.add(Tag::Variable,
             { named("fixed"), ofType(pair), flag(At::Declaration), number(At::ConstValue, 5) });
    made.end();
    auto stopped = Stopped { made };
    CHECK(shown(Value { stopped.at(holder, 0x40) }) == "{ fixed = not available }");
}

TEST_CASE("Value.membersOfUnnamedStructuresInEachOther", "[symbols]")
{
    // A member is found through 100 unnamed structures, but not through more than a compiler ever writes.
    auto made = Description {};
    auto const integer = made.integer();
    auto const nested = [&](std::size_t levels) {
        auto type = made.begin(Tag::StructureType, { number(At::ByteSize, 4) });
        made.member("deep", integer, 0);
        made.end();
        for ([[maybe_unused]] auto const level: std::views::iota(std::size_t { 1 }, levels))
        {
            auto const around = made.begin(Tag::StructureType, { number(At::ByteSize, 4) });
            made.add(Tag::Member, { ofType(type), number(At::DataMemberLocation, 0) });
            made.end();
            type = around;
        }
        return type;
    };
    auto const some = nested(100);
    auto const many = nested(detail::Types::MostStructures + 1);
    auto stopped = Stopped { made };
    stopped.guest.put(0x40, 7, 4);
    auto const found = stopped.at(some, 0x40)->member("deep");
    REQUIRE(found != nullptr);
    CHECK(found->text() == "7");
    CHECK(stopped.at(many, 0x40)->member("deep") == nullptr);
}

TEST_CASE("Value.moreMembersThanAreListed", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    auto const large = made.begin(Tag::StructureType, { named("Large"), number(At::ByteSize, 4) });
    auto const member = made.member("m", integer, 0);
    auto& section = made.builder().section(dwarf::SectionId::Info);
    auto const code = std::vector<std::byte> { section.view().begin() + member, section.view().end() };
    for ([[maybe_unused]] auto const each: std::views::iota(0U, detail::Types::MostMembers + 5))
        for (auto const byte: code)
            section.u8(std::to_integer<uint8_t>(byte));
    made.end();
    auto stopped = Stopped { made };
    auto const value = stopped.at(large, 0x40);
    // The last child says that there are more.
    CHECK(value->childCount() == detail::Types::MostMembers + uint64_t { 1 });
    CHECK(namesOf(value->children(detail::Types::MostMembers - 1, 5)) == Texts { "m", "..." });
}

TEST_CASE("Value.typesThatAreNotOfTheKindHaveNoParts", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    auto stopped = Stopped { made };
    auto const& types = stopped.context->types;
    auto share = detail::Types::MostEntries;
    CHECK(types.membersOf(types.of(std::nullopt), share)->places.empty());
    CHECK(types.enumeratorsOf(types.of(std::nullopt))->empty());
    CHECK(types.enumeratorsOf(stopped.type(integer))->empty());
}

namespace
{

/// A guest with all of the 4 GiB that 32 bits can address, of which only the last bytes are not 0.
class FullGuest final: public IGuest
{
  public:
    static constexpr auto Size = uint64_t { 1 } << 32U;

    /// @param last The last bytes of the memory.
    explicit FullGuest(std::string last): _last { std::move(last) } {}

    /// Where the last bytes begin.
    [[nodiscard]] uint64_t begin() const noexcept { return Size - _last.size(); }

    [[nodiscard]] std::expected<void, ReadError> readMemory(uint64_t address,
                                                            std::span<std::byte> into) override
    {
        if (address > Size || into.size() > Size - address)
            return std::unexpected { ReadError::OutsideMemory };
        for (auto& byte: into)
        {
            byte = address < begin()
                       ? std::byte { 0 }
                       : static_cast<std::byte>(_last[static_cast<std::size_t>(address - begin())]);
            ++address;
        }
        return {};
    }
    [[nodiscard]] std::optional<WasmBits> readWasm(WasmSpace /*space*/, uint32_t /*index*/) override
    {
        return std::nullopt;
    }
    [[nodiscard]] std::expected<void, WriteError> writeMemory(uint64_t /*address*/,
                                                              std::span<std::byte const> /*from*/) override
    {
        return std::unexpected { WriteError::NotWritable };
    }
    [[nodiscard]] std::expected<void, WriteError> writeWasm(WasmSpace /*space*/,
                                                            uint32_t /*index*/,
                                                            WasmBits const& /*value*/) override
    {
        return std::unexpected { WriteError::NotWritable };
    }
    [[nodiscard]] std::optional<uint64_t> functionAt(uint64_t /*tableIndex*/) override
    {
        return std::nullopt;
    }

  private:
    std::string _last;
};

} // namespace

TEST_CASE("Value.textAtTheEndOfTheMemory", "[symbols]")
{
    auto made = Description {};
    auto const pointer = made.leading(Tag::PointerType, made.base("char", Encoding::SignedChar, 1));
    auto const info = made.open();
    auto const shownAtTheEnd = [&](std::string const& last) {
        auto guest = FullGuest { last };
        auto names = detail::Names {};
        auto const context = std::make_shared<detail::ValueContext const>(detail::ValueContext {
            .types = detail::Types { names },
            .guest = guest,
            .functionName = [](uint64_t /*address*/) -> std::optional<std::string> { return std::nullopt; },
        });
        auto bits = WasmBits { .size = 4 };
        for (auto const byte: std::views::iota(0U, 4U))
            bits.bytes[byte] = static_cast<std::byte>(guest.begin() >> (8 * byte));
        auto const type = context->types.of(info.entryAt(pointer).value());
        auto const place =
            Place::of({ .pieces = { { .where = dwarf::Constant { .bytes = bits.bytes, .size = 4 } } } });
        return detail::DwarfValue { context, "value", type, place }.text();
    };
    // Its zero is the byte at 4 GiB - 1: of a short text, and of one that takes two reads.
    CHECK(shownAtTheEnd(std::string { "end" } + '\0') == R"("end")");
    auto const longer = std::string(70, 'x');
    CHECK(shownAtTheEnd(longer + '\0') == std::format(R"("{}")", longer));
    // Without a zero it is no text: nothing is read on from address 0.
    CHECK(shownAtTheEnd("end") == "0xfffffffd");
    CHECK(shownAtTheEnd(longer) == "0xffffffba");
}
