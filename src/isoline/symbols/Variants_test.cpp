// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <initializer_list>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/Expression.hpp>
#include <isoline/dwarf/Unavailable.hpp>
#include <isoline/dwarf/testing/SectionBuilder.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/detail/DwarfValue.hpp>
#include <isoline/symbols/detail/Place.hpp>
#include <isoline/symbols/detail/Type.hpp>
#include <isoline/symbols/detail/VariantPart.hpp>
#include <isoline/symbols/testing/Description.hpp>
#include <isoline/symbols/testing/Stopped.hpp>

// Types of which each value has one of several variants, as rustc describes an enum whose variants have
// fields: `Option<i32>` is a structure with a DW_TAG_variant_part, in which each DW_TAG_variant has one
// member.

using namespace isoline::symbols;
using namespace isoline::symbols::testing;
namespace detail = isoline::symbols::detail;
namespace dwarf = isoline::dwarf;
using dwarf::At;
using dwarf::Encoding;
using dwarf::Form;
using dwarf::Tag;
using dwarf::testing::Bytes;

namespace
{

constexpr auto NotRead = std::string_view { "not available: what describes its variants cannot be read" };
constexpr auto NoneFits = std::string_view { "not available: its discriminant is that of no variant" };
constexpr auto NotOneMember =
    std::string_view { "not available: its variant is not described by one structure" };
constexpr auto NothingSays = std::string_view { "not available: nothing says which variant it is" };
constexpr auto MaybeAnother =
    std::string_view { "not available: its discriminant may be that of two variants" };
constexpr auto NoValue = std::string_view { "not available: its type has no values" };
constexpr auto TooMany = std::string_view { "not available: it has more variants than are read" };

constexpr auto MoreMembers = std::string_view { "the structure has more members than are read" };

/// A field of a variant.
struct Field
{
    std::string_view name;
    uint32_t type = 0;
    uint64_t offset = 0;
};

/// A variant and what picks it; nothing for the default one.
struct Picked
{
    std::string_view name;
    uint32_t type = 0;
    std::optional<Given> by {};
};

/// Adds the structure that holds the fields of a variant.
uint32_t fieldsOf(Description& made, std::string_view name, std::initializer_list<Field> fields)
{
    auto const result = made.begin(Tag::StructureType, { named(name), number(At::ByteSize, 16) });
    for (auto const& field: fields)
        made.member(field.name, field.type, field.offset);
    made.end();
    return result;
}

/// Adds a variant.
void addVariant(Description& made, Picked const& variant)
{
    if (variant.by.has_value())
        made.begin(Tag::Variant, { *variant.by });
    else
        made.begin(Tag::Variant, {});
    made.member(variant.name, variant.type, 0);
    made.end();
}

/// Adds a variant part as rustc writes it.
/// @param tag The type of the discriminant.
/// @param at Where the discriminant is.
void addPart(Description& made, uint32_t tag, std::vector<Picked> const& variants, uint64_t at = 0)
{
    auto const part = made.begin(Tag::VariantPart, { refers(At::Discr, 0) });
    made.retarget(
        part,
        made.add(Tag::Member, { ofType(tag), number(At::DataMemberLocation, at), flag(At::Artificial) }));
    for (auto const& variant: variants)
        addVariant(made, variant);
    made.end();
}

/// Adds an enum whose variants have fields.
uint32_t enumOf(Description& made, uint32_t tag, std::vector<Picked> const& variants, uint64_t bytes = 16)
{
    auto const result = made.begin(Tag::StructureType, { named("Enum"), number(At::ByteSize, bytes) });
    addPart(made, tag, variants);
    made.end();
    return result;
}

/// What picks a variant, as LLVM writes it.
[[nodiscard]] Given picks(uint64_t value)
{
    return number(At::DiscrValue, value);
}

/// Adds an enum without a discriminant, as rustc writes one of which a single variant has values.
uint32_t untoldEnumOf(Description& made, std::vector<Picked> const& variants)
{
    auto const result = made.begin(Tag::StructureType, { named("Enum"), number(At::ByteSize, 4) });
    made.begin(Tag::VariantPart, {});
    for (auto const& variant: variants)
        addVariant(made, variant);
    made.end();
    made.end();
    return result;
}

/// Adds `enum Never {}` as rustc writes it: a variant part without a discriminant and variants.
uint32_t never(Description& made)
{
    auto const result = made.begin(Tag::StructureType, { named("Never"), number(At::ByteSize, 0) });
    made.begin(Tag::VariantPart, {});
    made.end();
    made.end();
    return result;
}

/// Adds `enum Slot<E> { Id(u32), Free, Broken(E) }` as rustc writes it for an `Id` that is never 0 and an
/// `E` that has no values: Broken has the number 1, which is a value of `Id`, too.
uint32_t slotOf(Description& made, uint32_t broken)
{
    auto const tag = made.base("u32", Encoding::Unsigned, 4);
    return enumOf(made,
                  tag,
                  { { "Id", fieldsOf(made, "Id", { { "__0", tag, 0 } }), {} },
                    { "Free", fieldsOf(made, "Free", {}), picks(0) },
                    { "Broken", broken, picks(1) } },
                  4);
}

/// A list of values that picks a variant.
[[nodiscard]] Given listed(Bytes const& bytes)
{
    return { At::DiscrList, Form::Block, Bytes {}.uleb(bytes.size()).append(bytes) };
}

/// The names of all children.
[[nodiscard]] std::vector<std::string> childNames(Value const& value)
{
    auto result = std::vector<std::string> {};
    for (auto const& child: value.children(0, 100).values)
        result.push_back(child.name());
    return result;
}

/// Adds an array of so many dimensions of one element.
uint32_t deepArray(Description& made, uint32_t element, uint32_t dimensions)
{
    auto const type = made.begin(Tag::ArrayType, { ofType(element) });
    for ([[maybe_unused]] auto const dimension: std::views::iota(0U, dimensions))
        made.add(Tag::SubrangeType, { number(At::Count, 1) });
    made.end();
    return type;
}

using Texts = std::vector<std::string>;

/// `enum Shape { Empty, Circle(i32), Square { side: i32, name: String } }`.
uint32_t shape(Description& made)
{
    auto const integer = made.integer();
    auto const tag = made.base("u32", Encoding::Unsigned, 4);
    auto const text = fieldsOf(made, "String", { { "length", integer, 0 } });
    auto const empty = fieldsOf(made, "Empty", {});
    auto const circle = fieldsOf(made, "Circle", { { "__0", integer, 4 } });
    auto const square = fieldsOf(made, "Square", { { "side", integer, 4 }, { "name", text, 8 } });
    return enumOf(
        made,
        tag,
        { { "Empty", empty, picks(0) }, { "Circle", circle, picks(1) }, { "Square", square, picks(2) } });
}

} // namespace

TEST_CASE("Variants.theOneOfTheValueIsShown", "[symbols]")
{
    auto made = Description {};
    auto const type = shape(made);
    auto stopped = Stopped { made };
    stopped.guest.put(0x44, 6, 4);
    stopped.guest.put(0x48, 7, 4);
    // The same value all the time: what the program does to it counts at once.
    auto const value = Value { stopped.at(type, 0x40) };

    CHECK(value.text() == "Empty");
    CHECK(value.childCount() == 0U);
    CHECK(value.children(0, 100).values.empty());

    stopped.guest.put(0x40, 1, 4);
    CHECK(value.text() == "Circle(6)");
    CHECK(value.childCount() == 1U);
    CHECK(childNames(value) == Texts { "__0" });
    CHECK(value.children(0, 100).values.front().text() == "6");

    stopped.guest.put(0x40, 2, 4);
    CHECK(value.text() == "Square {\u2026}");
    CHECK(childNames(value) == Texts { "side", "name" });
    CHECK(childNames(value.children(1, 1).values.front()) == Texts { "length" });
    CHECK_FALSE(value.number().has_value());
    CHECK_FALSE(value.write("Empty").has_value());

    // A field can be changed.
    REQUIRE(value.children(0, 1).values.front().write("9").has_value());
    CHECK(stopped.guest.get(0x44, 4) == 9);
}

TEST_CASE("Variants.namesAreThoseOfTheActiveOne", "[symbols]")
{
    auto made = Description {};
    auto const type = shape(made);
    auto stopped = Stopped { made };
    stopped.guest.put(0x40, 1, 4);
    stopped.guest.put(0x44, 6, 4);
    auto const value = Value { stopped.at(type, 0x40) };
    auto const textOf = [&](std::string_view name) {
        auto const found = value.child(name);
        CHECK(found.certainty == Certainty::Certain);
        return found.value.has_value() ? found.value->text() : std::string { "none" };
    };
    CHECK(textOf("__0") == "6");
    CHECK(textOf("side") == "none");
    // The variant has a name, too, as a path such as `Circle.__0` needs.
    CHECK(textOf("Circle") == "{\u2026}");
    CHECK(textOf("Square") == "none");
    auto const circle = stopped.at(type, 0x40)->member("Circle");
    REQUIRE(circle != nullptr);
    REQUIRE(circle->member("__0") != nullptr);
    CHECK(circle->member("__0")->text() == "6");

    stopped.guest.put(0x40, 2, 4);
    CHECK(textOf("__0") == "none");
    CHECK(textOf("side") == "6");
    CHECK(textOf("Circle") == "none");

    // Nobody knows what one without a variant has.
    stopped.guest.put(0x40, 3, 4);
    auto const lost = value.child("side");
    CHECK_FALSE(lost.value.has_value());
    CHECK(lost.certainty == Certainty::Uncertain);
    CHECK(lost.detail == NoneFits);
}

