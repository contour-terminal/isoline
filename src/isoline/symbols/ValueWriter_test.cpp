// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/Expression.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/detail/DwarfValue.hpp>
#include <isoline/symbols/detail/Place.hpp>
#include <isoline/symbols/detail/Scalar.hpp>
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

namespace
{

constexpr auto NotWritable = SymbolErrorCode::NotWritable;
constexpr auto OutOfRange = SymbolErrorCode::OutOfRange;

/// Why a change was refused; nothing if it was made.
[[nodiscard]] std::optional<SymbolErrorCode> refusal(std::expected<void, SymbolError> const& result)
{
    return result.has_value() ? std::nullopt : std::optional { result.error().code };
}

/// A variable that is what a local holds.
[[nodiscard]] Place wholeLocal(uint32_t index)
{
    return Place::of(
        { .pieces = { { .where = dwarf::InWasm { .space = dwarf::WasmSpace::Local, .index = index } } } });
}

} // namespace

TEST_CASE("ValueWriter.scalars", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    auto const natural = made.base("unsigned int", Encoding::Unsigned, 4);
    auto const letter = made.base("char", Encoding::SignedChar, 1);
    auto const letter16 = made.base("char16_t", Encoding::UTF, 2);
    auto const truth = made.base("bool", Encoding::Boolean, 1);
    auto const wide = made.base("__int128", Encoding::Signed, 16);
    auto const single = made.base("float", Encoding::Float, 4);
    auto const twice = made.base("double", Encoding::Float, 8);
    auto const quad = made.base("long double", Encoding::Float, 16);
    auto const pointer = made.leading(Tag::PointerType, integer);
    made.begin(Tag::Namespace, { named("geometry") });
    auto const access =
        made.begin(Tag::EnumerationType, { named("Access"), ofType(natural), number(At::ByteSize, 4) });
    made.add(Tag::Enumerator, { named("Read"), number(At::ConstValue, 1) });
    made.add(Tag::Enumerator, { named("Execute"), number(At::ConstValue, 4) });
    made.end();
    made.end();
    auto stopped = Stopped { made };
    auto& guest = stopped.guest;

    struct Row
    {
        uint32_t type;
        std::string_view written;
        std::string_view text; ///< Afterwards; empty if it is refused.
    };
    auto const rows = std::to_array<Row>({
        { integer, "-2147483648", "-2147483648" },
        { integer, " +12 ", "12" },
        { integer, "0x7fffffff", "2147483647" },
        { integer, "2147483648", "" },
        { integer, "-2147483649", "" },
        { integer, "0xffffffff", "" },
        { integer, "", "" },
        { integer, "-", "" },
        { integer, "--1", "" },
        { integer, "1 2", "" },
        { integer, "1.5", "" },
        { integer, "0x", "" },
        { integer, "0X1f", "31" },
        { integer, "'x'", "" },
        { natural, "4294967295", "4294967295" },
        { natural, "4294967296", "" },
        { natural, "-1", "" },
        { natural, "-0", "0" },
        { letter, "'x'", "120 'x'" },
        { letter, "'\\n'", "10 '\\n'" },
        { letter, "-5 '\\xfb'", "-5 '\\xfb'" },
        { letter, "-128", "-128 '\\x80'" },
        { letter, "128", "" },
        { letter, "66 'A'", "" },
        { letter, "'xy'", "" },
        { letter16, "'\u20ac'", "8364 '\u20ac'" },
        { truth, "true", "true" },
        { truth, "false", "false" },
        { truth, "1", "true" },
        { truth, "7", "" },
        { truth, "yes", "" },
        { wide, "-170141183460469231731687303715884105728", "-170141183460469231731687303715884105728" },
        { wide, "170141183460469231731687303715884105728", "" },
        { wide, "-170141183460469231731687303715884105729", "" },
        { single, "0.1", "0.1" },
        { single, "-0", "-0" },
        { single, "1e39", "" },
        // Beside the middle of two floats, where the nearest double lies.
        { single, "1.0000000596046447754", "1.0000001" },
        { single, "10000000596046447754e-19", "1.0000001" },
        { single, "1.000000059604644775390625", "1" },
        { single, "-1.17549435e-38", "-1.1754944e-38" },
        { single, "3.4028235677973366e+38", "3.4028235e+38" },
        { single, "3.4028235677973367e+38", "" },
        { single, "0e99999999999999999999", "0" },
        { single, "1.5e-1000", "0" },
        { twice, "-2.5e-3", "-0.0025" },
        { twice, "12", "12" },
        { twice, "inf", "inf" },
        { single, "inf", "inf" },
        { single, "-inf", "-inf" },
        { single, "nan", "nan" },
        { twice, "-inf", "-inf" },
        { twice, "nan", "nan" },
        { twice, "1e999", "" },
        { twice, "true", "" },
        { twice, "+2", "2" },
        { twice, "", "" },
        { letter16, "'\U0001f600'", "" },
        { twice, "[1]", "" },
        { twice, ".5", "" },
        { pointer, "null", "null" },
        { pointer, "0x100", "0x100" },
        { pointer, "0x100000000", "" },
        { access, "Execute", "Execute" },
        { access, "Read | Execute", "Read | Execute" },
        { access, "Access::Read", "Read" },
        { access, "geometry::Access::Read", "Read" },
        { access, "Other::Read", "" },
        { access, "Write", "" },
        { access, "Read |", "" },
        { access, "8", "8" },
    });
    for (auto const& row: rows)
    {
        CAPTURE(row.written);
        std::ranges::fill(guest.memory, std::byte { 0x5a });
        auto const value = stopped.at(row.type, 0x40);
        auto const before = value->text();
        CHECK(refusal(value->write(row.written))
              == (row.text.empty() ? std::optional { OutOfRange } : std::nullopt));
        CHECK(value->text() == (row.text.empty() ? before : row.text));
        // What is beside it stays.
        CHECK(guest.get(0x3f, 1) == 0x5a);
        CHECK(guest.get(0x40 + *value->byteSize(), 1) == 0x5a);
    }
    auto const refused = stopped.at(quad, 0x40)->write("1");
    CHECK(refusal(refused) == NotWritable);
    CHECK(refused.error().detail == "a real number of 128 bits is only shown");
}

TEST_CASE("ValueWriter.enumeratorsAsTheyAreShown", "[symbols]")
{
    // Damaged names: what is shown of them can be written as it stands.
    auto made = Description {};
    auto const natural = made.base("unsigned int", Encoding::Unsigned, 4);
    auto const type =
        made.begin(Tag::EnumerationType, { named("Damaged"), ofType(natural), number(At::ByteSize, 4) });
    auto const names = std::to_array<std::pair<std::string_view, uint32_t>>({
        { "\xa4\x11", 1 },
        { "Up | Down", 2 },
        { " a::b ", 3 },
        { "\x01", 5 },
        { "\\x01", 6 },
        { "Twice", 8 },
        { "Twice", 8 },
        { " ", 16 },
    });
    for (auto const& [name, value]: names)
        made.add(Tag::Enumerator, { named(name), number(At::ConstValue, value) });
    made.end();
    auto stopped = Stopped { made };
    auto const value = stopped.at(type, 0x40);
    for (auto const each: { 1U, 2U, 3U, 8U })
    {
        stopped.guest.put(0x40, each, 4);
        auto const text = value->text();
        CAPTURE(each, text);
        stopped.guest.put(0x40, 0, 4);
        CHECK_FALSE(refusal(value->write(text)).has_value());
        CHECK(stopped.guest.get(0x40, 4) == each);
        CHECK(value->text() == text);
    }
    CHECK_FALSE(refusal(value->write("Damaged::Twice")).has_value());
    // The bytes themselves are as good.
    CHECK_FALSE(refusal(value->write("\xa4\x11")).has_value());
    CHECK(stopped.guest.get(0x40, 4) == 1);
    CHECK(value->text() == "\\xa4\\x11");
    // Two have the same text, and nobody can tell which is meant.
    for (auto const* const text: { "\\x01", "Damaged::\\x01", "Twice | \\x01" })
    {
        CAPTURE(text);
        auto const refusedOne = value->write(text);
        REQUIRE_FALSE(refusedOne.has_value());
        CHECK(refusedOne.error().code == OutOfRange);
        CHECK(refusedOne.error().detail == "several of its enumerators are shown as `\\x01`");
    }
    CHECK(stopped.guest.get(0x40, 4) == 1);
    // One of blanks is none.
    stopped.guest.put(0x40, 16, 4);
    CHECK(value->text() == "16");
    CHECK(refusal(value->write(" ")) == OutOfRange);
}