TEST_CASE("Variants.aFieldHidesAVariantOfItsName", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    auto const tag = made.base("u32", Encoding::Unsigned, 4);
    auto const inner = fieldsOf(made, "Same", { { "Same", integer, 4 } });
    auto const type = enumOf(made, tag, { { "Same", inner, picks(0) } });
    auto stopped = Stopped { made };
    stopped.guest.put(0x44, 6, 4);
    REQUIRE(stopped.at(type, 0x40)->member("Same") != nullptr);
    CHECK(stopped.at(type, 0x40)->member("Same")->text() == "6");
}

TEST_CASE("Variants.theDefaultOneCountsWhereNoValueFits", "[symbols]")
{
    // `Option<Box<i32>>`: the pointer is the discriminant.
    auto made = Description {};
    auto const integer = made.integer();
    auto const tag = made.base("u32", Encoding::Unsigned, 4);
    auto const box = made.add(Tag::PointerType, { named("Box<i32>"), ofType(integer) });
    auto const none = fieldsOf(made, "None", {});
    auto const some = fieldsOf(made, "Some", { { "__0", box, 0 } });
    auto const optional = enumOf(made, tag, { { "None", none, picks(0) }, { "Some", some, {} } });
    // An enum of its own with a text in it, whose capacity never has the highest bit.
    auto const niche = enumOf(made,
                              tag,
                              { { "First", none, picks(0x8000'0000) },
                                { "Text", some, {} },
                                { "Second", none, picks(0x8000'0001) } });
    auto stopped = Stopped { made };
    CHECK(stopped.text(optional, 0) == "None");
    CHECK(stopped.text(optional, 0x80) == "Some(0x80)");
    CHECK(stopped.text(niche, 0x8000'0000) == "First");
    CHECK(stopped.text(niche, 0x8000'0001) == "Second");
    CHECK(stopped.text(niche, 0x8000'0002) == "Text(0x80000002)");
    CHECK(stopped.text(niche, 0) == "Text(null)");
}

TEST_CASE("Variants.withoutOneThatFitsNoneIsShown", "[symbols]")
{
    auto made = Description {};
    auto const type = shape(made);
    auto stopped = Stopped { made };
    CHECK(stopped.text(type, 3) == NoneFits);
    auto const value = stopped.at(type, 0x40);
    CHECK(value->childCount() == 0U);
    CHECK(value->children(0, 100).values.empty());
    CHECK_FALSE(value->number().has_value());
}

TEST_CASE("Variants.withoutItsDiscriminantNoneIsShown", "[symbols]")
{
    auto made = Description {};
    auto const type = shape(made);
    auto stopped = Stopped { made };
    auto const pieces = [&](dwarf::Unavailable const& missing) {
        auto const number = dwarf::Constant { .size = 4 };
        return stopped.value(type,
                             detail::Place::of({ .pieces = { { .where = missing, .bitSize = 32 },
                                                             { .where = number, .bitSize = 32 } } }));
    };
    // The optimiser has kept the fields alone.
    auto const value = pieces({});
    CHECK(value->text() == "not available");
    CHECK(value->childCount() == 0U);
    CHECK(Value { value }.child("__0").certainty == Certainty::Uncertain);
    CHECK(stopped.at(type, 0xffff'fff0)->text() == "outside of the memory");
}

TEST_CASE("Variants.discriminantsHaveAWidthAndASign", "[symbols]")
{
    auto const data = [](Form form, uint64_t value, std::size_t size) {
        return Given { At::DiscrValue, form, Bytes {}.word(value, size) };
    };
    struct Row
    {
        std::string_view what;
        Encoding encoding;
        uint64_t bytes;
        Given by;
        uint64_t low;
        std::string_view text;
    };
    auto const all = ~uint64_t { 0 };
    auto const rows = std::to_array<Row>({
        { "1 byte", Encoding::Unsigned, 1, data(Form::Data1, 0xff, 1), all, "It" },
        { "2 bytes", Encoding::Unsigned, 2, data(Form::Data2, 0xffff, 2), all, "It" },
        { "4 bytes", Encoding::Unsigned, 4, data(Form::Data4, 0xffff'ffff, 4), all, "It" },
        { "8 bytes", Encoding::Unsigned, 8, data(Form::Data8, all, 8), all, "It" },
        { "the bytes behind do not count", Encoding::Unsigned, 1, picks(5), 0x0705, "It" },
        { "but all of its own do", Encoding::Unsigned, 2, picks(5), 0x0705, NoneFits },
        { "a short form has no sign here", Encoding::Unsigned, 2, data(Form::Data1, 0xff, 1), 0x00ff, "It" },
        { "so it is not all bits", Encoding::Unsigned, 2, data(Form::Data1, 0xff, 1), 0xffff, NoneFits },
        { "a short form has one here", Encoding::Signed, 2, data(Form::Data1, 0xfd, 1), 0xfffd, "It" },
        { "so it is not 253", Encoding::Signed, 2, data(Form::Data1, 0xfd, 1), 0x00fd, NoneFits },
        { "-3 of 1 byte", Encoding::Signed, 1, negative(At::DiscrValue, -3), 0xfd, "It" },
        { "-3 of 4 bytes", Encoding::Signed, 4, negative(At::DiscrValue, -3), all - 2, "It" },
        { "-3 of 8 bytes", Encoding::Signed, 8, data(Form::Data1, 0xfd, 1), all - 2, "It" },
        { "with a sign for one without", Encoding::Unsigned, 1, negative(At::DiscrValue, -1), 0xff, "It" },
        { "without a sign for one with", Encoding::Signed, 8, picks(all), all, "It" },
        { "a character", Encoding::UTF, 4, picks(0x11'0000), 0x11'0000, "It" },
        { "a bool", Encoding::Boolean, 1, picks(2), 2, "It" },
        { "too large", Encoding::Unsigned, 1, picks(0x105), 5, NotRead },
        { "too low", Encoding::Signed, 1, negative(At::DiscrValue, -129), 0x7f, NotRead },
        { "a floating-point number", Encoding::Float, 4, picks(0), 0, NotRead },
        { "bytes", Encoding::Unsigned, 2, { At::DiscrValue, Form::Block1, Bytes {}.u8(2).u16(7) }, 7, "It" },
        { "too few bytes",
          Encoding::Unsigned,
          2,
          { At::DiscrValue, Form::Block1, Bytes {}.u8(1).u8(7) },
          7,
          NotRead },
        { "a name", Encoding::Unsigned, 2, named("7", At::DiscrValue), 7, NotRead },
    });
    for (auto const& row: rows)
    {
        CAPTURE(row.what);
        auto made = Description {};
        auto const tag = made.base("tag", row.encoding, row.bytes);
        auto const nothing = fieldsOf(made, "Nothing", {});
        auto const type = enumOf(made, tag, { { "It", nothing, row.by } });
        auto stopped = Stopped { made };
        CHECK(stopped.text(type, row.low) == row.text);
    }
}

TEST_CASE("Variants.discriminantsOf16Bytes", "[symbols]")
{
    auto made = Description {};
    auto const tag = made.base("u128", Encoding::Unsigned, 16);
    auto const nothing = fieldsOf(made, "Nothing", {});
    auto const type =
        enumOf(made,
               tag,
               { { "Low", nothing, picks(7) },
                 { "High", nothing, Given { At::DiscrValue, Form::Data16, Bytes {}.u64(7).u64(1) } } });
    auto stopped = Stopped { made };
    CHECK(stopped.text(type, 7) == "Low");
    stopped.guest.put(0x48, 1, 8);
    CHECK(stopped.at(type, 0x40)->text() == "High");
    stopped.guest.put(0x48, uint64_t { 1 } << 63U, 8);
    CHECK(stopped.at(type, 0x40)->text() == NoneFits);
}

TEST_CASE("Variants.discriminantsOf16BytesWithASign", "[symbols]")
{
    auto made = Description {};
    auto const tag = made.base("i128", Encoding::Signed, 16);
    auto const nothing = fieldsOf(made, "Nothing", {});
    auto const type = enumOf(made,
                             tag,
                             { { "Negative", nothing, negative(At::DiscrValue, -2) },
                               { "Around", nothing, listed(Bytes {}.u8(1).sleb(-1).sleb(1)) } });
    auto stopped = Stopped { made };
    auto const textOf = [&](uint64_t low, uint64_t high) {
        stopped.guest.put(0x40, low, 8);
        stopped.guest.put(0x48, high, 8);
        return stopped.at(type, 0x40)->text();
    };
    auto const all = ~uint64_t { 0 };
    CHECK(textOf(all - 1, all) == "Negative");
    CHECK(textOf(all, all) == "Around");
    CHECK(textOf(1, 0) == "Around");
    CHECK(textOf(all, 0) == NoneFits);
    CHECK(textOf(all - 1, 0) == NoneFits);
}

TEST_CASE("Variants.inOthersStructuresAndArrays", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    auto const tag = made.base("u8", Encoding::Unsigned, 1);
    auto const none = fieldsOf(made, "None", {});
    auto const some = fieldsOf(made, "Some", { { "__0", integer, 4 } });
    auto const inner = enumOf(made, tag, { { "None", none, picks(0) }, { "Some", some, picks(1) } }, 8);
    auto const someInner = fieldsOf(made, "Some", { { "__0", inner, 0 } });
    // `Option<Option<i32>>`: the tag of the inner one tells about the outer one, too.
    auto const outer = enumOf(made, tag, { { "None", none, picks(2) }, { "Some", someInner, {} } }, 8);
    auto const holder = made.begin(Tag::StructureType, { named("Holder"), number(At::ByteSize, 12) });
    made.member("id", integer, 0);
    made.member("inner", inner, 4);
    made.end();
    auto const row = made.array(inner, { 2 });
    auto const optionalRow =
        enumOf(made, tag, { { "Some", fieldsOf(made, "Some", { { "__0", row, 0 } }), {} } });
    auto stopped = Stopped { made };

    CHECK(stopped.text(outer, 2) == "None");
    CHECK(stopped.text(outer, 0) == "Some(None)");
    CHECK(stopped.text(outer, 0x6'0000'0001) == "Some(Some(6))");
    CHECK(stopped.text(outer, 3) == std::format("Some({})", NoneFits));

    stopped.guest.put(0x40, 5, 4);
    stopped.guest.put(0x44, 0x7'0000'0001, 8);
    CHECK(shown(Value { stopped.at(holder, 0x40) }) == "{ id = 5, inner = Some(7) }");

    stopped.guest.put(0x40, 0x8'0000'0001, 8);
    stopped.guest.put(0x48, 0, 8);
    CHECK(shown(Value { stopped.at(row, 0x40) }) == "{ [0] = Some(8), [1] = None }");
    CHECK(stopped.at(optionalRow, 0x40)->text() == "Some({\u2026})");
}

TEST_CASE("Variants.textsHaveAFewFields", "[symbols]")
{
    auto made = Description {};
    auto const byte = made.base("u8", Encoding::Unsigned, 1);
    auto const many = made.begin(Tag::StructureType, { named("Many"), number(At::ByteSize, 10) });
    auto const names = std::to_array<std::string_view>(
        { "__0", "__1", "__2", "__3", "__4", "__5", "__6", "__7", "__8", "__9" });
    for (auto const index: std::views::iota(std::size_t { 0 }, names.size()))
        made.member(names.at(index), byte, 0);
    made.end();
    auto const type = enumOf(made, byte, { { "Many", many, {} } });
    // This one has more fields than are read.
    auto const cut = made.begin(Tag::StructureType, { named("Cut"), number(At::ByteSize, 10) });
    made.member("__0", byte, 0);
    made.addMany(Tag::Member, detail::Types::MostMembers);
    made.end();
    auto const unended = enumOf(made, byte, { { "Cut", cut, {} } });

    // Rust has no type that holds itself, but damaged debug information may.
    auto const endless = made.begin(Tag::StructureType, { named("Endless"), number(At::ByteSize, 1) });
    auto const field = made.add(Tag::Member, { named("__0"), ofType(0) });
    made.end();
    auto const holdsItself = enumOf(made, byte, { { "Again", endless, {} } });
    made.retarget(field, holdsItself);

    auto stopped = Stopped { made };
    CHECK(stopped.text(type, 1) == "Many(1, 1, 1, 1, 1, 1, 1, 1, \u2026)");
    CHECK(stopped.at(type, 0x40)->childCount() == 10U);
    CHECK(stopped.text(unended, 1).ends_with(", \u2026)"));
    auto const beyond = Value { stopped.at(unended, 0x40) }.child("__7");
    CHECK_FALSE(beyond.value.has_value());
    CHECK(beyond.certainty == Certainty::Uncertain);
    CHECK(stopped.text(holdsItself, 0)
          == "Again(Again(Again(Again(Again(Again(Again(Again(Again(\u2026)))))))))");
    CHECK(stopped.at(holdsItself, 0x40)->member("other") == nullptr);
}

TEST_CASE("Variants.listsOfValues", "[symbols]")
{
    struct Row
    {
        std::string_view what;
        Encoding encoding;
        Bytes list;
        std::vector<uint64_t> in;
        std::vector<uint64_t> out;
    };
    auto const one = [](uint8_t kind) {
        return Bytes {}.u8(kind);
    };
    auto const rows = std::vector<Row> {
        { "labels", Encoding::Unsigned, one(0).uleb(3).u8(0).uleb(200), { 3, 200 }, { 0, 4, 199, 201 } },
        { "a range", Encoding::Unsigned, one(1).uleb(3).uleb(200), { 3, 100, 200 }, { 2, 201 } },
        { "both", Encoding::Unsigned, one(1).uleb(3).uleb(5).u8(0).uleb(1), { 1, 3, 5 }, { 0, 2, 6 } },
        { "with a sign", Encoding::Signed, one(1).sleb(-2).sleb(3), { 0xfe, 0xff, 0, 3 }, { 0xfd, 4, 0x80 } },
    };
    for (auto const& row: rows)
    {
        CAPTURE(row.what);
        auto made = Description {};
        auto const tag = made.base("tag", row.encoding, 1);
        auto const nothing = fieldsOf(made, "Nothing", {});
        auto const type =
            enumOf(made, tag, { { "Listed", nothing, listed(row.list) }, { "Other", nothing, {} } });
        auto stopped = Stopped { made };
        for (auto const value: row.in)
            CHECK(stopped.text(type, value) == "Listed");
        for (auto const value: row.out)
            CHECK(stopped.text(type, value) == "Other");
    }
}

TEST_CASE("Variants.anEmptyListIsThatOfTheDefaultOne", "[symbols]")
{
    auto made = Description {};
    auto const tag = made.base("tag", Encoding::Unsigned, 1);
    auto const nothing = fieldsOf(made, "Nothing", {});
    auto const type =
        enumOf(made, tag, { { "Listed", nothing, listed({}) }, { "Other", nothing, picks(1) } });
    auto stopped = Stopped { made };
    CHECK(stopped.text(type, 1) == "Other");
    CHECK(stopped.text(type, 2) == "Listed");
}

TEST_CASE("Variants.withoutADiscriminantThereCanBeOnlyOne", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    auto const only = fieldsOf(made, "Only", { { "__0", integer, 0 } });
    auto const with = [&](std::vector<Picked> const& variants) {
        return untoldEnumOf(made, variants);
    };
    // rustc writes no discriminant for an enum of one variant.
    auto const single = with({ { "Only", only, {} } });
    auto const two = with({ { "Only", only, {} }, { "Other", only, {} } });
    auto const oneOfValue = with({ { "Only", only, picks(6) } });
    auto const oneOfList = with({ { "Only", only, listed(Bytes {}.u8(0).uleb(6)) } });
    auto const none = with({});
    auto stopped = Stopped { made };
    CHECK(stopped.text(single, 6) == "Only(6)");
    CHECK(stopped.text(two, 6) == NothingSays);
    CHECK(stopped.text(oneOfValue, 6) == NothingSays);
    CHECK(stopped.text(oneOfList, 6) == NothingSays);
    CHECK(stopped.text(none, 6) == NoValue);
}

TEST_CASE("Variants.besideOtherMembers", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    auto const tag = made.base("u8", Encoding::Unsigned, 1);
    auto const some = fieldsOf(made, "Some", { { "inner", integer, 4 } });
    auto const type = made.begin(Tag::StructureType, { named("Both"), number(At::ByteSize, 12) });
    made.member("before", integer, 8);
    addPart(made, tag, { { "Some", some, picks(1) } });
    made.end();
    auto stopped = Stopped { made };
    stopped.guest.put(0x48, 5, 4);
    stopped.guest.put(0x40, 0x6'0000'0001, 8);
    auto const value = Value { stopped.at(type, 0x40) };
    CHECK(shown(value) == "{ before = 5, Some = { inner = 6 } }");
    REQUIRE(value.child("inner").value.has_value());
    CHECK(value.child("inner").value->text() == "6");
    CHECK(value.child("before").value.has_value());

    stopped.guest.put(0x40, 2, 1);
    CHECK(shown(value) == "{ before = 5, ... = not available }");
    CHECK(value.child("inner").certainty == Certainty::Uncertain);
    CHECK(value.child("before").value.has_value());
}

TEST_CASE("Variants.damagedOnesAreNotGuessed", "[symbols]")
{
    // Each writes what is in the structure. The value is of zeros.
    struct Row
    {
        std::string_view what;
        std::function<void(Description&, uint32_t tag, uint32_t fields)> write;
        std::string_view text;
    };
    auto const partWith = [](Description& made, std::initializer_list<Given> attributes) {
        return made.begin(Tag::VariantPart, attributes);
    };
    auto const rows = std::vector<Row> {
        { "two variants of a value",
          [](Description& made, uint32_t tag, uint32_t fields) {
              addPart(made, tag, { { "A", fields, picks(0) }, { "B", fields, picks(0) } });
          },
          NotRead },
        { "lists that overlap",
          [](Description& made, uint32_t tag, uint32_t fields) {
              addPart(made,
                      tag,
                      { { "A", fields, listed(Bytes {}.u8(1).uleb(0).uleb(5)) }, { "B", fields, picks(5) } });
          },
          NotRead },
        { "two default ones",
          [](Description& made, uint32_t tag, uint32_t fields) {
              addPart(made, tag, { { "A", fields, {} }, { "B", fields, {} } });
          },
          NotRead },
        { "a range from back to front",
          [](Description& made, uint32_t tag, uint32_t fields) {
              addPart(made, tag, { { "A", fields, listed(Bytes {}.u8(1).uleb(5).uleb(0)) } });
          },
          NotRead },
        { "a list of what nobody knows",
          [](Description& made, uint32_t tag, uint32_t fields) {
              addPart(made, tag, { { "A", fields, listed(Bytes {}.u8(2).uleb(0)) } });
          },
          NotRead },
        { "a list that ends too early",
          [](Description& made, uint32_t tag, uint32_t fields) {
              addPart(made, tag, { { "A", fields, listed(Bytes {}.u8(1).uleb(0)) } });
          },
          NotRead },
        { "a list that is none",
          [](Description& made, uint32_t tag, uint32_t fields) {
              addPart(made, tag, { { "A", fields, number(At::DiscrList, 0) } });
          },
          NotRead },
        { "a value that is no number of a list",
          [](Description& made, uint32_t tag, uint32_t fields) {
              addPart(made, tag, { { "A", fields, listed(Bytes {}.u8(0).uleb(256)) } });
          },
          NotRead },
        { "a value and a list",
          [&](Description& made, uint32_t tag, uint32_t fields) {
              auto const part = partWith(made, { refers(At::Discr, 0) });
              made.retarget(part, made.member("", tag, 0));
              made.begin(Tag::Variant, { picks(0), listed(Bytes {}.u8(0).uleb(0)) });
              made.member("A", fields, 0);
              made.end();
              made.end();
          },
          NotRead },
        { "a discriminant that is elsewhere",
          [](Description& made, uint32_t tag, uint32_t fields) {
              addPart(made, tag, { { "A", fields, picks(0) } });
              auto const part = made.begin(Tag::VariantPart, { refers(At::Discr, 0) });
              made.retarget(part, tag);
              made.end();
          },
          "{\u2026}" },
        { "a discriminant that is a type",
          [&](Description& made, uint32_t tag, uint32_t fields) {
              partWith(made, { refers(At::Discr, tag) });
              addVariant(made, { "A", fields, picks(0) });
              made.end();
          },
          NotRead },
        { "a discriminant that is no reference",
          [&](Description& made, uint32_t /*tag*/, uint32_t fields) {
              partWith(made, { number(At::Discr, 1) });
              addVariant(made, { "A", fields, picks(0) });
              made.end();
          },
          NotRead },
        { "a discriminant without a type",
          [&](Description& made, uint32_t /*tag*/, uint32_t fields) {
              auto const part = partWith(made, { refers(At::Discr, 0) });
              made.retarget(part, made.add(Tag::Member, { named("tag") }));
              addVariant(made, { "A", fields, picks(0) });
              made.end();
          },
          NotRead },
        { "a discriminant that is a structure",
          [](Description& made, uint32_t /*tag*/, uint32_t fields) {
              addPart(made, fields, { { "A", fields, picks(0) } });
          },
          NotRead },
        { "a discriminant of more bits than its type has",
          [&](Description& made, uint32_t tag, uint32_t fields) {
              auto const part = partWith(made, { refers(At::Discr, 0) });
              made.retarget(part, made.add(Tag::Member, { number(At::BitSize, 9), ofType(tag) }));
              addVariant(made, { "A", fields, picks(0) });
              made.end();
          },
          NotRead },
        { "a variant without a member",
          [&](Description& made, uint32_t tag, uint32_t /*fields*/) {
              auto const part = partWith(made, { refers(At::Discr, 0) });
              made.retarget(part, made.member("", tag, 0));
              made.begin(Tag::Variant, { picks(0) });
              made.end();
              made.end();
          },
          NotOneMember },
        { "a variant with two members",
          [&](Description& made, uint32_t tag, uint32_t fields) {
              auto const part = partWith(made, { refers(At::Discr, 0) });
              made.retarget(part, made.member("", tag, 0));
              made.begin(Tag::Variant, { picks(0) });
              made.member("A", fields, 0);
              made.member("B", fields, 0);
              made.end();
              made.end();
          },
          NotOneMember },
        { "a variant with a base instead of a member",
          [&](Description& made, uint32_t tag, uint32_t fields) {
              auto const part = partWith(made, { refers(At::Discr, 0) });
              made.retarget(part, made.member("", tag, 0));
              made.begin(Tag::Variant, { picks(0) });
              made.add(Tag::Inheritance, { ofType(fields) });
              made.end();
              made.end();
          },
          NotOneMember },
        { "a discriminant of no bits",
          [&](Description& made, uint32_t tag, uint32_t fields) {
              auto const part = partWith(made, { refers(At::Discr, 0) });
              made.retarget(part, made.add(Tag::Member, { number(At::BitSize, 0), ofType(tag) }));
              addVariant(made, { "A", fields, picks(0) });
              made.end();
          },
          NotRead },
        { "a variant that is a number",
          [](Description& made, uint32_t tag, uint32_t /*fields*/) {
              addPart(made, tag, { { "A", tag, picks(0) } });
          },
          NotOneMember },
        { "a variant whose type cannot be read",
          [](Description& made, uint32_t tag, uint32_t /*fields*/) {
              addPart(made, tag, { { "A", 0x7FFF'FFFF, picks(0) } });
          },
          NotOneMember },
        { "more variants than are read",
          [&](Description& made, uint32_t /*tag*/, uint32_t /*fields*/) {
              partWith(made, {});
              made.addMany(Tag::Variant, detail::Types::MostMembers + 1);
              made.end();
          },
          TooMany },
    };
    for (auto const& row: rows)
    {
        CAPTURE(row.what);
        auto made = Description {};
        auto const tag = made.base("tag", Encoding::Unsigned, 1);
        auto const fields = fieldsOf(made, "Fields", { { "__0", tag, 1 } });
        auto const type = made.begin(Tag::StructureType, { named("Enum"), number(At::ByteSize, 4) });
        row.write(made, tag, fields);
        made.end();
        auto stopped = Stopped { made };
        CHECK(stopped.text(type, 0) == row.text);
        auto const value = Value { stopped.at(type, 0x40) };
        CHECK(value.children(0, 100).values.size() == value.childCount());
        if (row.text.starts_with("not available"))
            CHECK(value.childCount() == 0U);
    }
}

TEST_CASE("Variants.thatEndInDamageAreNotGuessed", "[symbols]")
{
    auto made = Description {};
    auto const tag = made.base("tag", Encoding::Unsigned, 1);
    auto const fields = fieldsOf(made, "Fields", {});
    auto const type = made.begin(Tag::StructureType, { named("Enum"), number(At::ByteSize, 4) });
    auto const part = made.begin(Tag::VariantPart, { refers(At::Discr, 0) });
    made.retarget(part, made.member("", tag, 0));
    addVariant(made, { "A", fields, picks(0) });
    // An abbreviation that no table has: what follows may be another variant of the same value.
    made.builder().section(dwarf::SectionId::Info).uleb(0xffff);
    made.end();
    made.end();
    auto stopped = Stopped { made };
    auto const entry = stopped.info.entryAt(part);
    REQUIRE(entry.has_value());
    CHECK(stopped.context->types.variantsOf(*entry, detail::Origin::OfTheUnit).error()
          == detail::WhyNoVariant::NotRead);
    CHECK(shown(Value { stopped.at(type, 0x40) }) == "{ ... = not available, ... = not available }");
}

TEST_CASE("Variants.whoseFieldsEndInDamageSaySo", "[symbols]")
{
    struct Row
    {
        uint32_t fields;
        std::string_view text;
    };
    for (auto const& row: { Row { 0, "It {\u2026}" }, Row { 2, "It(1, 1, \u2026)" } })
    {
        CAPTURE(row.fields);
        auto made = Description {};
        auto const tag = made.base("tag", Encoding::Unsigned, 1);
        auto const type = made.begin(Tag::StructureType, { named("Enum"), number(At::ByteSize, 4) });
        made.begin(Tag::VariantPart, {});
        made.begin(Tag::Variant, {});
        auto const member = made.add(Tag::Member, { named("It"), ofType(0) });
        made.end();
        made.end();
        made.end();
        made.retarget(member, made.begin(Tag::StructureType, { named("It"), number(At::ByteSize, 4) }));
        for (auto const index: std::views::iota(0U, row.fields))
            made.member(std::format("__{}", index), tag, 0);
        made.builder().section(dwarf::SectionId::Info).uleb(0xffff);
        made.end();
        auto stopped = Stopped { made };
        CHECK(stopped.text(type, 1) == row.text);
        CHECK(stopped.at(type, 0x40)->childCount() == row.fields + 1);
    }
}

TEST_CASE("Variants.aListHasSoManyValuesAtMost", "[symbols]")
{
    auto list = Bytes {};
    for (auto const value: std::views::iota(0U, detail::Types::MostMembers + 1))
        list.u8(0).uleb(value);
    auto made = Description {};
    auto const tag = made.base("tag", Encoding::Unsigned, 4);
    auto const type = enumOf(made, tag, { { "A", fieldsOf(made, "Fields", {}), listed(list) } });
    auto stopped = Stopped { made };
    CHECK(stopped.text(type, 0) == TooMany);
}

TEST_CASE("Variants.aDiscriminantMayHaveAFewBits", "[symbols]")
{
    auto made = Description {};
    auto const tag = made.base("u8", Encoding::Unsigned, 1);
    auto const nothing = fieldsOf(made, "Nothing", {});
    auto const type = made.begin(Tag::StructureType, { named("Enum"), number(At::ByteSize, 1) });
    auto const part = made.begin(Tag::VariantPart, { refers(At::Discr, 0) });
    made.retarget(
        part, made.add(Tag::Member, { number(At::BitSize, 2), number(At::DataBitOffset, 3), ofType(tag) }));
    addVariant(made, { "A", nothing, picks(1) });
    addVariant(made, { "B", nothing, picks(2) });
    made.end();
    made.end();
    auto stopped = Stopped { made };
    CHECK(stopped.text(type, 0b1110'1111) == "A");
    CHECK(stopped.text(type, 0b1111'0111) == "B");
    CHECK(stopped.text(type, 0b1111'1111) == NoneFits);
}

TEST_CASE("Variants.whatEntriesArePutInWithoutAMeaning", "[symbols]")
{
    // Types in the part and in a variant are none of it, and neither is what is below a member.
    auto made = Description {};
    auto const tag = made.base("u8", Encoding::Unsigned, 1);
    auto const nothing = fieldsOf(made, "Nothing", {});
    auto const type = made.begin(Tag::StructureType, { named("Enum"), number(At::ByteSize, 1) });
    auto const part = made.begin(Tag::VariantPart, { refers(At::Discr, 0) });
    made.retarget(part, made.member("", tag, 0));
    made.begin(Tag::StructureType, { named("Inner") });
    made.member("x", tag, 0);
    made.end();
    made.begin(Tag::Variant, { picks(1) });
    made.begin(Tag::StructureType, { named("Inner") });
    made.member("x", tag, 0);
    made.end();
    made.member("A", nothing, 0);
    made.end();
    made.end();
    made.end();
    auto stopped = Stopped { made };
    CHECK(stopped.text(type, 1) == "A");
}

TEST_CASE("Variants.areReadOnceForAPageAndWithinIt", "[symbols]")
{
    auto made = Description {};
    auto const type = made.begin(Tag::StructureType, { named("Enum"), number(At::ByteSize, 4) });
    auto const part = made.begin(Tag::VariantPart, {});
    made.addMany(Tag::Variant, 2 * detail::Types::FreeEntries);
    made.end();
    made.end();
    auto const small = shape(made);
    auto stopped = Stopped { made };
    auto const& types = stopped.context->types;

    // The members of the structure count, too, and are kept.
    CHECK(types.membersOf(stopped.type(type))->places.size() == 1);
    types.beginPage(1);
    CHECK(stopped.text(type, 0) == TooMany);
    // The first entries of each type are free.
    CHECK(stopped.text(small, 0) == "Empty");
    types.beginPage();
    CHECK(stopped.text(type, 0) == NothingSays);

    auto const place = types.membersOf(stopped.type(small))->places.front();
    auto const entry = stopped.info.entryAt(place);
    REQUIRE(entry.has_value());
    auto const first = types.variantsOf(*entry, detail::Origin::OfTheUnit);
    auto const again = types.variantsOf(*entry, detail::Origin::OfTheUnit);
    REQUIRE(first.has_value());
    REQUIRE(again.has_value());
    CHECK(*first == *again);
    CHECK((*first)->keptBytes() > sizeof(detail::VariantPart));

    // A look-up has a share of its own.
    auto const large = stopped.info.entryAt(part);
    REQUIRE(large.has_value());
    auto share = uint32_t { 10 };
    auto fresh = Stopped { made };
    CHECK(fresh.context->types.variantsOf(*large, detail::Origin::OfTheUnit, share).error()
          == detail::WhyNoVariant::TooMany);
    CHECK(share == 0);
}

TEST_CASE("Variants.whatHasNoValuesIsNotShown", "[symbols]")
{
    // The type of Broken's field, and what `Id(1)` is with it.
    enum class Shown : uint8_t
    {
        Id,     // The field has no values, so the number is that of `Id`.
        Broken, // It has some, so rustc never gave Broken a number of `Id`.
        Neither
    };
    struct Row
    {
        std::string_view what;
        std::function<uint32_t(Description&)> field;
        Shown shown;
    };
    auto const holding = [](Description& made, uint32_t type) {
        return fieldsOf(made, "Holder", { { "before", made.integer(), 0 }, { "__1", type, 4 } });
    };
    auto const rows = std::vector<Row> {
        { "enum Never {}", never, Shown::Id },
        { "!", [](Description& made) { return made.base("!", Encoding::Unsigned, 0); }, Shown::Id },
        { "a structure", [&](Description& made) { return holding(made, never(made)); }, Shown::Id },
        { "a structure in one",
          [&](Description& made) { return holding(made, holding(made, never(made))); },
          Shown::Id },
        { "an array", [](Description& made) { return made.array(never(made), { 2 }); }, Shown::Id },
        { "an array of arrays",
          [](Description& made) { return made.array(never(made), { 2, 1 }); },
          Shown::Id },
        { "a typedef", [](Description& made) { return made.leading(Tag::Typedef, never(made)); }, Shown::Id },
        { "a base",
          [](Description& made) {
              auto const base = never(made);
              auto const type = made.begin(Tag::StructureType, { named("Derived"), number(At::ByteSize, 0) });
              made.add(Tag::Inheritance, { ofType(base) });
              made.end();
              return type;
          },
          Shown::Id },
        { "an enum of variants without values",
          [&](Description& made) {
              auto const gone = fieldsOf(made, "Gone", { { "__0", never(made), 0 } });
              return untoldEnumOf(made, { { "A", gone, {} }, { "B", gone, {} } });
          },
          Shown::Id },
        { "one with a discriminant",
          [&](Description& made) {
              auto const gone = fieldsOf(made, "Gone", { { "__0", never(made), 0 } });
              return enumOf(made, made.integer(), { { "A", gone, picks(3) }, { "B", gone, picks(4) } });
          },
          Shown::Id },
        { "one beside what is not known",
          [](Description& made) {
              auto const unknown = made.add(Tag::StructureType, { named("Far"), flag(At::Declaration) });
              return fieldsOf(made, "Holder", { { "far", unknown, 0 }, { "never", never(made), 0 } });
          },
          Shown::Id },

        { "a number", [](Description& made) { return made.integer(); }, Shown::Broken },
        { "a number that cannot be shown",
          [](Description& made) { return made.base("f256", Encoding::Float, 32); },
          Shown::Broken },
        { "()", [](Description& made) { return made.base("()", Encoding::Unsigned, 0); }, Shown::Broken },
        { "a structure of nothing",
          [](Description& made) { return fieldsOf(made, "PhantomData<Never>", {}); },
          Shown::Broken },
        { "a pointer",
          [](Description& made) { return made.leading(Tag::PointerType, never(made)); },
          Shown::Broken },
        { "a pointer to a member",
          [](Description& made) {
              return made.add(Tag::PtrToMemberType,
                              { ofType(made.integer()), refers(At::ContainingType, 0) });
          },
          Shown::Broken },
        { "an empty array", [](Description& made) { return made.array(never(made), { 0 }); }, Shown::Broken },
        { "an array of empty arrays",
          [](Description& made) { return made.array(never(made), { 2, 0 }); },
          Shown::Broken },
        { "a union",
          [](Description& made) {
              auto const none = never(made);
              auto const type = made.begin(Tag::UnionType, { named("MaybeUninit"), number(At::ByteSize, 0) });
              made.member("value", none, 0);
              made.end();
              return type;
          },
          Shown::Broken },
        { "an enum with one variant that has values",
          [&](Description& made) {
              auto const gone = fieldsOf(made, "Gone", { { "__0", never(made), 0 } });
              return untoldEnumOf(made, { { "Some", gone, {} }, { "None", fieldsOf(made, "None", {}), {} } });
          },
          Shown::Broken },
        { "an enumeration",
          [](Description& made) {
              auto const type = made.begin(Tag::EnumerationType, { named("Order"), number(At::ByteSize, 1) });
              made.add(Tag::Enumerator, { named("Less"), number(At::ConstValue, 0) });
              made.end();
              return type;
          },
          Shown::Broken },
        { "a static member without values",
          [](Description& made) {
              auto const none = never(made);
              auto const type = made.begin(Tag::StructureType, { named("Holder"), number(At::ByteSize, 0) });
              made.add(Tag::Member, { named("it"), ofType(none), flag(At::External), flag(At::Declaration) });
              made.end();
              return type;
          },
          Shown::Broken },

        { "what is only declared",
          [](Description& made) {
              return made.add(Tag::StructureType, { named("Far"), flag(At::Declaration) });
          },
          Shown::Neither },
        { "what cannot be read", [](Description&) { return 0x7FFF'FFFFU; }, Shown::Neither },
        { "a base type of no bytes that has another name",
          [](Description& made) { return made.base("?", Encoding::Unsigned, 0); },
          Shown::Neither },
        { "a reference of WebAssembly, which is no address",
          [](Description& made) {
              return made.add(Tag::PointerType, { ofType(made.integer()), number(At::AddressClass, 1) });
          },
          Shown::Neither },
        { "an enumeration without a name for a value",
          [](Description& made) {
              return made.add(Tag::EnumerationType, { named("byte"), number(At::ByteSize, 1) });
          },
          Shown::Neither },
        { "a function", [](Description& made) { return made.add(Tag::SubroutineType, {}); }, Shown::Neither },
        { "a pointer to a member of no type",
          [](Description& made) { return made.add(Tag::PtrToMemberType, {}); },
          Shown::Neither },
        { "an array without a bound",
          [](Description& made) {
              auto const none = never(made);
              auto const type = made.begin(Tag::ArrayType, { ofType(none) });
              made.add(Tag::SubrangeType, {});
              made.end();
              return type;
          },
          Shown::Neither },
        { "an array without a dimension",
          [](Description& made) { return made.array(made.integer(), {}); },
          Shown::Neither },
        { "an array of too many dimensions",
          [](Description& made) { return deepArray(made, made.integer(), 65); },
          Shown::Neither },
        { "a discriminant without variants",
          [](Description& made) { return enumOf(made, made.integer(), {}); },
          Shown::Neither },
        { "a variant of two members",
          [](Description& made) {
              auto const none = never(made);
              auto const type = made.begin(Tag::StructureType, { named("Odd"), number(At::ByteSize, 0) });
              made.begin(Tag::VariantPart, {});
              made.begin(Tag::Variant, {});
              made.member("a", none, 0);
              made.member("b", none, 0);
              made.end();
              made.end();
              made.end();
              return type;
          },
          Shown::Neither },
        { "a structure that holds itself",
          [](Description& made) {
              auto const type = made.begin(Tag::StructureType, { named("Endless"), number(At::ByteSize, 0) });
              auto const field = made.add(Tag::Member, { named("__0"), ofType(0) });
              made.end();
              made.retarget(field, type);
              return type;
          },
          Shown::Neither },
        { "structures that hold each other too often",
          [](Description& made) {
              auto type = never(made);
              for ([[maybe_unused]] auto const level: std::views::iota(0, 40))
                  type = fieldsOf(made, "Holder", { { "__0", type, 0 } });
              return type;
          },
          Shown::Neither },
    };
    for (auto const& row: rows)
    {
        CAPTURE(row.what);
        auto made = Description {};
        auto const type = slotOf(made, fieldsOf(made, "Broken", { { "__0", row.field(made), 0 } }));
        auto stopped = Stopped { made };
        auto const text = stopped.text(type, 1);
        CAPTURE(text);
        CHECK((text == "Id(1)") == (row.shown == Shown::Id));
        CHECK(text.starts_with("Broken(") == (row.shown == Shown::Broken));
        CHECK((text == MaybeAnother) == (row.shown == Shown::Neither));
        // A number that no other variant has is certain in any case.
        CHECK(stopped.text(type, 0) == "Free");
        CHECK(stopped.text(type, 2) == "Id(2)");
    }
}

TEST_CASE("Variants.aTypeTooDeepInOneIsKnownInAnother", "[symbols]")
{
    // A number that so many structures hold that it is not looked at, and that of another variant.
    enum class Direct : uint8_t
    {
        Number, ///< The number alone.
        Holder  ///< The innermost structure that holds it.
    };
    for (auto const direct: { Direct::Number, Direct::Holder })
        for (auto const isDeepFirst: { false, true })
        {
            CAPTURE(std::to_underlying(direct), isDeepFirst);
            auto made = Description {};
            auto const tag = made.base("u32", Encoding::Unsigned, 4);
            auto const byte = made.base("u8", Encoding::Unsigned, 1);
            auto const innermost = fieldsOf(made, "Holder", { { "__0", byte, 0 } });
            auto type = innermost;
            for ([[maybe_unused]] auto const level: std::views::iota(0, 30))
                type = fieldsOf(made, "Holder", { { "__0", type, 0 } });
            auto const field = direct == Direct::Number ? byte : innermost;
            auto variants = std::vector<Picked> {
                { "Id", fieldsOf(made, "Id", { { "__0", tag, 0 } }), {} },
                { "Deep", fieldsOf(made, "Deep", { { "__0", type, 0 } }), picks(1) },
                { "Direct", fieldsOf(made, "Direct", { { "__0", field, 0 } }), picks(2) },
            };
            if (!isDeepFirst)
                std::ranges::swap(variants[1], variants[2]);
            auto const slot = enumOf(made, tag, variants, 4);
            auto stopped = Stopped { made };
            // Where the other variant came first, the type is known however deep it is.
            auto const deep = stopped.text(slot, 1);
            CHECK((isDeepFirst ? deep == MaybeAnother : deep.starts_with("Deep(")));
            CHECK(stopped.text(slot, 2).starts_with("Direct("));
            CHECK(stopped.text(slot, 3) == "Id(3)");
        }
}

TEST_CASE("Variants.namesOfOneWithoutValuesAreNotFound", "[symbols]")
{
    auto made = Description {};
    auto const type = slotOf(made, fieldsOf(made, "Broken", { { "gone", never(made), 0 } }));
    auto const unknown = slotOf(made, fieldsOf(made, "Broken", { { "gone", 0x7FFF'FFFF, 0 } }));
    auto stopped = Stopped { made };
    stopped.guest.put(0x40, 1, 4);
    auto const value = Value { stopped.at(type, 0x40) };
    CHECK(value.child("__0").value.has_value());
    CHECK(value.child("Id").value.has_value());
    CHECK_FALSE(value.child("gone").value.has_value());
    CHECK(value.child("gone").certainty == Certainty::Certain);

    auto const either = Value { stopped.at(unknown, 0x40) }.child("Id");
    CHECK_FALSE(either.value.has_value());
    CHECK(either.certainty == Certainty::Uncertain);
    CHECK(either.detail == MaybeAnother);
}

TEST_CASE("Variants.oneWithoutValuesMayHaveTheNumberOfAnother", "[symbols]")
{
    auto made = Description {};
    auto const tag = made.base("u8", Encoding::Unsigned, 1);
    auto const nothing = fieldsOf(made, "Nothing", {});
    auto const gone = fieldsOf(made, "Gone", { { "__0", never(made), 0 } });
    auto const far = fieldsOf(made, "Far", { { "__0", 0x7FFF'FFFF, 0 } });
    auto const type = enumOf(made, tag, { { "Gone", gone, picks(1) }, { "Here", nothing, picks(1) } });
    auto const unknown = enumOf(made, tag, { { "Far", far, picks(1) }, { "Here", nothing, picks(1) } });
    auto const all = enumOf(made, tag, { { "Gone", gone, picks(1) }, { "Too", gone, picks(1) } });
    // Without a default one nothing else can have the number.
    auto const alone = enumOf(made, tag, { { "Far", far, picks(1) }, { "Here", nothing, picks(2) } });
    auto stopped = Stopped { made };
    CHECK(stopped.text(type, 1) == "Here");
    CHECK(stopped.text(type, 2) == NoneFits);
    CHECK(stopped.text(unknown, 1) == NotRead);
    CHECK(stopped.text(all, 1) == NoneFits);
    CHECK(stopped.text(alone, 1).starts_with("Far("));
}

TEST_CASE("Variants.theOnlyOneWithValuesNeedsNoDiscriminant", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    auto const ok = fieldsOf(made, "Ok", { { "__0", integer, 0 } });
    auto const gone = fieldsOf(made, "Err", { { "__0", never(made), 0 } });
    auto const far = fieldsOf(made, "Far", { { "__0", 0x7FFF'FFFF, 0 } });
    // `Result<i32, Never>`, `Result<Never, i32>` and what has no value at all.
    auto const first = untoldEnumOf(made, { { "Ok", ok, {} }, { "Err", gone, {} } });
    auto const last = untoldEnumOf(made, { { "Ok", gone, {} }, { "Err", ok, {} } });
    auto const none = untoldEnumOf(made, { { "Ok", gone, {} }, { "Err", gone, {} } });
    auto const two = untoldEnumOf(made, { { "Ok", ok, {} }, { "Err", far, {} } });
    auto stopped = Stopped { made };
    CHECK(stopped.text(first, 12) == "Ok(12)");
    CHECK(stopped.text(last, 13) == "Err(13)");
    CHECK(stopped.text(none, 12) == NoValue);
    CHECK(stopped.text(two, 12) == NothingSays);
}

TEST_CASE("Variants.whatEndsInDamageMayHaveValues", "[symbols]")
{
    // The damage is behind the start of a variant part, or behind a member that has values.
    for (auto const isPart: { true, false })
    {
        CAPTURE(isPart);
        auto made = Description {};
        auto const tag = made.base("u32", Encoding::Unsigned, 4);
        auto const broken = made.begin(Tag::StructureType, { named("Broken"), number(At::ByteSize, 4) });
        auto const field = made.add(Tag::Member, { named("__0"), ofType(0) });
        made.end();
        auto const type = slotOf(made, broken);
        made.retarget(field, made.begin(Tag::StructureType, { named("Never"), number(At::ByteSize, 0) }));
        if (isPart)
            made.begin(Tag::VariantPart, {});
        else
            made.member("a", tag, 0);
        made.builder().section(dwarf::SectionId::Info).uleb(0xffff);
        made.close();
        auto stopped = Stopped { made };
        CHECK(stopped.text(type, 1) == MaybeAnother);
        CHECK(stopped.text(type, 2) == "Id(2)");
    }
}

TEST_CASE("Variants.whatFieldsHoldCountsForThePage", "[symbols]")
{
    auto made = Description {};
    auto const large = made.begin(Tag::StructureType, { named("Large"), number(At::ByteSize, 0) });
    made.addMany(Tag::Typedef, 2 * detail::Types::FreeEntries);
    made.end();
    auto const type = slotOf(made, fieldsOf(made, "Broken", { { "__0", large, 0 }, { "__1", large, 0 } }));
    auto stopped = Stopped { made };
    auto const& types = stopped.context->types;
    types.beginPage(1);
    CHECK(stopped.text(type, 1) == TooMany);
    types.beginPage();
    CHECK(stopped.text(type, 1).starts_with("Broken("));

    auto const entry = stopped.info.entryAt(types.membersOf(stopped.type(type))->places.front());
    REQUIRE(entry.has_value());
    // Each type is looked through once, and what was found is kept.
    auto fresh = Stopped { made };
    auto share = uint32_t { 3 * detail::Types::FreeEntries };
    CHECK(fresh.context->types.variantsOf(*entry, detail::Origin::OfTheUnit, share).has_value());
    CHECK(share > detail::Types::FreeEntries);
    auto none = uint32_t { 0 };
    CHECK(fresh.context->types.variantsOf(*entry, detail::Origin::OfTheUnit, none).has_value());
}

TEST_CASE("Variants.typesOfManyMembersAreLookedAtOnce", "[symbols]")
{
    // What a structure of many members reads must grow with the debug information, not with the members times
    // what the type of each is made of.
    constexpr auto Members = 400U;
    enum class Name : uint8_t
    {
        TypeItself,
        TypedefEach
    };
    struct Row
    {
        std::string_view what;
        std::function<uint32_t(Description&)> type;
        Name name;
    };
    auto const array = [](Description& made) {
        return deepArray(made, made.integer(), 64);
    };
    auto const enumeration = [](Description& made) {
        auto const type = made.begin(Tag::EnumerationType, { number(At::ByteSize, 1) });
        for (auto const value: std::views::iota(0U, 1000U))
            made.add(Tag::Enumerator, { number(At::ConstValue, value % 100) });
        made.end();
        return type;
    };
    auto const rows = std::vector<Row> {
        { "an array of 64 dimensions", array, Name::TypeItself },
        { "typedefs of such an array", array, Name::TypedefEach },
        { "an enumeration", enumeration, Name::TypeItself },
        { "typedefs of an enumeration", enumeration, Name::TypedefEach },
    };
    for (auto const& row: rows)
    {
        CAPTURE(row.what);
        auto made = Description {};
        auto const type = row.type(made);
        auto types = std::vector<uint32_t>(Members, type);
        if (row.name == Name::TypedefEach)
            std::ranges::generate(types, [&] { return made.leading(Tag::Typedef, type); });
        auto const large = made.begin(Tag::StructureType, { named("Large"), number(At::ByteSize, 0) });
        for (auto const each: types)
            made.member("m", each, 0);
        made.end();
        auto const nameless = made.begin(Tag::StructureType, { named("Nameless"), number(At::ByteSize, 4) });
        for (auto const each: types)
            made.member("", each, 0);
        made.end();
        auto const outer = made.begin(Tag::StructureType, { named("Outer"), number(At::ByteSize, 4) });
        made.member("", nameless, 0);
        made.end();
        auto const slot = slotOf(made, fieldsOf(made, "Broken", { { "__0", large, 0 } }));
        auto const size = uint64_t { made.builder().section(dwarf::SectionId::Info).size() };
        auto stopped = Stopped { made };
        auto const bytesRead = [&] {
            return stopped.info.counters()[dwarf::SectionId::Info];
        };
        constexpr auto Times = uint64_t { 8 };

        auto before = bytesRead();
        CHECK(stopped.text(slot, 1).starts_with("Broken("));
        CHECK(bytesRead() - before < Times * size);

        // Nor does a name take longer that none of them has.
        auto const value = Value { stopped.at(outer, 0x40) };
        before = bytesRead();
        CHECK(value.child("x").certainty == Certainty::Certain);
        CHECK(bytesRead() - before < Times * size);
    }
}

TEST_CASE("Variants.eachTypeOfAMemberCountsForThePage", "[symbols]")
{
    // The structure has fewer entries than are free, but each member has a type of its own.
    struct Row
    {
        std::string_view what;
        uint32_t members;
        uint32_t (*type)(Description&, uint32_t);
    };
    auto const row = GENERATE(
        Row { "typedefs",
              600,
              [](Description& made, uint32_t element) { return made.leading(Tag::Typedef, element); } },
        Row {
            "arrays", 20, [](Description& made, uint32_t element) { return deepArray(made, element, 64); } });
    CAPTURE(row.what);
    auto made = Description {};
    auto const integer = made.integer();
    auto types = std::vector<uint32_t>(row.members);
    std::ranges::generate(types, [&] { return row.type(made, integer); });
    auto const large = made.begin(Tag::StructureType, { named("Large"), number(At::ByteSize, 0) });
    for (auto const each: types)
        made.member("m", each, 0);
    made.end();
    auto const type = slotOf(made, fieldsOf(made, "Broken", { { "__0", large, 0 } }));
    auto stopped = Stopped { made };
    auto const& kept = stopped.context->types;
    kept.beginPage(1);
    CHECK(stopped.text(type, 1) == TooMany);
    kept.beginPage();
    CHECK(stopped.text(type, 1).starts_with("Broken("));
}

TEST_CASE("Variants.aLookUpGoesThroughAFewParts", "[symbols]")
{
    // rustc writes one part for a type.
    for (auto const isTooMany: { false, true })
    {
        CAPTURE(isTooMany);
        auto made = Description {};
        auto const tag = made.base("u8", Encoding::Unsigned, 1);
        auto const some = fieldsOf(made, "Some", { { "x", tag, 0 } });
        auto const type = made.begin(Tag::StructureType, { named("Parts"), number(At::ByteSize, 4) });
        auto const parts = detail::Types::MostStructures - (isTooMany ? 1U : 2U);
        for ([[maybe_unused]] auto const part: std::views::iota(std::size_t { 0 }, parts))
            addPart(made, tag, { { "Some", some, picks(1) } });
        made.end();
        auto stopped = Stopped { made };
        stopped.guest.put(0x40, 1, 1);
        auto const value = Value { stopped.at(type, 0x40) };
        CHECK(value.child("x").value.has_value());
        auto const lost = value.child("zz");
        CHECK_FALSE(lost.value.has_value());
        CHECK(lost.certainty == (isTooMany ? Certainty::Uncertain : Certainty::Certain));
        CHECK(lost.detail == (isTooMany ? MoreMembers : ""));
    }
}

TEST_CASE("Variants.aLookUpGoesThroughAFewStructures", "[symbols]")
{
    // One of them is the structure asked.
    for (auto const isTooMany: { false, true })
    {
        CAPTURE(isTooMany);
        auto made = Description {};
        auto types = std::vector<uint32_t>(detail::Types::MostStructures - (isTooMany ? 0U : 1U));
        std::ranges::generate(types, [&] { return fieldsOf(made, "Base", {}); });
        auto const type = made.begin(Tag::StructureType, { named("Derived"), number(At::ByteSize, 4) });
        for (auto const each: types)
            made.add(Tag::Inheritance, { ofType(each), number(At::DataMemberLocation, 0) });
        made.end();
        auto stopped = Stopped { made };
        auto const lost = Value { stopped.at(type, 0x40) }.child("zz");
        CHECK_FALSE(lost.value.has_value());
        CHECK(lost.certainty == (isTooMany ? Certainty::Uncertain : Certainty::Certain));
        CHECK(lost.detail == (isTooMany ? MoreMembers : ""));
    }
}

TEST_CASE("Variants.aTypedefOfItselfHasNoMembers", "[symbols]")
{
    auto made = Description {};
    auto const endless = made.add(Tag::Typedef, { named("Endless"), ofType(0) });
    made.retarget(endless, endless);
    auto const type = made.begin(Tag::StructureType, { named("Outer"), number(At::ByteSize, 4) });
    made.member("", endless, 0);
    made.end();
    auto stopped = Stopped { made };
    auto const lost = Value { stopped.at(type, 0x40) }.child("x");
    CHECK_FALSE(lost.value.has_value());
    CHECK(lost.certainty == Certainty::Certain);
}

TEST_CASE("Variants.membersThatAreCutLeaveNamesOpen", "[symbols]")
{
    // The structure is whole, but one whose members are its own ends in damage.
    enum class Holding : uint8_t
    {
        Base,
        Nameless,
        Variant,
        OnlyVariant
    };
    for (auto const holding: { Holding::Base, Holding::Nameless, Holding::Variant, Holding::OnlyVariant })
    {
        CAPTURE(std::to_underlying(holding));
        auto made = Description {};
        auto const tag = made.base("u8", Encoding::Unsigned, 1);
        auto const type = made.begin(Tag::StructureType, { named("Outer"), number(At::ByteSize, 8) });
        auto holder = uint32_t { 0 };
        if (holding != Holding::OnlyVariant)
            made.member("a", tag, 0);
        if (holding == Holding::Base)
            holder = made.add(Tag::Inheritance, { number(At::DataMemberLocation, 0), ofType(0) });
        else if (holding == Holding::Nameless)
            holder = made.add(Tag::Member, { number(At::DataMemberLocation, 0), ofType(0) });
        else
        {
            made.begin(Tag::VariantPart, {});
            made.begin(Tag::Variant, {});
            holder = made.add(Tag::Member, { named("A"), number(At::DataMemberLocation, 0), ofType(0) });
            made.end();
            made.end();
        }
        made.end();
        made.retarget(holder, made.begin(Tag::StructureType, { named("Cut"), number(At::ByteSize, 4) }));
        made.member("b", tag, 0);
        made.builder().section(dwarf::SectionId::Info).uleb(0xffff);
        made.close();
        auto stopped = Stopped { made };
        auto const value = Value { stopped.at(type, 0x40) };
        CHECK(value.child("b").value.has_value());
        auto const lost = value.child("zz");
        CHECK_FALSE(lost.value.has_value());
        CHECK(lost.certainty == Certainty::Uncertain);
        CHECK(lost.detail == MoreMembers);
    }
}

TEST_CASE("Variants.whatIsTooMuchForAWholeShareIsReadOnce", "[symbols]")
{
    auto made = Description {};
    made.begin(Tag::StructureType, { named("Enum"), number(At::ByteSize, 4) });
    auto const part = made.begin(Tag::VariantPart, {});
    made.addMany(Tag::Typedef, detail::Types::MostEntries + (2 * detail::Types::FreeEntries));
    made.end();
    made.end();
    auto stopped = Stopped { made };
    auto const entry = stopped.info.entryAt(part);
    REQUIRE(entry.has_value());
    auto const& types = stopped.context->types;
    auto share = detail::Types::MostEntries;
    CHECK(types.variantsOf(*entry, detail::Origin::OfTheUnit, share).error()
          == detail::WhyNoVariant::TooMany);
    CHECK(share == 0);
    share = detail::Types::MostEntries;
    CHECK(types.variantsOf(*entry, detail::Origin::OfTheUnit, share).error()
          == detail::WhyNoVariant::TooMany);
    CHECK(share == detail::Types::MostEntries);
}

TEST_CASE("Variants.refusedOnesAreReadOnce", "[symbols]")
{
    auto made = Description {};
    auto const type = made.begin(Tag::StructureType, { named("Enum"), number(At::ByteSize, 4) });
    auto const part = made.begin(Tag::VariantPart, {});
    made.addMany(Tag::Typedef, 2 * detail::Types::FreeEntries);
    made.addMany(Tag::Variant, 2);
    made.end();
    made.end();
    auto stopped = Stopped { made };
    auto const& types = stopped.context->types;
    CHECK(types.membersOf(stopped.type(type))->places.size() == 1);
    auto const entry = stopped.info.entryAt(part);
    REQUIRE(entry.has_value());
    auto small = uint32_t { 10 };
    CHECK(types.variantsOf(*entry, detail::Origin::OfTheUnit, small).error()
          == detail::WhyNoVariant::TooMany);
    auto share = detail::Types::MostEntries;
    CHECK(types.variantsOf(*entry, detail::Origin::OfTheUnit, share).error()
          == detail::WhyNoVariant::NoDiscriminant);
    CHECK(share < detail::Types::MostEntries);
    auto const left = share;
    CHECK(types.variantsOf(*entry, detail::Origin::OfTheUnit, share).error()
          == detail::WhyNoVariant::NoDiscriminant);
    CHECK(share == left);
}

TEST_CASE("Variants.statesHaveTheNamesOfTheirStructures", "[symbols]")
{
    // An `async fn`: rustc calls the members of its variants `0`, `1`, `3`.
    auto made = Description {};
    auto const integer = made.integer();
    auto const tag = made.base("u8", Encoding::Unsigned, 1);
    auto const type = enumOf(made,
                             tag,
                             { { "1", fieldsOf(made, "Returned", {}), picks(1) },
                               { "3", fieldsOf(made, "Suspend0", { { "n", integer, 4 } }), picks(3) },
                               { "4", fieldsOf(made, "", {}), picks(4) },
                               { "r2", fieldsOf(made, "Other", {}), picks(5) } });
    auto stopped = Stopped { made };
    CHECK(stopped.text(type, 1) == "Returned");
    CHECK(stopped.text(type, 4) == "4");
    CHECK(stopped.text(type, 5) == "r2");
    CHECK(stopped.text(type, 3) == "Suspend0 {\u2026}");
    CHECK(stopped.at(type, 0x40)->member("Suspend0") != nullptr);
    CHECK(stopped.at(type, 0x40)->member("3") == nullptr);
}

TEST_CASE("Variants.oneThatIsNoStructureHasNoNamesEither", "[symbols]")
{
    auto made = Description {};
    auto const tag = made.base("u8", Encoding::Unsigned, 1);
    auto const type = enumOf(made, tag, { { "A", tag, picks(0) } });
    auto const beside = made.begin(Tag::StructureType, { named("Both"), number(At::ByteSize, 4) });
    made.member("before", tag, 0);
    addPart(made, tag, { { "A", tag, picks(0) } });
    made.end();
    auto stopped = Stopped { made };
    CHECK(stopped.text(type, 0) == NotOneMember);
    for (auto const each: { type, beside })
    {
        auto const found = Value { stopped.at(each, 0x40) }.child("A");
        CHECK_FALSE(found.value.has_value());
        CHECK(found.certainty == Certainty::Uncertain);
        CHECK(found.detail == NotOneMember);
    }
    CHECK(shown(Value { stopped.at(beside, 0x40) }) == "{ before = 0, ... = not available }");
}

TEST_CASE("Variants.unknownOnesInMembersWithoutANameLeaveNamesOpen", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    auto const tag = made.base("u8", Encoding::Unsigned, 1);
    auto const some = fieldsOf(made, "Some", { { "x", integer, 4 } });
    auto const inner = made.begin(Tag::StructureType, { number(At::ByteSize, 8) });
    addPart(made, tag, { { "Some", some, picks(1) } });
    made.end();
    auto const outer = made.begin(Tag::StructureType, { named("Outer"), number(At::ByteSize, 12) });
    made.member("a", integer, 8);
    made.member("", inner, 0);
    made.end();
    auto const derived = made.begin(Tag::StructureType, { named("Derived"), number(At::ByteSize, 12) });
    made.add(Tag::Inheritance, { ofType(outer), number(At::DataMemberLocation, 0) });
    made.end();
    // The members of one that has a name are none of the structure's.
    auto const named = made.begin(Tag::StructureType,
                                  { ::isoline::symbols::testing::named("Named"), number(At::ByteSize, 8) });
    made.member("it", inner, 0);
    made.end();
    auto stopped = Stopped { made };
    for (auto const type: { outer, derived })
    {
        auto const value = Value { stopped.at(type, 0x40) };
        stopped.guest.put(0x40, 0, 1);
        auto const lost = value.child("x");
        CHECK_FALSE(lost.value.has_value());
        CHECK(lost.certainty == Certainty::Uncertain);
        CHECK(lost.detail == NoneFits);
        stopped.guest.put(0x40, 1, 1);
        CHECK(value.child("x").value.has_value());
        CHECK(value.child("y").certainty == Certainty::Certain);
    }
    stopped.guest.put(0x40, 0, 1);
    CHECK(Value { stopped.at(named, 0x40) }.child("x").certainty == Certainty::Certain);
}