TEST_CASE("ValueWriter.whatAnEnumeratorIsShownAsMeansIt", "[symbols]")
{
    /// An enumeration, and how its values are shown.
    struct Row
    {
        std::string_view what;
        std::vector<std::pair<std::string_view, uint32_t>> enumerators;
        std::vector<std::pair<uint32_t, std::string_view>> shown;
    };
    auto const rows = std::vector<Row> {
        { "ordinary names",
          { { "add", 3 }, { "or", 4 }, { "x", 5 } },
          { { 3, "add" }, { 4, "or" }, { 5, "x" } } },
        // A person would take these for numbers, whatever they stand for.
        { "names like numbers",
          { { "7", 4 }, { "-1", 5 }, { "0x7", 6 }, { "9", 9 } },
          { { 4, "4" }, { 5, "5" }, { 6, "6" }, { 7, "7" }, { 9, "9" } } },
        { "a name like flags",
          { { "Left", 1 }, { "Left | Right", 2 }, { "Right", 4 } },
          { { 1, "Left" }, { 2, "2" }, { 3, "3" }, { 5, "Left | Right" } } },
        { "a name with a bar that reads as nothing else", { { "Up | Down", 3 } }, { { 3, "Up | Down" } } },
        // Each of its parts would be looked for among all enumerators, though all of them mean its value.
        { "a name of many parts", { { "Up|Up|Up|Up|Up|Up", 4 }, { "Up", 4 } }, { { 4, "4" } } },
        { "a name of as many as are looked for",
          { { "Up|Up|Up|Up|Up", 4 }, { "Up", 4 } },
          { { 4, "Up|Up|Up|Up|Up" } } },
        { "flags with colons", { { "Right", 4 }, { "a::b", 8 } }, { { 8, "a::b" }, { 12, "Right | a::b" } } },
    };
    for (auto const& row: rows)
    {
        auto made = Description {};
        auto const natural = made.base("unsigned int", Encoding::Unsigned, 4);
        auto const type =
            made.begin(Tag::EnumerationType, { named("E"), ofType(natural), number(At::ByteSize, 4) });
        for (auto const& [name, value]: row.enumerators)
            made.add(Tag::Enumerator, { named(name), number(At::ConstValue, value) });
        made.end();
        auto stopped = Stopped { made };
        auto const value = stopped.at(type, 0x40);
        for (auto const& [bits, text]: row.shown)
        {
            CAPTURE(row.what, bits, text);
            stopped.guest.put(0x40, bits, 4);
            CHECK(value->text() == text);
            stopped.guest.put(0x40, 0, 4);
            CHECK_FALSE(refusal(value->write(text)).has_value());
            CHECK(stopped.guest.get(0x40, 4) == bits);
        }
    }
}

TEST_CASE("ValueWriter.aNameWithABarAmongFlags", "[symbols]")
{
    auto made = Description {};
    auto const natural = made.base("unsigned int", Encoding::Unsigned, 4);
    auto const type =
        made.begin(Tag::EnumerationType, { named("E"), ofType(natural), number(At::ByteSize, 4) });
    made.add(Tag::Enumerator, { named("Left"), number(At::ConstValue, 1) });
    made.add(Tag::Enumerator, { named("a|b"), number(At::ConstValue, 2) });
    made.end();
    auto stopped = Stopped { made };
    auto const value = stopped.at(type, 0x40);
    stopped.guest.put(0x40, 3, 4);
    CHECK(value->text() == "3");
    auto const written = value->write("Left | a|b");
    REQUIRE_FALSE(written.has_value());
    CHECK(written.error().code == OutOfRange);
    CHECK(written.error().detail.contains("write the number"));
    CHECK(value->write("a|b").has_value());
    CHECK(stopped.guest.get(0x40, 4) == 2);
}

TEST_CASE("ValueWriter.refused", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    auto const point = made.begin(Tag::StructureType, { named("Point"), number(At::ByteSize, 4) });
    made.member("x", integer, 0);
    made.end();
    auto const array = made.array(integer, { 1 });
    auto const reference = made.leading(Tag::ReferenceType, integer);
    auto const toFunction = made.leading(Tag::ReferenceType, made.add(Tag::SubroutineType, {}));
    auto const longer = made.base("long long", Encoding::Signed, 8);
    auto stopped = Stopped { made };
    auto& guest = stopped.guest;
    auto const constant =
        Place::of({ .pieces = { { .where = dwarf::Constant { .bytes = {}, .size = 8 } } } });
    CHECK(refusal(stopped.at(point, 0x40)->write("1")) == NotWritable);
    CHECK(refusal(stopped.at(array, 0x40)->write("1")) == NotWritable);
    CHECK(refusal(stopped.value(integer, constant)->write("1")) == NotWritable);
    CHECK(refusal(stopped.value(integer, constant)->write("nonsense")) == NotWritable);
    CHECK(refusal(stopped.value(integer, Place {})->write("1")) == NotWritable);
    CHECK(refusal(stopped.value(integer, wholeLocal(3))->write("1")) == NotWritable);
    CHECK(refusal(stopped.at(integer, 0xfffe)->write("1")) == NotWritable);
    // A global of the fake guest is constant.
    guest.wasm[{ WasmSpace::Global, 0 }] = { .bytes = {}, .size = 4 };
    auto const global =
        Place::of({ .pieces = { { .where = dwarf::InWasm { dwarf::WasmSpace::Global, 0 } } } });
    CHECK(stopped.value(integer, global)->text() == "0");
    CHECK(refusal(stopped.value(integer, global)->write("1")) == NotWritable);
    // Each says why.
    auto const why = [](auto const& value) {
        return value->write("1").error().detail;
    };
    CHECK(why(stopped.at(point, 0x40)) == "it is made of parts, which are changed one by one");
    CHECK(why(stopped.value(integer, constant))
          == "the program does not keep it: it is computed, or a constant");
    CHECK(why(stopped.value(integer, Place {})) == "not available");
    CHECK(why(stopped.at(integer, 0xfffe)) == "outside of the memory");
    CHECK(why(stopped.value(integer, global)) == "the program holds it where nothing can change it");
    CHECK(why(stopped.at(reference, 0x40)) == "null");
    CHECK(why(stopped.at(toFunction, 0x60)) == "a reference stays with its function");
    // A constant one after a local that could be changed: the local gets its value back.
    auto const wide = stopped.value(
        longer,
        Place::of(
            { .pieces = { { .where = dwarf::InWasm { dwarf::WasmSpace::Local, 0 }, .bitSize = 32 },
                          { .where = dwarf::InWasm { dwarf::WasmSpace::Global, 0 }, .bitSize = 32 } } }));
    guest.setLocal(0, 7, 4);
    CHECK(refusal(wide->write("1")) == NotWritable);
    CHECK(guest.local(0) == 7);
    // Through a reference; a null one leads nowhere.
    CHECK(refusal(stopped.at(reference, 0x40)->write("1")) == NotWritable);
    // A reference to a function refers to that one for good.
    guest.put(0x60, 5, 4);
    CHECK(refusal(stopped.at(toFunction, 0x60)->write("6")) == NotWritable);
    CHECK(guest.get(0x60, 4) == 5);
    guest.put(0x40, 0x80, 4);
    CHECK_FALSE(refusal(stopped.at(reference, 0x40)->write("9")).has_value());
    CHECK(guest.get(0x80, 4) == 9);
    CHECK(guest.get(0x40, 4) == 0x80);
}

TEST_CASE("ValueWriter.bitFields", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    auto const wide = made.base("unsigned long long", Encoding::Unsigned, 8);
    auto const flags = made.begin(Tag::StructureType, { named("Flags"), number(At::ByteSize, 16) });
    made.add(Tag::Member,
             { named("small"), ofType(integer), number(At::BitSize, 7), number(At::DataBitOffset, 3) });
    made.add(Tag::Member,
             { named("large"), ofType(wide), number(At::BitSize, 61), number(At::DataBitOffset, 13) });
    auto const color = made.begin(Tag::EnumerationType, { ofType(integer), number(At::ByteSize, 4) });
    made.add(Tag::Enumerator, { named("Small"), number(At::ConstValue, 1) });
    made.add(Tag::Enumerator, { named("Large"), number(At::ConstValue, 4) });
    made.end();
    auto const letter = made.base("char16_t", Encoding::UTF, 2);
    made.add(Tag::Member,
             { named("color"), ofType(color), number(At::BitSize, 2), number(At::DataBitOffset, 80) });
    made.add(Tag::Member,
             { named("letter"), ofType(letter), number(At::BitSize, 7), number(At::DataBitOffset, 82) });
    made.end();
    auto stopped = Stopped { made };
    auto& guest = stopped.guest;
    std::ranges::fill(guest.memory, std::byte { 0xff });
    // What the type has, but not so few bits of it.
    auto const narrow = stopped.at(flags, 0x40);
    CHECK_FALSE(refusal(narrow->member("color")->write("Small")).has_value());
    CHECK(narrow->member("color")->text() == "Small");
    CHECK(refusal(narrow->member("color")->write("Large")) == OutOfRange);
    CHECK_FALSE(refusal(narrow->member("letter")->write("'A'")).has_value());
    CHECK(refusal(narrow->member("letter")->write("'\u00e9'")) == OutOfRange);
    CHECK(narrow->member("letter")->text() == "65 'A'");
    CHECK(narrow->member("color")->text() == "Small");
    std::ranges::fill(guest.memory, std::byte { 0xff });

    auto const value = stopped.at(flags, 0x40);
    CHECK_FALSE(refusal(value->member("small")->write("-64")).has_value());
    CHECK(value->member("small")->text() == "-64");
    CHECK(guest.get(0x40, 8) == (~uint64_t { 0 } & ~(uint64_t { 0x3f } << 3U)));
    CHECK(refusal(value->member("small")->write("64")) == OutOfRange);
    CHECK_FALSE(refusal(value->member("large")->write("0")).has_value());
    CHECK(value->member("small")->text() == "-64");
    CHECK(guest.get(0x48, 8) == ~uint64_t { 0x3ff });
    CHECK(guest.get(0x40, 8) == (uint64_t { 0x1fff } & ~(uint64_t { 0x3f } << 3U)));
}

TEST_CASE("ValueWriter.placesTellVariablesApart", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    auto const natural = made.base("unsigned int", Encoding::Unsigned, 4);
    auto const flags = made.begin(Tag::StructureType, { named("Flags"), number(At::ByteSize, 16) });
    for (auto const& [name, first]: { std::pair { "low", 3 }, std::pair { "high", 80 } })
        made.add(Tag::Member,
                 { named(name), ofType(integer), number(At::BitSize, 7), number(At::DataBitOffset, first) });
    made.end();
    auto stopped = Stopped { made };
    auto const placeAt = [&](auto type, uint64_t address) {
        return stopped.at(type, address)->place();
    };
    REQUIRE(placeAt(integer, 0x40).has_value());
    CHECK(placeAt(integer, 0x40) == placeAt(integer, 0x40));
    CHECK(placeAt(integer, 0x40) != placeAt(integer, 0x44));
    CHECK(placeAt(integer, 0x40) != placeAt(natural, 0x40));
    // A bit field has no address, but it has a place.
    auto const fieldAt = [&](uint64_t address, std::string_view name) {
        return stopped.at(flags, address)->member(name)->place();
    };
    REQUIRE(fieldAt(0x40, "low").has_value());
    CHECK(fieldAt(0x40, "low") == fieldAt(0x40, "low"));
    CHECK(fieldAt(0x40, "low") != fieldAt(0x40, "high"));
    CHECK(fieldAt(0x40, "low") != fieldAt(0x50, "low"));
    // Of what is kept in locals, the first part counts.
    CHECK(wholeLocal(1).identity() == ValuePlace { .space = ValuePlace::Space::Local, .at = 1 });
    CHECK(wholeLocal(1).within(4).identity()
          == ValuePlace { .space = ValuePlace::Space::Local, .at = 1, .bit = 32 });
    CHECK_FALSE(Place {}.identity().has_value());
}

TEST_CASE("ValueWriter.locals", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    auto const letter = made.base("signed char", Encoding::SignedChar, 1);
    auto const byte = made.base("unsigned char", Encoding::UnsignedChar, 1);
    auto const wide = made.base("long long", Encoding::Signed, 8);
    auto const single = made.base("float", Encoding::Float, 4);
    auto const pair = made.begin(Tag::StructureType, { named("Pair"), number(At::ByteSize, 2) });
    made.member("first", letter, 0);
    made.member("second", letter, 1);
    made.end();
    auto stopped = Stopped { made };
    auto& guest = stopped.guest;

    guest.setLocal(0, 5, 4);
    CHECK_FALSE(refusal(stopped.value(integer, wholeLocal(0))->write("-6")).has_value());
    CHECK(guest.local(0) == 0xffff'fffa);
    CHECK_FALSE(refusal(stopped.value(single, wholeLocal(0))->write("1.5")).has_value());
    CHECK(guest.local(0) == std::bit_cast<uint32_t>(1.5F));

    // The bits above a narrow variable go along with its sign, as the compiler has them.
    guest.setLocal(0, 5, 4);
    CHECK_FALSE(refusal(stopped.value(letter, wholeLocal(0))->write("-1")).has_value());
    CHECK(guest.local(0) == 0xffff'ffff);
    CHECK_FALSE(refusal(stopped.value(letter, wholeLocal(0))->write("7")).has_value());
    CHECK(guest.local(0) == 7);
    CHECK_FALSE(refusal(stopped.value(byte, wholeLocal(0))->write("200")).has_value());
    CHECK(guest.local(0) == 200);
    // Where they are something else, nobody knows what, they stay.
    guest.setLocal(0, 0x1234'5605, 4);
    CHECK_FALSE(refusal(stopped.value(letter, wholeLocal(0))->write("-1")).has_value());
    CHECK(guest.local(0) == 0x1234'56ff);
    // The bits above a member are its neighbour's.
    guest.setLocal(0, 5, 4);
    CHECK_FALSE(refusal(stopped.value(pair, wholeLocal(0))->member("first")->write("-1")).has_value());
    CHECK(guest.local(0) == 0xff);

    // Two parts of one local.
    guest.setLocal(2, 0x1111'2222'3333'4444, 8);
    auto const swapped = stopped.value(
        integer,
        Place::of(
            { .pieces = {
                  { .where = dwarf::InWasm { dwarf::WasmSpace::Local, 2 }, .bitSize = 16, .bitOffset = 32 },
                  { .where = dwarf::InWasm { dwarf::WasmSpace::Local, 2 }, .bitSize = 16 } } }));
    CHECK_FALSE(refusal(swapped->write("0x0abc0def")).has_value());
    CHECK(guest.local(2) == 0x1111'0def'3333'0abc);

    // In two pieces: both are changed, or none is.
    auto const inTwo = [](dwarf::Piece const& upper) {
        return Place::of({ .pieces = { { .where = dwarf::InMemory { 0x40 }, .bitSize = 32 }, upper } });
    };
    guest.setLocal(1, 0xaaaa'aaaa'bbbb'bbbb, 8);
    guest.put(0x40, 1, 4);
    auto const split = stopped.value(
        wide,
        inTwo({ .where = dwarf::InWasm { dwarf::WasmSpace::Local, 1 }, .bitSize = 32, .bitOffset = 16 }));
    CHECK_FALSE(refusal(split->write("0x1234567890")).has_value());
    CHECK(split->text() == "78187493520");
    CHECK(guest.get(0x40, 4) == 0x3456'7890);
    CHECK(guest.local(1) == 0xaaaa'0000'0012'bbbb);

    guest.wasm[{ WasmSpace::Global, 0 }] = { .bytes = {}, .size = 4 };
    for (auto const& upper:
         { dwarf::Piece { .where = dwarf::InWasm { dwarf::WasmSpace::Global, 0 }, .bitSize = 32 },
           dwarf::Piece { .where = dwarf::Constant { .bytes = {}, .size = 4 }, .bitSize = 32 } })
    {
        auto const value = stopped.value(wide, inTwo(upper));
        CHECK(value->text() == "878082192");
        CHECK(refusal(value->write("1")) == NotWritable);
        CHECK(value->text() == "878082192");
    }
}

TEST_CASE("ValueWriter.whatIsNoScalarHasNoText", "[symbols]")
{
    auto made = Description {};
    auto const structure = made.add(Tag::StructureType, { named("S"), number(At::ByteSize, 4) });
    auto stopped = Stopped { made };
    auto const type = stopped.type(structure);
    CHECK_FALSE(detail::isScalar(type.kind));
    CHECK_FALSE(detail::scalarText(stopped.context->types, type, 32, {}).has_value());
    CHECK(detail::parseScalar(stopped.context->types, type, 32, "1").error().code == NotWritable);
}
