// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <initializer_list>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/dwarf/Attribute.hpp>
#include <isoline/dwarf/ByteReader.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Limits.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/dwarf/Unit.hpp>
#include <isoline/dwarf/detail/Forms.hpp>
#include <isoline/dwarf/testing/SectionBuilder.hpp>

using namespace isoline::dwarf;
using isoline::dwarf::testing::Bytes;
using isoline::dwarf::testing::SectionBuilder;

namespace
{

[[nodiscard]] std::unexpected<Error> failed(ErrorCode code, SectionId section, uint64_t offset)
{
    return std::unexpected { Error { .code = code, .section = section, .offset = offset } };
}

/// Opens what @p builder holds, which must be possible.
[[nodiscard]] DebugInfo open(SectionBuilder& builder, Limits const& limits = {})
{
    auto info = DebugInfo::of(builder.sections(), limits);
    REQUIRE(info.has_value());
    return *std::move(info);
}

/// The attribute @p name of the root of unit @p unit, which must be there.
[[nodiscard]] Attribute rootAttribute(DebugInfo const& info, At name, std::size_t unit = 0)
{
    auto const root = info.units()[unit].root();
    REQUIRE(root.has_value());
    auto const attribute = root->attribute(name);
    REQUIRE(attribute.has_value());
    REQUIRE(attribute->has_value());
    return **attribute;
}

/// The error of @p result alone, so that results of any type can be compared.
template <typename T>
[[nodiscard]] std::optional<Error> errorOf(Expected<T> const& result)
{
    return result.has_value() ? std::nullopt : std::optional { result.error() };
}

template <typename T>
[[nodiscard]] std::optional<ErrorCode> codeOf(Expected<T> const& result)
{
    return errorOf(result).transform([](Error const& error) { return error.code; });
}

/// The bytes of a view as numbers.
[[nodiscard]] std::vector<int> numbersOf(std::span<std::byte const> bytes)
{
    auto numbers = std::vector<int> {};
    for (auto const byte: bytes)
        numbers.push_back(std::to_integer<int>(byte));
    return numbers;
}

/// Which accessors of an attribute give a value, in the order of the class, a letter each.
[[nodiscard]] std::string kindsOf(Attribute const& attribute)
{
    auto kinds = std::string {};
    auto const add = [&kinds](char letter, auto const& result) {
        if (result.has_value())
            kinds.push_back(letter);
    };
    add('u', attribute.asUnsigned());
    add('s', attribute.asSigned());
    add('t', attribute.asString());
    add('a', attribute.asAddress());
    add('r', attribute.asReference());
    add('e', attribute.asExpression());
    add('b', attribute.asBytes());
    if (attribute.asFlag() != FlagState::NoFlag)
        kinds.push_back('f');
    add('o', attribute.asOffset());
    return kinds;
}

/// Visits every entry of @p info both ways and asks every attribute for every kind of value.
/// @return How many entries next() and the children with their siblings visited.
[[nodiscard]] std::pair<std::size_t, std::size_t> visitAll(DebugInfo const& info)
{
    auto counts = std::pair<std::size_t, std::size_t> {};
    auto const visitTree = [&counts](auto const& self, Entry const& entry) -> void {
        ++counts.second;
        auto child = entry.firstChild();
        while (child.has_value() && child->has_value())
        {
            self(self, **child);
            child = (*child)->nextSibling();
        }
    };
    for (auto const& unit: info.units())
    {
        auto const root = unit.root();
        if (!root.has_value())
            continue;
        auto entry = std::optional { *root };
        while (entry.has_value())
        {
            ++counts.first;
            auto attributes = entry->attributes();
            auto attribute = attributes.next();
            while (attribute.has_value() && attribute->has_value())
            {
                static_cast<void>(kindsOf(**attribute));
                attribute = attributes.next();
            }
            entry = entry->next().value_or(std::nullopt);
        }
        visitTree(visitTree, *root);
    }
    return counts;
}

/// A builder with one unit whose root has the one attribute At::Name in @p form.
[[nodiscard]] SectionBuilder withValue(Form form,
                                       Bytes const& value,
                                       testing::UnitOptions const& options = {})
{
    auto builder = SectionBuilder {};
    builder.abbreviation(1, Tag::CompileUnit, HasChildren::No, { { .name = At::Name, .form = form } });
    builder.unit(options);
    builder.entry(1, value);
    return builder;
}

/// Numbers that look random and are the same on every host.
class SplitMix
{
  public:
    explicit SplitMix(uint64_t state) noexcept: _state { state } {}

    /// The next number.
    [[nodiscard]] uint64_t next() noexcept
    {
        _state += 0x9e37'79b9'7f4a'7c15;
        auto mixed = _state;
        mixed = (mixed ^ (mixed >> 30U)) * 0xbf58'476d'1ce4'e5b9;
        mixed = (mixed ^ (mixed >> 27U)) * 0x94d0'49bb'1331'11eb;
        return mixed ^ (mixed >> 31U);
    }

  private:
    uint64_t _state;
};

constexpr auto CompileRow = 1U;
constexpr auto NamespaceRow = 2U;
constexpr auto TypeRow = 3U;

/// Declares a unit with a name, a namespace with a name and children, and a type with a name and a size.
void declareCommon(SectionBuilder& builder)
{
    builder.abbreviation(
        CompileRow, Tag::CompileUnit, HasChildren::Yes, { { .name = At::Name, .form = Form::String } });
    builder.abbreviation(
        NamespaceRow, Tag::Namespace, HasChildren::Yes, { { .name = At::Name, .form = Form::String } });
    builder.abbreviation(
        TypeRow,
        Tag::BaseType,
        HasChildren::No,
        { { .name = At::Name, .form = Form::String }, { .name = At::ByteSize, .form = Form::Data1 } });
}

} // namespace

TEST_CASE("DwarfUnits.ofBothVersions", "[dwarf]")
{
    auto builder = SectionBuilder {};
    declareCommon(builder);
    auto const first = builder.unit({ .version = 4, .addressSize = 4 });
    builder.entry(CompileRow, Bytes {}.string("a.c"));
    builder.endChildren();
    auto const second = builder.unit({ .version = 5, .addressSize = 8, .type = UnitType::Partial });
    auto const root = builder.entry(CompileRow, Bytes {}.string("b.c"));
    builder.endChildren();
    auto const info = open(builder);

    REQUIRE(info.units().size() == 2);
    auto const& a = info.units()[0];
    auto const& b = info.units()[1];
    CHECK(a.version() == 4);
    CHECK(a.addressSize() == 4);
    CHECK(a.type() == UnitType::Compile);
    CHECK(a.offset() == first);
    CHECK(a.endOffset() == second);
    CHECK_FALSE(a.problem().has_value());
    CHECK(b.version() == 5);
    CHECK(b.addressSize() == 8);
    CHECK(b.type() == UnitType::Partial);
    CHECK(b.offset() == second);
    CHECK(b.endOffset() == info.sections()[SectionId::Info].size());

    CHECK(rootAttribute(info, At::Name, 0).asString() == "a.c");
    CHECK(rootAttribute(info, At::Name, 1).asString() == "b.c");
    REQUIRE(b.root().has_value());
    CHECK(b.root()->offset() == root);
    CHECK(b.root()->tag() == Tag::CompileUnit);
    CHECK(b.root()->depth() == 1);
    CHECK(&b.root()->unit() == &b);

    CHECK(info.unitAt(0) == info.units().data());
    CHECK(info.unitAt(second - 1) == &a);
    CHECK(info.unitAt(second) == &b);
    CHECK(info.unitAt(b.endOffset()) == nullptr);
}

TEST_CASE("DwarfUnits.openingReadsTheHeadersAlone", "[dwarf]")
{
    auto builder = SectionBuilder {};
    declareCommon(builder);
    for (auto const unit: std::views::iota(0, 100))
    {
        builder.unit({ .version = static_cast<uint16_t>(unit % 2 == 0 ? 4 : 5) });
        builder.entry(CompileRow, Bytes {}.string("some/long/name/of/a/file.cpp"));
        builder.endChildren();
    }
    auto const info = open(builder);
    REQUIRE(info.units().size() == 100);
    // 11 bytes for a header of version 4, 12 for one of version 5.
    CHECK(info.counters()[SectionId::Info] == (50 * 11) + (50 * 12));
    CHECK(info.counters()[SectionId::Abbrev] == 0);

    // One entry reads its own unit, and the abbreviations once for all units that share them.
    CHECK(info.units()[70].root().has_value());
    CHECK(info.counters()[SectionId::Info] == (50 * 11) + (50 * 12) + 1);
    auto const abbreviations = info.counters()[SectionId::Abbrev];
    CHECK(abbreviations == info.sections()[SectionId::Abbrev].size());
    CHECK(info.units()[71].root().has_value());
    CHECK(info.counters()[SectionId::Abbrev] == abbreviations);
}

TEST_CASE("DwarfUnits.whatIsKeptIsCounted", "[dwarf]")
{
    auto const build = [](int units) {
        auto builder = SectionBuilder {};
        declareCommon(builder);
        for ([[maybe_unused]] auto const unit: std::views::iota(0, units))
        {
            builder.unit();
            builder.entry(CompileRow, Bytes {}.string("a.c"));
            builder.endChildren();
        }
        return builder;
    };
    auto one = build(1);
    auto many = build(101);
    auto const small = open(one);
    auto const large = open(many);
    // The units, which share their abbreviations.
    CHECK(large.keptBytes() - small.keptBytes() == 100 * sizeof(Unit));

    // Three abbreviations of 16 bytes and what holds them, once for all units.
    auto const before = large.keptBytes();
    CHECK(large.units()[5].root().has_value());
    auto const after = large.keptBytes();
    CHECK(after >= before + 48);
    CHECK(after < before + 200);
    CHECK(visitAll(large).first == 101);
    CHECK(large.keptBytes() == after);
}

TEST_CASE("DwarfUnits.unsupportedOnesLeaveTheOthers", "[dwarf]")
{
    auto builder = SectionBuilder {};
    declareCommon(builder);
    auto expected = std::vector<Error> {};
    auto const refuse = [&](ErrorCode code, testing::UnitOptions const& options) {
        auto const offset = builder.unit(options);
        builder.entry(CompileRow, Bytes {}.string("x"));
        expected.push_back(Error { .code = code, .section = SectionId::Info, .offset = offset });
    };
    refuse(ErrorCode::UnsupportedUnit, { .type = UnitType::SplitCompile });
    refuse(ErrorCode::UnsupportedUnit, { .type = UnitType::SplitType });
    refuse(ErrorCode::UnsupportedUnit, { .type = UnitType::Skeleton });
    refuse(ErrorCode::UnsupportedUnit, { .type = UnitType::Type });
    refuse(ErrorCode::UnsupportedUnit, { .type = UnitType { 0x80 } });
    refuse(ErrorCode::UnsupportedUnit, { .addressSize = 2 });
    refuse(ErrorCode::UnsupportedUnit, { .version = 4, .addressSize = 0 });
    refuse(ErrorCode::UnsupportedVersion, { .version = 3 });
    refuse(ErrorCode::UnsupportedVersion, { .version = 6 });
    builder.unit();
    builder.entry(CompileRow, Bytes {}.string("last.c"));
    builder.endChildren();
    // A unit in the 64-bit format.
    auto& bytes = builder.section(SectionId::Info);
    static_cast<void>(builder.sections());
    expected.push_back(
        Error { .code = ErrorCode::UnsupportedUnit, .section = SectionId::Info, .offset = bytes.size() });
    bytes.u32(0xffff'ffff).u64(12).u16(5).u8(1).u8(4).u64(0);

    auto const info = open(builder);
    REQUIRE(info.units().size() == expected.size() + 1);
    CHECK(rootAttribute(info, At::Name, expected.size() - 1).asString() == "last.c");
    auto refused = std::vector<Error> {};
    for (auto const& unit: info.units())
        if (unit.problem().has_value())
        {
            CHECK(errorOf(unit.root()) == unit.problem());
            CHECK(errorOf(info.entryAt(unit.endOffset() - 1)) == unit.problem());
            CHECK(errorOf(unit.addressAt(0)) == unit.problem());
            CHECK(errorOf(unit.stringAt(0)) == unit.problem());
            CHECK(errorOf(unit.rangeListAt(0)) == unit.problem());
            CHECK(errorOf(unit.locationListAt(0)) == unit.problem());
            refused.push_back(*unit.problem());
        }
    CHECK(refused == expected);
}

TEST_CASE("DwarfUnits.headersThatDoNotFit", "[dwarf]")
{
    // Each unit ends within its header, one byte later than the last.
    for (auto const version: { 4U, 5U })
    {
        auto header = Bytes {}.u16(version);
        if (version == 5)
            header.u8(1).u8(4).u32(0);
        else
            header.u32(0).u8(4);
        auto builder = SectionBuilder {};
        declareCommon(builder);
        for (auto const size: std::views::iota(0U, header.size()))
        {
            auto part = header;
            part.truncate(size);
            builder.section(SectionId::Info).u32(size).append(part);
        }
        auto const info = open(builder);
        REQUIRE(info.units().size() == header.size());
        for (auto const& unit: info.units())
            CHECK(codeOf(unit.root()) == ErrorCode::Truncated);
    }
}

TEST_CASE("DwarfUnits.withoutEntries", "[dwarf]")
{
    auto builder = SectionBuilder {};
    declareCommon(builder);
    auto const offset = builder.unit();
    auto const info = open(builder);
    CHECK(errorOf(info.units()[0].root())
          == Error { .code = ErrorCode::BadOffset, .section = SectionId::Info, .offset = offset + 12 });
}

TEST_CASE("DwarfUnits.lengthsPastTheSection", "[dwarf]")
{
    auto const openBytes = [](Bytes const& bytes) {
        auto builder = SectionBuilder {};
        declareCommon(builder);
        builder.unit();
        builder.entry(CompileRow, Bytes {}.string(""));
        builder.endChildren();
        static_cast<void>(builder.sections());
        builder.section(SectionId::Info).append(bytes);
        return errorOf(DebugInfo::of(builder.sections()));
    };
    auto const at15 = [](ErrorCode code) {
        return Error { .code = code, .section = SectionId::Info, .offset = 15 };
    };
    CHECK(openBytes({}) == std::nullopt);
    CHECK(openBytes(Bytes {}.u32(3).u16(5)) == at15(ErrorCode::Truncated));
    CHECK(openBytes(Bytes {}.u32(0xffff'ffef).u16(5)) == at15(ErrorCode::Truncated));
    CHECK(openBytes(Bytes {}.u32(0xffff'ffff).u64(std::numeric_limits<uint64_t>::max()))
          == at15(ErrorCode::Truncated));
    // The end of the unit would wrap to its start.
    CHECK(openBytes(Bytes {}.u32(0xffff'ffff).u64(std::numeric_limits<uint64_t>::max() - 26))
          == at15(ErrorCode::Truncated));
    CHECK(openBytes(Bytes {}.u32(0xffff'fff5)) == at15(ErrorCode::BadForm));
    CHECK(openBytes(Bytes {}.u16(1)) == at15(ErrorCode::Truncated));
}

TEST_CASE("DwarfUnits.missingSections", "[dwarf]")
{
    CHECK(errorOf(DebugInfo::of({}))
          == Error { .code = ErrorCode::NoSection, .section = SectionId::Info, .offset = 0 });

    auto builder = SectionBuilder {};
    builder.unit();
    builder.entry(1);
    auto const info = open(builder);
    CHECK(errorOf(info.units()[0].root())
          == Error { .code = ErrorCode::NoSection, .section = SectionId::Abbrev, .offset = 0 });
}

TEST_CASE("DwarfUnits.limits", "[dwarf]")
{
    auto builder = SectionBuilder {};
    declareCommon(builder);
    for ([[maybe_unused]] auto const unit: std::views::iota(0, 3))
        builder.unit();
    CHECK(errorOf(DebugInfo::of(builder.sections(), { .units = 3 })) == std::nullopt);
    CHECK(errorOf(DebugInfo::of(builder.sections(), { .units = 2 }))
          == Error { .code = ErrorCode::LimitReached, .section = SectionId::Info, .offset = 24 });
    // All sections but .debug_info are shorter.
    static_cast<void>(builder.sections());
    REQUIRE(builder.section(SectionId::Abbrev).size() < 35);
    CHECK(errorOf(DebugInfo::of(builder.sections(), { .sectionSize = 36 })) == std::nullopt);
    CHECK(errorOf(DebugInfo::of(builder.sections(), { .sectionSize = 35 }))
          == Error { .code = ErrorCode::LimitReached, .section = SectionId::Info, .offset = 35 });
    CHECK(open(builder, { .units = 7 }).units()[0].limits().units == 7);
}

TEST_CASE("DwarfUnits.surviveAMoveOfTheDebugInfo", "[dwarf]")
{
    auto builder = SectionBuilder {};
    declareCommon(builder);
    builder.unit();
    builder.entry(CompileRow, Bytes {}.string("a.c"));
    builder.entry(TypeRow, Bytes {}.string("int").u8(4));
    builder.endChildren();
    auto first = open(builder);
    auto const& unit = first.units()[0];
    auto const root = unit.root();
    REQUIRE(root.has_value());
    auto const name = rootAttribute(first, At::Name);

    auto second = std::move(first);
    CHECK(second.units().data() == &unit);
    CHECK(name.asString() == "a.c");
    auto other = SectionBuilder {};
    declareCommon(other);
    other.unit();
    auto third = open(other);
    third = std::move(second);
    auto const child = root->firstChild();
    REQUIRE(child.has_value());
    REQUIRE(child->has_value());
    CHECK((*child)->tag() == Tag::BaseType);
    CHECK(&(*child)->unit() == third.units().data());
}

TEST_CASE("DwarfEntries.childrenAndSiblings", "[dwarf]")
{
    auto builder = SectionBuilder {};
    declareCommon(builder);
    builder.unit();
    auto offsets = std::vector<uint64_t> {};
    auto const add = [&](uint32_t code, Bytes const& values) {
        offsets.push_back(builder.entry(code, values));
    };
    add(CompileRow, Bytes {}.string("a.cpp"));
    add(NamespaceRow, Bytes {}.string("outer"));
    add(NamespaceRow, Bytes {}.string("empty"));
    builder.endChildren();
    add(NamespaceRow, Bytes {}.string("inner"));
    add(TypeRow, Bytes {}.string("int").u8(4));
    add(TypeRow, Bytes {}.string("char").u8(1));
    builder.endChildren();
    builder.endChildren();
    add(TypeRow, Bytes {}.string("long").u8(8));
    builder.endChildren();
    // Linkers may fill the rest of a unit with zeros.
    builder.endChildren();
    builder.endChildren();
    auto const info = open(builder);

    auto const root = info.units()[0].root();
    REQUIRE(root.has_value());
    auto const nameOf = [](Expected<std::optional<Entry>> const& entry) -> std::string {
        if (!entry.has_value())
            return describe(entry.error());
        if (!entry->has_value())
            return "none";
        return std::string { (*entry)->attribute(At::Name)->value().asString().value() };
    };
    auto const outer = root->firstChild();
    REQUIRE(nameOf(outer) == "outer");
    CHECK((*outer)->depth() == 2);
    auto const empty = (*outer)->firstChild();
    REQUIRE(nameOf(empty) == "empty");
    CHECK(nameOf((*empty)->firstChild()) == "none");
    auto const inner = (*empty)->nextSibling();
    REQUIRE(nameOf(inner) == "inner");
    CHECK((*inner)->depth() == 3);
    CHECK(nameOf((*inner)->nextSibling()) == "none");
    auto const number = (*inner)->firstChild();
    REQUIRE(nameOf(number) == "int");
    CHECK((*number)->depth() == 4);
    CHECK(nameOf((*number)->firstChild()) == "none");
    auto const character = (*number)->nextSibling();
    REQUIRE(nameOf(character) == "char");
    CHECK(nameOf((*character)->nextSibling()) == "none");
    auto const last = (*outer)->nextSibling();
    REQUIRE(nameOf(last) == "long");
    CHECK((*last)->depth() == 2);
    CHECK(nameOf((*last)->nextSibling()) == "none");
    CHECK(nameOf(root->nextSibling()) == "none");

    // The whole unit by next(), in the order of the section.
    auto visited = std::vector<uint64_t> {};
    auto depths = std::vector<int> {};
    auto entry = std::optional { *root };
    while (entry.has_value())
    {
        visited.push_back(entry->offset());
        depths.push_back(entry->depth());
        auto const next = entry->next();
        REQUIRE(next.has_value());
        entry = *next;
    }
    CHECK(visited == offsets);
    CHECK(depths == std::vector { 1, 2, 3, 3, 4, 4, 2 });
    CHECK(visitAll(info) == std::pair { offsets.size(), offsets.size() });

    // Each is found again by its offset. A walk from there stays below it, but its siblings can be asked for.
    for (auto const offset: offsets)
        CHECK(info.entryAt(offset).transform(&Entry::offset) == offset);
    auto const again = info.entryAt((*inner)->offset());
    REQUIRE(again.has_value());
    CHECK(again->depth() == 1);
    CHECK(nameOf(again->next()) == "int");
    CHECK(nameOf(again->next()->value().next()) == "char");
    CHECK(nameOf(again->next()->value().next()->value().next()) == "none");
    CHECK(nameOf(info.entryAt((*empty)->offset())->nextSibling()) == "inner");
}

TEST_CASE("DwarfEntries.nextTakesTheEndOfTheAttributes", "[dwarf]")
{
    auto builder = SectionBuilder {};
    declareCommon(builder);
    builder.unit();
    builder.entry(CompileRow, Bytes {}.string("a.c"));
    auto const number = builder.entry(TypeRow, Bytes {}.string("int").u8(4));
    auto const character = builder.entry(TypeRow, Bytes {}.string("char").u8(1));
    builder.endChildren();
    auto const info = open(builder);
    auto const root = info.units()[0].root();
    REQUIRE(root.has_value());
    auto const offsetOf = [](Expected<std::optional<Entry>> const& entry) {
        return entry.has_value() && entry->has_value() ? (*entry)->offset() : 0;
    };
    auto const entry = root->next();
    REQUIRE(offsetOf(entry) == number);

    // From any place: before the first attribute, behind one, and behind all.
    auto cursor = (*entry)->attributes();
    CHECK(offsetOf((*entry)->next(cursor)) == character);
    CHECK(cursor.next().has_value());
    CHECK(offsetOf((*entry)->next(cursor)) == character);
    CHECK(cursor.next().has_value());
    // Then it reads no more than the number of the next entry.
    auto const counted = info.counters();
    CHECK(offsetOf((*entry)->next(cursor)) == character);
    CHECK(info.counters()[SectionId::Info] == counted[SectionId::Info] + 1);
    CHECK(info.counters()[SectionId::Abbrev] <= counted[SectionId::Abbrev] + 2);
    // That of another entry is not used.
    CHECK(offsetOf((*entry)->next(root->attributes())) == character);
    CHECK(offsetOf(root->next(cursor)) == number);

    // What cannot be read is the same failure either way.
    auto damaged = withValue(Form::Data4, Bytes {}.u16(0));
    auto const other = open(damaged);
    auto const cut = other.units()[0].root();
    REQUIRE(cut.has_value());
    CHECK(codeOf(cut->next(cut->attributes())) == ErrorCode::Truncated);
}

TEST_CASE("DwarfEntries.aRootHasNoSibling", "[dwarf]")
{
    // The unit ends with its only entry: no zero follows that would end a list.
    auto builder = SectionBuilder {};
    declareCommon(builder);
    builder.unit();
    auto const type = builder.entry(TypeRow, Bytes {}.string("int").u8(4));
    auto const info = open(builder);
    auto const root = info.units()[0].root();
    REQUIRE(root.has_value());
    CHECK(root->nextSibling().transform([](auto const& entry) { return entry.has_value(); }) == false);
    // Found by its offset, it is the same entry.
    CHECK(info.entryAt(type)->nextSibling().transform([](auto const& entry) { return entry.has_value(); })
          == false);
}

TEST_CASE("DwarfEntries.placesWithoutAnEntry", "[dwarf]")
{
    auto builder = SectionBuilder {};
    declareCommon(builder);
    builder.unit();
    auto const root = builder.entry(CompileRow, Bytes {}.string("a"));
    auto const end = builder.section(SectionId::Info).size();
    builder.endChildren();
    auto const info = open(builder);
    auto const badOffset = [](uint64_t offset) {
        return Error { .code = ErrorCode::BadOffset, .section = SectionId::Info, .offset = offset };
    };
    CHECK(errorOf(info.entryAt(0)) == badOffset(0));
    CHECK(errorOf(info.entryAt(root - 1)) == badOffset(root - 1));
    CHECK(errorOf(info.entryAt(end)) == badOffset(end));
    CHECK(errorOf(info.entryAt(end + 1)) == badOffset(end + 1));
    CHECK(errorOf(info.units()[0].entryAt(end + 1)) == badOffset(end + 1));
    // 2^32 more than the root's place.
    CHECK(errorOf(info.units()[0].entryAt(root + 0x1'0000'0000)) == badOffset(root + 0x1'0000'0000));
}

TEST_CASE("DwarfEntries.aLyingSiblingIsIgnored", "[dwarf]")
{
    auto builder = SectionBuilder {};
    builder.abbreviation(1, Tag::CompileUnit, HasChildren::Yes);
    builder.abbreviation(
        2, Tag::Namespace, HasChildren::Yes, { { .name = At::Sibling, .form = Form::Ref4 } });
    builder.abbreviation(3, Tag::BaseType, HasChildren::No);
    builder.unit();
    builder.entry(1);
    // Back to itself, and far out of the unit.
    for (auto const sibling: { 13U, 0xffff'ffffU })
    {
        builder.entry(2, Bytes {}.u32(sibling));
        builder.entry(3);
        builder.endChildren();
    }
    auto const type = builder.entry(3);
    builder.endChildren();
    auto const info = open(builder);
    auto const third = info.units()[0].root()->firstChild()->value().nextSibling()->value().nextSibling();
    REQUIRE(third.has_value());
    REQUIRE(third->has_value());
    CHECK((*third)->offset() == type);
    CHECK(visitAll(info) == std::pair<std::size_t, std::size_t> { 6, 6 });
}

TEST_CASE("DwarfEntries.nestedTooDeeply", "[dwarf]")
{
    auto const nested = [](int levels) {
        auto builder = SectionBuilder {};
        builder.abbreviation(1, Tag::LexicalBlock, HasChildren::Yes);
        builder.unit();
        for ([[maybe_unused]] auto const level: std::views::iota(0, levels))
            builder.entry(1);
        for ([[maybe_unused]] auto const level: std::views::iota(0, levels))
            builder.endChildren();
        return builder;
    };
    auto fits = nested(512);
    CHECK(visitAll(open(fits)) == std::pair<std::size_t, std::size_t> { 512, 512 });

    auto tooDeep = nested(513);
    auto const info = open(tooDeep);
    auto const problem = Error { .code = ErrorCode::TooDeep, .section = SectionId::Info, .offset = 12 + 512 };
    auto entry = info.units()[0].root().value();
    for ([[maybe_unused]] auto const level: std::views::iota(1, 512))
        entry = entry.next()->value();
    CHECK(entry.depth() == 512);
    CHECK(errorOf(entry.next()) == problem);
    CHECK(errorOf(entry.firstChild()) == problem);
    // On the way to a sibling, too.
    CHECK(errorOf(info.units()[0].root()->firstChild()->value().nextSibling()) == problem);
}

TEST_CASE("DwarfEntries.aUnitThatEndsTooEarly", "[dwarf]")
{
    auto builder = SectionBuilder {};
    declareCommon(builder);
    builder.unit();
    builder.entry(CompileRow, Bytes {}.string("a"));
    auto const type = builder.entry(TypeRow, Bytes {}.string("int").u8(4));
    // The lists of children have no end, but another unit follows, whose bytes are not this one's.
    auto const second = builder.unit();
    builder.entry(TypeRow, Bytes {}.string("cut"));
    auto const info = open(builder);
    auto const problem = Error { .code = ErrorCode::Truncated, .section = SectionId::Info, .offset = second };
    auto const entry = info.entryAt(type);
    REQUIRE(entry.has_value());
    CHECK(errorOf(entry->nextSibling()) == problem);
    CHECK(errorOf(info.units()[0].root()->next()->value().next()) == problem);

    // The last attribute of the second unit's root is missing.
    auto const root = info.units()[1].root();
    REQUIRE(root.has_value());
    CHECK(root->attribute(At::Name)->value().asString() == "cut");
    auto const end = uint64_t { info.sections()[SectionId::Info].size() };
    auto const cut = Error { .code = ErrorCode::Truncated, .section = SectionId::Info, .offset = end };
    CHECK(errorOf(root->attribute(At::ByteSize)) == cut);
    CHECK(errorOf(root->next()) == cut);
    CHECK(errorOf(root->firstChild()) == std::nullopt);
}

TEST_CASE("DwarfEntries.damageBehindAnEntryEndsEveryWalk", "[dwarf]")
{
    // The size of the first entry's values is fixed, so the damage is found without reading them.
    auto builder = SectionBuilder {};
    builder.abbreviation(
        1, Tag::CompileUnit, HasChildren::Yes, { { .name = At::ByteSize, .form = Form::Data4 } });
    builder.abbreviation(2, Tag::Namespace, HasChildren::Yes);
    builder.unit();
    builder.entry(1, Bytes {}.u16(1));
    auto const second = builder.unit();
    builder.entry(1, Bytes {}.u32(1));
    builder.entry(2);
    auto const bad = builder.entry(1, Bytes {}.u16(1));
    auto const info = open(builder);
    auto const first = info.units()[0].root();
    REQUIRE(first.has_value());
    CHECK(codeOf(first->firstChild()) == ErrorCode::Truncated);
    CHECK(codeOf(first->next()) == ErrorCode::Truncated);
    CHECK(codeOf(first->attribute(At::Name)) == ErrorCode::Truncated);
    auto const child = info.entryAt(second + 12)->firstChild();
    REQUIRE(child.has_value());
    REQUIRE(child->has_value());
    CHECK(errorOf((*child)->nextSibling())
          == Error { .code = ErrorCode::Truncated, .section = SectionId::Info, .offset = bad + 1 });
}

TEST_CASE("DwarfAbbreviations.inAnyOrder", "[dwarf]")
{
    auto builder = SectionBuilder {};
    builder.abbreviation(700, Tag::CompileUnit, HasChildren::Yes);
    builder.abbreviation(5, Tag::BaseType, HasChildren::No);
    builder.abbreviation(2, Tag::Namespace, HasChildren::Yes);
    // The first of two counts.
    builder.abbreviation(5, Tag::Variable, HasChildren::No);
    builder.abbreviation(3, Tag::Member, HasChildren::No);
    builder.unit();
    builder.entry(700);
    builder.entry(5);
    builder.entry(3);
    builder.entry(2);
    builder.endChildren();
    auto const missing = builder.entry(4);
    auto const info = open(builder);
    auto tags = std::vector<Tag> {};
    auto entry = info.units()[0].root();
    REQUIRE(entry.has_value());
    auto problem = std::optional<Error> {};
    while (!problem.has_value())
    {
        tags.push_back(entry->tag());
        auto const next = entry->next();
        problem = errorOf(next);
        if (!problem.has_value())
            entry = next->value();
    }
    CHECK(tags == std::vector { Tag::CompileUnit, Tag::BaseType, Tag::Member, Tag::Namespace });
    CHECK(problem
          == Error { .code = ErrorCode::BadAbbreviation, .section = SectionId::Info, .offset = missing });
}

TEST_CASE("DwarfAbbreviations.repeatedOnes", "[dwarf]")
{
    // From the last number down to 1, with one number three times: the first of the three counts.
    constexpr auto Count = 500U;
    constexpr auto Repeated = 250U;
    auto builder = SectionBuilder {};
    for (auto const code: std::views::iota(1U, Count + 1) | std::views::reverse)
    {
        builder.abbreviation(code, Tag { static_cast<uint16_t>(code) }, HasChildren::No);
        if (code == Repeated)
        {
            builder.abbreviation(Repeated, Tag { 0x1001 }, HasChildren::No);
            builder.abbreviation(1, Tag { 0x1002 }, HasChildren::No);
        }
        if (code == Repeated / 2)
            builder.abbreviation(Repeated, Tag { 0x1003 }, HasChildren::No);
    }
    for (auto const code: { Repeated, 1U, Count })
    {
        builder.unit({ .abbreviations = 0 });
        builder.entry(code);
    }
    auto const info = open(builder);
    CHECK(info.units()[0].root().transform(&Entry::tag) == Tag { Repeated });
    CHECK(info.units()[1].root().transform(&Entry::tag) == Tag { 0x1002 });
    CHECK(info.units()[2].root().transform(&Entry::tag) == Tag { Count });

    // What does not count takes no memory.
    auto const keptOf = [](int count) {
        auto same = SectionBuilder {};
        for ([[maybe_unused]] auto const row: std::views::iota(0, count))
            same.abbreviation(1, Tag::CompileUnit, HasChildren::No);
        same.unit({ .abbreviations = 0 });
        same.entry(1);
        auto const opened = open(same);
        CHECK(opened.units()[0].root().has_value());
        return opened.keptBytes();
    };
    CHECK(keptOf(5000) == keptOf(1));
}

TEST_CASE("DwarfAbbreviations.aTableEndsAtItsZero", "[dwarf]")
{
    // The table behind it is named only by a unit that is not supported, and so ends no other.
    auto builder = SectionBuilder {};
    auto const first = builder.abbreviationTable();
    builder.abbreviation(1, Tag::CompileUnit, HasChildren::Yes);
    auto const second = builder.abbreviationTable();
    builder.abbreviation(2, Tag::BaseType, HasChildren::No);
    builder.unit({ .abbreviations = first });
    builder.entry(1);
    auto const child = builder.entry(2);
    builder.unit({ .type = UnitType::SplitCompile, .abbreviations = second });
    auto const info = open(builder);
    auto const root = info.units()[0].root();
    REQUIRE(root.has_value());
    CHECK(errorOf(root->firstChild())
          == Error { .code = ErrorCode::BadAbbreviation, .section = SectionId::Info, .offset = child });
}

TEST_CASE("DwarfAbbreviations.unsupportedUnitsCutNoTable", "[dwarf]")
{
    // Each names a place within the table of the first unit, whose later rows stay readable.
    auto builder = SectionBuilder {};
    declareCommon(builder);
    builder.unit({ .abbreviations = 0 });
    builder.entry(CompileRow, Bytes {}.string("a.c"));
    builder.entry(TypeRow, Bytes {}.string("int").u8(4));
    builder.endChildren();
    builder.unit({ .version = 3, .abbreviations = 7 });
    builder.unit({ .type = UnitType::SplitCompile, .abbreviations = 7 });
    builder.unit({ .version = 4, .addressSize = 2, .abbreviations = 8 });
    CHECK(visitAll(open(builder)) == std::pair<std::size_t, std::size_t> { 2, 2 });
}

TEST_CASE("DwarfAbbreviations.damagedOnes", "[dwarf]")
{
    struct Row
    {
        std::string_view what;
        Bytes declaration; // Behind its number, 2.
        Error error;
    };
    // Number 1 takes the first 5 bytes, and the number 2 the next one.
    auto const problem = [](ErrorCode code, uint64_t offset) {
        return Error { .code = code, .section = SectionId::Abbrev, .offset = offset };
    };
    auto const rows = std::to_array<Row>({
        { "no tag", {}, problem(ErrorCode::Truncated, 6) },
        { "a tag beyond 16 bits",
          Bytes {}.uleb(0x1'0011).u8(0).u16(0),
          problem(ErrorCode::BadAbbreviation, 6) },
        { "nothing about children", Bytes {}.uleb(0x11), problem(ErrorCode::Truncated, 7) },
        { "neither with nor without",
          Bytes {}.u8(0x11).u8(2).u16(0),
          problem(ErrorCode::BadAbbreviation, 7) },
        { "no attributes and no end", Bytes {}.u8(0x11).u8(0), problem(ErrorCode::Truncated, 8) },
        { "a name without a form", Bytes {}.u8(0x11).u8(0).u8(3), problem(ErrorCode::Truncated, 9) },
        { "a form of 0", Bytes {}.u8(0x11).u8(0).u8(3).u8(0), problem(ErrorCode::BadAbbreviation, 8) },
        { "a name of 0", Bytes {}.u8(0x11).u8(0).u8(0).u8(3), problem(ErrorCode::BadAbbreviation, 8) },
        { "a form beyond 16 bits",
          Bytes {}.u8(0x11).u8(0).u8(3).uleb(0x1'0008).u16(0),
          problem(ErrorCode::BadAbbreviation, 9) },
        { "an implicit value without its end",
          Bytes {}.u8(0x11).u8(0).u8(3).u8(0x21).u8(0x80),
          problem(ErrorCode::Truncated, 10) },
        { "a tag that is no number",
          Bytes {}.word(~uint64_t { 0 }, 8).word(~uint64_t { 0 }, 8),
          problem(ErrorCode::BadForm, 6) },
    });
    for (auto const& row: rows)
    {
        CAPTURE(row.what);
        auto builder = SectionBuilder {};
        builder.section(SectionId::Abbrev).uleb(1).uleb(0x11).u8(1).u16(0).uleb(2).append(row.declaration);
        builder.unit({ .abbreviations = 0 });
        builder.entry(1);
        builder.entry(2);
        auto const info = open(builder);
        // What stands before the damage is good.
        auto const root = info.units()[0].root();
        REQUIRE(root.has_value());
        CHECK(errorOf(root->firstChild()) == row.error);
    }
}

TEST_CASE("DwarfAbbreviations.numbersBeyond32Bits", "[dwarf]")
{
    auto builder = SectionBuilder {};
    builder.section(SectionId::Abbrev).uleb(0x1'0000'0001).uleb(0x11).u8(0).u16(0);
    builder.unit({ .abbreviations = 0 });
    builder.entry(1);
    CHECK(errorOf(open(builder).units()[0].root())
          == Error { .code = ErrorCode::BadAbbreviation, .section = SectionId::Abbrev, .offset = 0 });

    auto other = SectionBuilder {};
    declareCommon(other);
    auto const offset = other.unit() + 12;
    other.section(SectionId::Info).uleb(0x1'0000'0001).u8(0);
    CHECK(errorOf(open(other).units()[0].root())
          == Error { .code = ErrorCode::BadAbbreviation, .section = SectionId::Info, .offset = offset });
}

TEST_CASE("DwarfAbbreviations.placesPastTheSection", "[dwarf]")
{
    auto builder = SectionBuilder {};
    declareCommon(builder);
    static_cast<void>(builder.sections());
    auto const size = builder.section(SectionId::Abbrev).size();
    for (auto const offset: { size, 0xffff'ffffU, size - 1 })
    {
        builder.unit({ .abbreviations = offset });
        builder.entry(1);
    }
    auto const info = open(builder);
    auto const problem = [](ErrorCode code, SectionId section, uint64_t offset) {
        return Error { .code = code, .section = section, .offset = offset };
    };
    CHECK(errorOf(info.units()[0].root()) == problem(ErrorCode::BadOffset, SectionId::Abbrev, size));
    CHECK(errorOf(info.units()[1].root()) == problem(ErrorCode::BadOffset, SectionId::Abbrev, 0xffff'ffff));
    // The end of a table is a table without a row.
    CHECK(errorOf(info.units()[2].root())
          == problem(ErrorCode::BadAbbreviation, SectionId::Info, info.units()[2].offset() + 12));
}

TEST_CASE("DwarfAbbreviations.tablesThatOverlapAreReadOnce", "[dwarf]")
{
    // Every declaration is claimed as the start of a table: reading each up to the last one would read the
    // section as often as there are units.
    constexpr auto Count = 2000U;
    auto builder = SectionBuilder {};
    auto offsets = std::vector<uint32_t> {};
    for (auto const code: std::views::iota(1U, Count + 1))
    {
        offsets.push_back(builder.section(SectionId::Abbrev).size());
        builder.section(SectionId::Abbrev).uleb(code).uleb(0x11).u8(0).u16(0);
    }
    for (auto const code: std::views::iota(1U, Count + 1))
    {
        builder.unit({ .abbreviations = offsets[code - 1] });
        builder.entry(code);
    }
    auto const info = open(builder);
    for (auto const& unit: info.units())
        CHECK(unit.root().has_value());
    CHECK(info.counters()[SectionId::Abbrev] == info.sections()[SectionId::Abbrev].size());
}

TEST_CASE("DwarfAbbreviations.attributesUpToALimit", "[dwarf]")
{
    // The attributes take no byte in an entry, so an entry of one byte costs as much as there are.
    auto const withAttributes = [](int count) {
        auto builder = SectionBuilder {};
        auto& bytes = builder.section(SectionId::Abbrev).uleb(1).uleb(0x11).u8(0);
        for ([[maybe_unused]] auto const attribute: std::views::iota(0, count))
            bytes.uleb(0x3c).uleb(0x19);
        bytes.u16(0);
        builder.unit({ .abbreviations = 0 });
        builder.entry(1);
        return builder;
    };
    auto fits = withAttributes(256);
    CHECK(open(fits).units()[0].root().has_value());
    auto tooMany = withAttributes(257);
    CHECK(
        errorOf(open(tooMany).units()[0].root())
        == Error { .code = ErrorCode::LimitReached, .section = SectionId::Abbrev, .offset = 3 + (256 * 2) });
}

TEST_CASE("DwarfAbbreviations.sizesBeyondTheirRowAreWalked", "[dwarf]")
{
    // 65,536 bytes, and as many addresses: more than an abbreviation can add up.
    auto const sizeOf = [](Form form, uint32_t count, uint32_t bytes) {
        auto builder = SectionBuilder {};
        auto& table = builder.section(SectionId::Abbrev).uleb(1).uleb(0x11).u8(1);
        for ([[maybe_unused]] auto const attribute: std::views::iota(0U, count))
            table.uleb(0x1c).uleb(std::to_underlying(form));
        table.u16(0).uleb(2).uleb(0x24).u8(0).u16(0);
        builder.unit({ .abbreviations = 0 });
        auto values = Bytes {};
        for ([[maybe_unused]] auto const byte: std::views::iota(0U, bytes))
            values.u8(1);
        auto const root = builder.entry(1, values);
        builder.entry(2);
        builder.endChildren();
        auto const info = open(builder, { .entryAttributes = 0xffff });
        auto const child = info.units()[0].root()->firstChild();
        REQUIRE(child.has_value());
        REQUIRE(child->has_value());
        return (*child)->offset() - root - 1;
    };
    CHECK(sizeOf(Form::Data16, 4095, 65'520) == 65'520);
    CHECK(sizeOf(Form::Data16, 4096, 65'536) == 65'536);
    CHECK(sizeOf(Form::Addr, 0xffff, 262'140) == 262'140);
}

TEST_CASE("DwarfAttributes.everyFormHasItsKind", "[dwarf]")
{
    struct Row
    {
        Form form;
        Bytes value;
        std::string_view kinds;                              // As kindsOf() writes them.
        std::optional<ErrorCode> other = ErrorCode::BadForm; // What asExpression() says, where it has none.
    };
    auto const block = Bytes {}.raw({ 7, 8 });
    auto const rows = std::to_array<Row>({
        { Form::Addr, Bytes {}.u32(0x1234), "a" },
        { Form::Block1, Bytes {}.u8(2).append(block), "b" },
        { Form::Block2, Bytes {}.u16(2).append(block), "b" },
        { Form::Block4, Bytes {}.u32(2).append(block), "b" },
        { Form::Block, Bytes {}.uleb(2).append(block), "b" },
        { Form::Data1, Bytes {}.u8(1), "us" },
        { Form::Data2, Bytes {}.u16(1), "us" },
        { Form::Data4, Bytes {}.u32(1), "us" },
        { Form::Data8, Bytes {}.u64(1), "us" },
        { Form::Data16, Bytes {}.u64(1).u64(2), "b" },
        { Form::Sdata, Bytes {}.sleb(1), "us" },
        { Form::Udata, Bytes {}.uleb(1), "us" },
        { Form::ImplicitConst, {}, "us" },
        { Form::String, Bytes {}.string("text"), "t" },
        { Form::Strp, Bytes {}.u32(0), "t" },
        { Form::LineStrp, Bytes {}.u32(0), "t" },
        { Form::Strx, Bytes {}.uleb(0), "t" },
        { Form::Strx1, Bytes {}.u8(0), "t" },
        { Form::Strx2, Bytes {}.u16(0), "t" },
        { Form::Strx3, Bytes {}.word(0, 3), "t" },
        { Form::Strx4, Bytes {}.u32(0), "t" },
        { Form::Addrx, Bytes {}.uleb(0), "a" },
        { Form::Addrx1, Bytes {}.u8(0), "a" },
        { Form::Addrx2, Bytes {}.u16(0), "a" },
        { Form::Addrx3, Bytes {}.word(0, 3), "a" },
        { Form::Addrx4, Bytes {}.u32(0), "a" },
        { Form::Ref1, Bytes {}.u8(12), "r" },
        { Form::Ref2, Bytes {}.u16(12), "r" },
        { Form::Ref4, Bytes {}.u32(12), "r" },
        { Form::Ref8, Bytes {}.u64(12), "r" },
        { Form::RefUdata, Bytes {}.uleb(12), "r" },
        { Form::RefAddr, Bytes {}.u32(12), "r" },
        { Form::Flag, Bytes {}.u8(1), "f" },
        { Form::FlagPresent, {}, "f" },
        { Form::Exprloc, Bytes {}.uleb(2).append(block), "e" },
        { Form::SecOffset, Bytes {}.u32(5), "o" },
        { Form::Rnglistx, Bytes {}.uleb(0), "o" },
        { Form::Loclistx, Bytes {}.uleb(0), "o" },
        { Form::RefSig8, Bytes {}.u64(0), "", ErrorCode::UnsupportedForm },
        { Form::RefSup4, Bytes {}.u32(0), "", ErrorCode::UnsupportedForm },
        { Form::RefSup8, Bytes {}.u64(0), "", ErrorCode::UnsupportedForm },
        { Form::StrpSup, Bytes {}.u32(0), "", ErrorCode::UnsupportedForm },
        { Form::GNUAddrIndex, Bytes {}.uleb(300), "", ErrorCode::UnsupportedForm },
        { Form::GNUStrIndex, Bytes {}.uleb(300), "", ErrorCode::UnsupportedForm },
        { Form::GNURefAlt, Bytes {}.u32(0), "", ErrorCode::UnsupportedForm },
        { Form::GNUStrpAlt, Bytes {}.u32(0), "", ErrorCode::UnsupportedForm },
        { Form::LLVMAddrxOffset, Bytes {}.uleb(300).u32(0), "", ErrorCode::UnsupportedForm },
    });
    // Directly, and through Form::Indirect, whose value names the form.
    for (auto const isIndirect: { false, true })
        for (auto const& row: rows)
        {
            if (isIndirect && row.form == Form::ImplicitConst)
                continue;
            CAPTURE(isIndirect, std::to_underlying(row.form));
            auto builder = SectionBuilder {};
            auto const strings = builder.stringOffsets({ 0 });
            auto const addresses = builder.addresses(4, { 0x1234 });
            auto const ranges = builder.lists(SectionId::RngLists, 4, { 4 }, Bytes {}.u8(0));
            auto const locations = builder.lists(SectionId::LocLists, 4, { 4 }, Bytes {}.u8(0));
            builder.string("text");
            builder.string("text", SectionId::LineStr);
            builder.abbreviation(
                1,
                Tag::CompileUnit,
                HasChildren::Yes,
                { { .name = At::ConstValue, .form = isIndirect ? Form::Indirect : row.form, .implicit = 9 },
                  { .name = At::StrOffsetsBase, .form = Form::SecOffset },
                  { .name = At::AddrBase, .form = Form::SecOffset },
                  { .name = At::RnglistsBase, .form = Form::SecOffset },
                  { .name = At::LoclistsBase, .form = Form::SecOffset },
                  { .name = At::ByteSize, .form = Form::Data1 } });
            builder.abbreviation(2, Tag::BaseType, HasChildren::No);
            builder.unit();
            auto values = Bytes {};
            if (isIndirect)
                values.uleb(std::to_underlying(row.form));
            values.append(row.value).u32(strings).u32(addresses).u32(ranges).u32(locations).u8(42);
            builder.entry(1, values);
            auto const child = builder.entry(2);
            builder.endChildren();
            auto const info = open(builder);

            auto const attribute = rootAttribute(info, At::ConstValue);
            CHECK(attribute.name() == At::ConstValue);
            CHECK(attribute.form() == row.form);
            CHECK(&attribute.unit() == info.units().data());
            CHECK(kindsOf(attribute) == row.kinds);
            // No row but Exprloc's has an expression.
            if (row.form != Form::Exprloc)
                CHECK(codeOf(attribute.asExpression()) == row.other);
            // What stands behind it is found.
            CHECK(rootAttribute(info, At::ByteSize).asUnsigned() == 42U);
            CHECK(info.units()[0].root()->firstChild()->value().offset() == child);
        }
}

TEST_CASE("DwarfAttributes.everyFormAtItsLimitsIsSteppedOver", "[dwarf]")
{
    constexpr auto Least = std::numeric_limits<int64_t>::min();
    constexpr auto Most = std::numeric_limits<int64_t>::max();
    constexpr auto All = std::numeric_limits<uint64_t>::max();
    struct Row
    {
        Form form;
        Bytes value;
        std::optional<uint64_t> asUnsigned = std::nullopt;
        std::optional<int64_t> asSigned = std::nullopt;
        std::optional<ErrorCode> problem = std::nullopt; // What the accessor of its kind says, if no value.
        int64_t implicit = 0;
    };
    auto const zeros = [](Bytes length, std::size_t count) {
        for ([[maybe_unused]] auto const byte: std::views::iota(std::size_t { 0 }, count))
            length.u8(0);
        return length;
    };
    auto const longText = std::string(70'000, 'x');
    constexpr auto BadOffset = ErrorCode::BadOffset;
    constexpr auto NoSection = ErrorCode::NoSection;
    constexpr auto Unsupported = ErrorCode::UnsupportedForm;
    // The smallest value of each form, then the largest; of blocks and strings, a large one.
    auto const rows = std::to_array<Row>({
        { Form::Addr, Bytes {}.u32(0) },
        { Form::Addr, Bytes {}.u32(All) },
        { Form::Block1, Bytes {}.u8(0) },
        { Form::Block1, zeros(Bytes {}.u8(0xff), 0xff) },
        { Form::Block2, Bytes {}.u16(0) },
        { Form::Block2, zeros(Bytes {}.u16(0xffff), 0xffff) },
        { Form::Block4, Bytes {}.u32(0) },
        { Form::Block4, zeros(Bytes {}.u32(70'000), 70'000) },
        { Form::Block, Bytes {}.uleb(0) },
        { Form::Block, zeros(Bytes {}.uleb(70'000), 70'000) },
        { Form::Exprloc, Bytes {}.uleb(0) },
        { Form::Exprloc, zeros(Bytes {}.uleb(70'000), 70'000) },
        { Form::Data1, Bytes {}.u8(0), 0, 0 },
        { Form::Data1, Bytes {}.u8(All), 0xff, -1 },
        { Form::Data2, Bytes {}.u16(0), 0, 0 },
        { Form::Data2, Bytes {}.u16(All), 0xffff, -1 },
        { Form::Data4, Bytes {}.u32(0), 0, 0 },
        { Form::Data4, Bytes {}.u32(All), 0xffff'ffff, -1 },
        { Form::Data8, Bytes {}.u64(0), 0, 0 },
        { Form::Data8, Bytes {}.u64(All), All, -1 },
        { Form::Data16, Bytes {}.u64(0).u64(0) },
        { Form::Data16, Bytes {}.u64(All).u64(All) },
        { Form::Sdata, Bytes {}.sleb(Least), std::nullopt, Least },
        // The least number an unsigned reading of the same bytes holds, and the first it does not.
        { Form::Sdata, Bytes {}.sleb(Least / 2), std::nullopt, Least / 2 },
        { Form::Sdata, Bytes {}.sleb((Least / 2) - 1), std::nullopt, (Least / 2) - 1 },
        { Form::Sdata, Bytes {}.sleb(Most), uint64_t { Most }, Most },
        { Form::Udata, Bytes {}.uleb(0), 0, 0 },
        { Form::Udata, Bytes {}.uleb(All), All },
        { Form::ImplicitConst, {}, std::nullopt, Least, std::nullopt, Least },
        { Form::ImplicitConst, {}, uint64_t { Most }, Most, std::nullopt, Most },
        { Form::String, Bytes {}.string("") },
        { Form::String, Bytes {}.string(longText), std::nullopt, std::nullopt, ErrorCode::LimitReached },
        { Form::Strp, Bytes {}.u32(0), std::nullopt, std::nullopt, NoSection },
        { Form::Strp, Bytes {}.u32(All), std::nullopt, std::nullopt, NoSection },
        { Form::LineStrp, Bytes {}.u32(0), std::nullopt, std::nullopt, NoSection },
        { Form::LineStrp, Bytes {}.u32(All), std::nullopt, std::nullopt, NoSection },
        { Form::Strx, Bytes {}.uleb(0), std::nullopt, std::nullopt, NoSection },
        { Form::Strx, Bytes {}.uleb(All), std::nullopt, std::nullopt, NoSection },
        { Form::Strx1, Bytes {}.u8(0), std::nullopt, std::nullopt, NoSection },
        { Form::Strx1, Bytes {}.u8(All), std::nullopt, std::nullopt, NoSection },
        { Form::Strx2, Bytes {}.u16(0), std::nullopt, std::nullopt, NoSection },
        { Form::Strx2, Bytes {}.u16(All), std::nullopt, std::nullopt, NoSection },
        { Form::Strx3, Bytes {}.word(0, 3), std::nullopt, std::nullopt, NoSection },
        { Form::Strx3, Bytes {}.word(All, 3), std::nullopt, std::nullopt, NoSection },
        { Form::Strx4, Bytes {}.u32(0), std::nullopt, std::nullopt, NoSection },
        { Form::Strx4, Bytes {}.u32(All), std::nullopt, std::nullopt, NoSection },
        { Form::Addrx, Bytes {}.uleb(0), std::nullopt, std::nullopt, NoSection },
        { Form::Addrx, Bytes {}.uleb(All), std::nullopt, std::nullopt, NoSection },
        { Form::Addrx1, Bytes {}.u8(0), std::nullopt, std::nullopt, NoSection },
        { Form::Addrx1, Bytes {}.u8(All), std::nullopt, std::nullopt, NoSection },
        { Form::Addrx2, Bytes {}.u16(0), std::nullopt, std::nullopt, NoSection },
        { Form::Addrx2, Bytes {}.u16(All), std::nullopt, std::nullopt, NoSection },
        { Form::Addrx3, Bytes {}.word(0, 3), std::nullopt, std::nullopt, NoSection },
        { Form::Addrx3, Bytes {}.word(All, 3), std::nullopt, std::nullopt, NoSection },
        { Form::Addrx4, Bytes {}.u32(0), std::nullopt, std::nullopt, NoSection },
        { Form::Addrx4, Bytes {}.u32(All), std::nullopt, std::nullopt, NoSection },
        { Form::Ref1, Bytes {}.u8(0), std::nullopt, std::nullopt, BadOffset },
        { Form::Ref1, Bytes {}.u8(All), std::nullopt, std::nullopt, BadOffset },
        { Form::Ref2, Bytes {}.u16(0), std::nullopt, std::nullopt, BadOffset },
        { Form::Ref2, Bytes {}.u16(All), std::nullopt, std::nullopt, BadOffset },
        { Form::Ref4, Bytes {}.u32(0), std::nullopt, std::nullopt, BadOffset },
        { Form::Ref4, Bytes {}.u32(All), std::nullopt, std::nullopt, BadOffset },
        { Form::Ref8, Bytes {}.u64(0), std::nullopt, std::nullopt, BadOffset },
        { Form::Ref8, Bytes {}.u64(All), std::nullopt, std::nullopt, BadOffset },
        { Form::RefUdata, Bytes {}.uleb(0), std::nullopt, std::nullopt, BadOffset },
        { Form::RefUdata, Bytes {}.uleb(All), std::nullopt, std::nullopt, BadOffset },
        { Form::RefAddr, Bytes {}.u32(0), std::nullopt, std::nullopt, BadOffset },
        { Form::RefAddr, Bytes {}.u32(All), std::nullopt, std::nullopt, BadOffset },
        { Form::Flag, Bytes {}.u8(0) },
        { Form::Flag, Bytes {}.u8(All) },
        { Form::FlagPresent, {} },
        { Form::SecOffset, Bytes {}.u32(0) },
        { Form::SecOffset, Bytes {}.u32(All) },
        { Form::Rnglistx, Bytes {}.uleb(0), std::nullopt, std::nullopt, NoSection },
        { Form::Rnglistx, Bytes {}.uleb(All), std::nullopt, std::nullopt, NoSection },
        { Form::Loclistx, Bytes {}.uleb(0), std::nullopt, std::nullopt, NoSection },
        { Form::Loclistx, Bytes {}.uleb(All), std::nullopt, std::nullopt, NoSection },
        { Form::RefSig8, Bytes {}.u64(0), std::nullopt, std::nullopt, Unsupported },
        { Form::RefSig8, Bytes {}.u64(All), std::nullopt, std::nullopt, Unsupported },
        { Form::RefSup4, Bytes {}.u32(0), std::nullopt, std::nullopt, Unsupported },
        { Form::RefSup4, Bytes {}.u32(All), std::nullopt, std::nullopt, Unsupported },
        { Form::RefSup8, Bytes {}.u64(0), std::nullopt, std::nullopt, Unsupported },
        { Form::RefSup8, Bytes {}.u64(All), std::nullopt, std::nullopt, Unsupported },
        { Form::StrpSup, Bytes {}.u32(0), std::nullopt, std::nullopt, Unsupported },
        { Form::StrpSup, Bytes {}.u32(All), std::nullopt, std::nullopt, Unsupported },
        { Form::GNUAddrIndex, Bytes {}.uleb(0), std::nullopt, std::nullopt, Unsupported },
        { Form::GNUAddrIndex, Bytes {}.uleb(All), std::nullopt, std::nullopt, Unsupported },
        { Form::GNUStrIndex, Bytes {}.uleb(0), std::nullopt, std::nullopt, Unsupported },
        { Form::GNUStrIndex, Bytes {}.uleb(All), std::nullopt, std::nullopt, Unsupported },
        { Form::GNURefAlt, Bytes {}.u32(0), std::nullopt, std::nullopt, Unsupported },
        { Form::GNURefAlt, Bytes {}.u32(All), std::nullopt, std::nullopt, Unsupported },
        { Form::GNUStrpAlt, Bytes {}.u32(0), std::nullopt, std::nullopt, Unsupported },
        { Form::GNUStrpAlt, Bytes {}.u32(All), std::nullopt, std::nullopt, Unsupported },
        { Form::LLVMAddrxOffset, Bytes {}.uleb(0).u32(0), std::nullopt, std::nullopt, Unsupported },
        { Form::LLVMAddrxOffset, Bytes {}.uleb(All).u32(All), std::nullopt, std::nullopt, Unsupported },
    });
    // No form that is known is left out. Indirect is how each of them is written the second time below.
    for (auto const number: std::views::iota(0U, 0x1'0000U))
        if (auto const form = Form { static_cast<uint16_t>(number) };
            detail::rowOf(form) != nullptr && form != Form::Indirect)
        {
            CAPTURE(number);
            CHECK(std::ranges::contains(rows, form, &Row::form));
        }

    auto const valueOf = [](auto const& result) {
        return result.has_value() ? std::optional { *result } : std::nullopt;
    };
    for (auto const isIndirect: { false, true })
        for (auto const& row: rows)
        {
            if (isIndirect && row.form == Form::ImplicitConst)
                continue;
            CAPTURE(isIndirect, std::to_underlying(row.form), row.asSigned, row.value.size());
            auto builder = SectionBuilder {};
            builder.abbreviation(1, Tag::CompileUnit, HasChildren::Yes);
            builder.abbreviation(2,
                                 Tag::Variable,
                                 HasChildren::No,
                                 { { .name = At::ConstValue,
                                     .form = isIndirect ? Form::Indirect : row.form,
                                     .implicit = row.implicit },
                                   { .name = At::ByteSize, .form = Form::Data1 } });
            builder.unit();
            builder.entry(1);
            auto values = Bytes {};
            if (isIndirect)
                values.uleb(std::to_underlying(row.form));
            auto const first = builder.entry(2, values.append(row.value).u8(42));
            auto const second = builder.entry(2, values);
            builder.endChildren();
            auto const info = open(builder);

            auto const entry = info.entryAt(first);
            REQUIRE(entry.has_value());
            // Read ...
            auto const attribute = entry->attribute(At::ConstValue);
            REQUIRE(attribute.has_value());
            REQUIRE(attribute->has_value());
            CHECK(valueOf((*attribute)->asUnsigned()) == row.asUnsigned);
            CHECK(valueOf((*attribute)->asSigned()) == row.asSigned);
            CHECK(kindsOf(**attribute).empty() == row.problem.has_value());
            if (row.problem.has_value())
            {
                auto const codes = std::array { codeOf((*attribute)->asString()),
                                                codeOf((*attribute)->asAddress()),
                                                codeOf((*attribute)->asReference()),
                                                codeOf((*attribute)->asOffset()) };
                CHECK(std::ranges::contains(codes, row.problem));
            }
            // ... and stepped over, on the way to another attribute and to another entry.
            auto const size = entry->attribute(At::ByteSize);
            REQUIRE(size.has_value());
            REQUIRE(size->has_value());
            CHECK((*size)->asUnsigned() == 42U);
            auto const sibling = entry->nextSibling();
            REQUIRE(sibling.has_value());
            REQUIRE(sibling->has_value());
            CHECK((*sibling)->offset() == second);
            CHECK(visitAll(info) == std::pair<std::size_t, std::size_t> { 3, 3 });
        }
}

TEST_CASE("DwarfAttributes.numbers", "[dwarf]")
{
    constexpr auto Least = std::numeric_limits<int64_t>::min();
    struct Row
    {
        Form form;
        Bytes value;
        std::optional<uint64_t> asUnsigned;
        std::optional<int64_t> asSigned;
    };
    auto const rows = std::to_array<Row>({
        { Form::Data1, Bytes {}.u8(0xff), 0xff, -1 },
        { Form::Data1, Bytes {}.u8(0x7f), 0x7f, 0x7f },
        { Form::Data2, Bytes {}.u16(0x8000), 0x8000, -0x8000 },
        { Form::Data4, Bytes {}.u32(0xffff'fffe), 0xffff'fffe, -2 },
        { Form::Data8, Bytes {}.u64(0x8000'0000'0000'0000), 0x8000'0000'0000'0000, Least },
        { Form::Sdata, Bytes {}.sleb(-5), std::nullopt, -5 },
        { Form::Sdata, Bytes {}.sleb(-1), std::nullopt, -1 },
        { Form::Sdata, Bytes {}.sleb(0), 0, 0 },
        { Form::Sdata, Bytes {}.sleb(500), 500, 500 },
        { Form::Udata, Bytes {}.uleb(0x7fff'ffff'ffff'ffff), 0x7fff'ffff'ffff'ffff, 0x7fff'ffff'ffff'ffff },
        { Form::Udata, Bytes {}.uleb(0x8000'0000'0000'0000), 0x8000'0000'0000'0000, std::nullopt },
    });
    for (auto const& row: rows)
    {
        CAPTURE(std::to_underlying(row.form), row.asSigned);
        auto builder = withValue(row.form, row.value);
        auto const info = open(builder);
        auto const attribute = rootAttribute(info, At::Name);
        CHECK(attribute.asUnsigned()
                  .transform([](auto value) { return std::optional { value }; })
                  .value_or(std::nullopt)
              == row.asUnsigned);
        CHECK(attribute.asSigned()
                  .transform([](auto value) { return std::optional { value }; })
                  .value_or(std::nullopt)
              == row.asSigned);
    }

    auto builder = SectionBuilder {};
    builder.abbreviation(1,
                         Tag::Variable,
                         HasChildren::No,
                         { { .name = At::DeclLine, .form = Form::ImplicitConst, .implicit = 1000 },
                           { .name = At::DeclFile, .form = Form::ImplicitConst, .implicit = -3 } });
    builder.unit();
    builder.entry(1);
    auto const info = open(builder);
    CHECK(rootAttribute(info, At::DeclLine).asUnsigned() == 1000U);
    CHECK(rootAttribute(info, At::DeclFile).asSigned() == -3);
    CHECK(rootAttribute(info, At::DeclFile).asUnsigned() == failed(ErrorCode::BadForm, SectionId::Info, 13));
}

TEST_CASE("DwarfAttributes.flags", "[dwarf]")
{
    // Every number but 0 sets a flag.
    for (auto const& [byte, state]: { std::pair { 0, FlagState::Clear },
                                      std::pair { 1, FlagState::Set },
                                      std::pair { 2, FlagState::Set },
                                      std::pair { 0xff, FlagState::Set } })
    {
        CAPTURE(byte);
        auto builder = withValue(Form::Flag, Bytes {}.u8(static_cast<uint8_t>(byte)));
        auto const info = open(builder);
        CHECK(rootAttribute(info, At::Name).asFlag() == state);
    }
}

TEST_CASE("DwarfAttributes.blocksAndExpressions", "[dwarf]")
{
    auto const bytesOf = [](Form form, Bytes const& value) {
        auto builder = withValue(form, value);
        auto const info = open(builder);
        auto const attribute = rootAttribute(info, At::Name);
        auto const bytes = form == Form::Exprloc ? attribute.asExpression() : attribute.asBytes();
        return bytes.transform(numbersOf);
    };
    CHECK(bytesOf(Form::Block1, Bytes {}.u8(3).raw({ 7, 8, 9 })) == std::vector { 7, 8, 9 });
    CHECK(bytesOf(Form::Block, Bytes {}.uleb(1).raw({ 7 })) == std::vector { 7 });
    CHECK(bytesOf(Form::Block, Bytes {}.uleb(0)) == std::vector<int> {});
    CHECK(bytesOf(Form::Exprloc, Bytes {}.uleb(2).raw({ 0x91, 0x10 })) == std::vector { 0x91, 0x10 });
    auto sixteen = std::vector<int> { 1 };
    sixteen.resize(16);
    CHECK(bytesOf(Form::Data16, Bytes {}.u64(1).u64(0)) == sixteen);
}

TEST_CASE("DwarfAttributes.valuesPastTheUnit", "[dwarf]")
{
    // The unit behind the damaged one holds enough bytes for every length that is small.
    for (auto const& [form, value]: std::to_array<std::pair<Form, Bytes>>({
             { Form::Data4, Bytes {}.u16(0) },
             { Form::Addr, Bytes {}.u16(0) },
             { Form::String, Bytes {}.raw({ 'a', 'b' }) },
             { Form::Udata, Bytes {}.u8(0x80) },
             { Form::Block1, Bytes {}.u8(4).u8(0) },
             { Form::Block2, Bytes {}.u8(4) },
             { Form::Block4, Bytes {}.u32(0xffff'ffff) },
             { Form::Block, Bytes {}.uleb(std::numeric_limits<uint64_t>::max()) },
             { Form::Exprloc, Bytes {}.uleb(std::numeric_limits<uint64_t>::max() - 12) },
             { Form::LLVMAddrxOffset, Bytes {}.uleb(1).u16(0) },
             { Form::Indirect, Bytes {}.u8(0x80) },
             { Form::Indirect, Bytes {}.uleb(std::to_underlying(Form::Data4)).u16(0) },
         }))
    {
        CAPTURE(std::to_underlying(form));
        auto builder = withValue(form, value);
        builder.unit({ .abbreviations = 0 });
        builder.entry(1, Bytes {}.u64(0).u64(0).u64(0));
        auto const info = open(builder);
        auto const root = info.units()[0].root();
        REQUIRE(root.has_value());
        CHECK(codeOf(root->attribute(At::Name)) == ErrorCode::Truncated);
        CHECK(codeOf(root->next()) == ErrorCode::Truncated);
        // The cursor stays where it is.
        auto cursor = root->attributes();
        auto const before = cursor.offset();
        CHECK_FALSE(cursor.next().has_value());
        CHECK_FALSE(cursor.next().has_value());
        CHECK(cursor.offset() == before);
    }
}

TEST_CASE("DwarfAttributes.unknownFormsEndTheEntry", "[dwarf]")
{
    auto builder = SectionBuilder {};
    builder.abbreviation(1,
                         Tag::CompileUnit,
                         HasChildren::Yes,
                         { { .name = At::ByteSize, .form = Form::Data1 },
                           { .name = At::Name, .form = Form { 0x7f } },
                           { .name = At::Language, .form = Form::Data1 } });
    builder.unit();
    auto const root = builder.entry(1, Bytes {}.u8(4).u8(5).u8(6));
    builder.unit();
    builder.entry(1, Bytes {}.u8(7).u8(5).u8(6));
    auto const info = open(builder);
    auto const problem = Error { .code = ErrorCode::BadForm, .section = SectionId::Info, .offset = root + 2 };
    auto const entry = info.units()[0].root();
    REQUIRE(entry.has_value());
    // What stands before it is read.
    CHECK(rootAttribute(info, At::ByteSize).asUnsigned() == 4U);
    CHECK(errorOf(entry->attribute(At::Name)) == problem);
    CHECK(errorOf(entry->attribute(At::Language)) == problem);
    CHECK(errorOf(entry->firstChild()) == problem);
    CHECK(errorOf(entry->next()) == problem);
    CHECK(rootAttribute(info, At::ByteSize, 1).asUnsigned() == 7U);
}

TEST_CASE("DwarfAttributes.indirectFormsThatCannotBe", "[dwarf]")
{
    for (auto const form: { uint64_t { 0x16 },
                            uint64_t { 0x21 },
                            uint64_t { 0 },
                            uint64_t { 0x7f },
                            uint64_t { 0x1'0008 },
                            std::numeric_limits<uint64_t>::max() })
    {
        CAPTURE(form);
        auto builder = withValue(Form::Indirect, Bytes {}.uleb(form).uleb(0x0b).u8(1));
        auto const info = open(builder);
        CHECK(codeOf(info.units()[0].root()->attribute(At::Name)) == ErrorCode::BadForm);
    }
}

TEST_CASE("DwarfAttributes.references", "[dwarf]")
{
    auto const targetOf = [](Form form, Bytes const& value) {
        auto builder = SectionBuilder {};
        builder.abbreviation(1, Tag::CompileUnit, HasChildren::Yes);
        builder.abbreviation(2, Tag::Variable, HasChildren::No, { { .name = At::Type, .form = form } });
        builder.unit();
        builder.entry(1); // At 12.
        builder.endChildren();
        builder.unit(); // At 14, its entries at 26, 27, and their end.
        builder.entry(1);
        builder.entry(2, value);
        builder.endChildren();
        auto const info = open(builder);
        auto const attribute = info.entryAt(27)->attribute(At::Type);
        REQUIRE(attribute.has_value());
        REQUIRE(attribute->has_value());
        return (*attribute)->asReference().transform(&Entry::offset);
    };
    auto const bad = failed(ErrorCode::BadOffset, SectionId::Info, 28);
    CHECK(targetOf(Form::Ref4, Bytes {}.u32(12)) == 26U);
    CHECK(targetOf(Form::Ref1, Bytes {}.u8(13)) == 27U);
    // Out of the unit, though entries lie there; and sums that would wrap back into it.
    CHECK(targetOf(Form::Ref4, Bytes {}.u32(100)) == bad);
    CHECK(targetOf(Form::Ref4, Bytes {}.u32(0xffff'fffe)) == bad);
    CHECK(targetOf(Form::Ref8, Bytes {}.u64(~uint64_t { 0 } - 1)) == bad);
    CHECK(targetOf(Form::RefUdata, Bytes {}.uleb(0x1'0000'000c)) == bad);
    // The header, and the end of the children.
    CHECK(targetOf(Form::Ref4, Bytes {}.u32(0)) == failed(ErrorCode::BadOffset, SectionId::Info, 14));
    CHECK(targetOf(Form::Ref4, Bytes {}.u32(18)) == failed(ErrorCode::BadOffset, SectionId::Info, 32));
    // Into another unit is what this one form may do.
    CHECK(targetOf(Form::RefAddr, Bytes {}.u32(12)) == 12U);
    CHECK(targetOf(Form::RefAddr, Bytes {}.u32(26)) == 26U);
    CHECK(targetOf(Form::RefAddr, Bytes {}.u32(500)) == failed(ErrorCode::BadOffset, SectionId::Info, 500));
}

TEST_CASE("DwarfAttributes.addressesOfEightBytes", "[dwarf]")
{
    auto builder = SectionBuilder {};
    auto const base = builder.addresses(8, { 1, 0x1234'5678'9abc'def0 });
    builder.abbreviation(1,
                         Tag::CompileUnit,
                         HasChildren::Yes,
                         { { .name = At::LowPc, .form = Form::Addr },
                           { .name = At::EntryPc, .form = Form::Addrx1 },
                           { .name = At::AddrBase, .form = Form::SecOffset } });
    builder.abbreviation(2, Tag::Subprogram, HasChildren::No);
    builder.unit({ .addressSize = 8 });
    builder.entry(1, Bytes {}.u64(0xffff'ffff'ffff'fffe).u8(1).u32(base));
    builder.entry(2);
    builder.endChildren();
    auto const info = open(builder);
    CHECK(rootAttribute(info, At::LowPc).asAddress() == 0xffff'ffff'ffff'fffe);
    CHECK(rootAttribute(info, At::EntryPc).asAddress() == 0x1234'5678'9abc'def0);
    CHECK(visitAll(info) == std::pair<std::size_t, std::size_t> { 2, 2 });
}

TEST_CASE("DwarfStrings.placesPastTheirSection", "[dwarf]")
{
    auto const stringOf = [](Form form, uint32_t offset, Bytes const& strings, Limits const& limits = {}) {
        auto builder = withValue(form, Bytes {}.u32(offset));
        builder.section(SectionId::Str) = strings;
        builder.section(SectionId::LineStr) = strings;
        auto const info = open(builder, limits);
        return rootAttribute(info, At::Name).asString().transform([](auto view) {
            return std::string { view };
        });
    };
    auto const strings = Bytes {}.string("abc").raw({ 'd' });
    for (auto const& [form, section]:
         { std::pair { Form::Strp, SectionId::Str }, std::pair { Form::LineStrp, SectionId::LineStr } })
    {
        CHECK(stringOf(form, 0, strings) == "abc");
        CHECK(stringOf(form, 1, strings) == "bc");
        CHECK(stringOf(form, 3, strings) == "");
        CHECK(stringOf(form, 4, strings) == failed(ErrorCode::Truncated, section, 4));
        CHECK(stringOf(form, 5, strings) == failed(ErrorCode::BadOffset, section, 5));
        CHECK(stringOf(form, 0xffff'ffff, strings) == failed(ErrorCode::BadOffset, section, 0xffff'ffff));
        CHECK(stringOf(form, 0, {}) == failed(ErrorCode::NoSection, section, 0));
        CHECK(stringOf(form, 0, strings, { .stringLength = 3 }) == "abc");
        CHECK(stringOf(form, 0, strings, { .stringLength = 2 })
              == failed(ErrorCode::LimitReached, section, 0));
    }
}

TEST_CASE("DwarfIndexes.baseBehindTheirFirstUse", "[dwarf]")
{
    // As Clang writes it: the producer and the name by number, then where the numbers count from. The first
    // table is another unit's.
    auto builder = SectionBuilder {};
    auto const text = builder.string("other");
    auto const producer = builder.string("clang");
    auto const name = builder.string("a.cpp");
    builder.stringOffsets({ text, text, text });
    auto const base = builder.stringOffsets({ producer, name });
    builder.abbreviation(1,
                         Tag::CompileUnit,
                         HasChildren::No,
                         { { .name = At::Producer, .form = Form::Strx1 },
                           { .name = At::Name, .form = Form::Strx1 },
                           { .name = At::LinkageName, .form = Form::Strx1 },
                           { .name = At::StrOffsetsBase, .form = Form::SecOffset } });
    builder.unit();
    builder.entry(1, Bytes {}.u8(0).u8(1).u8(2).u32(base));
    auto const info = open(builder);
    CHECK(rootAttribute(info, At::Producer).asString() == "clang");
    CHECK(rootAttribute(info, At::Name).asString() == "a.cpp");
    // The root is read for its bases once, whatever is looked up after that.
    auto const counted = info.counters()[SectionId::Info];
    CHECK(info.units()[0].stringAt(0) == "clang");
    CHECK(info.units()[0].stringAt(1) == "a.cpp");
    CHECK(info.counters()[SectionId::Info] == counted);
    // Past the unit's own table.
    CHECK(rootAttribute(info, At::LinkageName).asString()
          == failed(ErrorCode::BadOffset, SectionId::StrOffsets, base));
    CHECK(info.units()[0].stringAt(std::numeric_limits<uint64_t>::max())
          == failed(ErrorCode::BadOffset, SectionId::StrOffsets, base));
    CHECK(info.units()[0].stringAt(uint64_t { 1 } << 62U)
          == failed(ErrorCode::BadOffset, SectionId::StrOffsets, base));
}

TEST_CASE("DwarfIndexes.withoutABase", "[dwarf]")
{
    auto builder = withValue(Form::Strx1, Bytes {}.u8(0), { .version = 4 });
    auto const bare = open(builder);
    CHECK(bare.units()[0].stringAt(0) == failed(ErrorCode::NoSection, SectionId::StrOffsets, 0));
    builder.stringOffsets({ 0 });
    builder.string("x");
    auto const info = open(builder);
    CHECK(rootAttribute(info, At::Name).asString() == failed(ErrorCode::BadOffset, SectionId::StrOffsets, 0));

    // A root that cannot be read has none either, nor has one whose base is no offset.
    auto damaged = SectionBuilder {};
    damaged.stringOffsets({ 0 });
    damaged.abbreviation(
        1, Tag::CompileUnit, HasChildren::No, { { .name = At::StrOffsetsBase, .form = Form::Data4 } });
    damaged.unit();
    damaged.entry(9);
    damaged.unit();
    damaged.entry(1, Bytes {}.u32(8));
    auto const other = open(damaged);
    CHECK(codeOf(other.units()[0].stringAt(0)) == ErrorCode::BadOffset);
    CHECK(codeOf(other.units()[1].stringAt(0)) == ErrorCode::BadOffset);
}

TEST_CASE("DwarfIndexes.headersThatLie", "[dwarf]")
{
    struct Row
    {
        std::string_view what;
        SectionId section;
        Bytes table;
        uint32_t base;
        std::optional<uint64_t> element; // Number 0, for a unit with addresses of 4 bytes.
    };
    auto const list = [](uint32_t length, uint32_t count, uint32_t offset) {
        return Bytes {}.u32(length).u16(5).u8(4).u8(0).u32(count).u32(offset).u32(0);
    };
    auto const rows = std::to_array<Row>({
        { "good addresses", SectionId::Addr, Bytes {}.u32(8).u16(5).u8(4).u8(0).u32(77), 8, 77 },
        { "no whole address", SectionId::Addr, Bytes {}.u32(7).u16(5).u8(4).u8(0).u32(77), 8, {} },
        { "past the section", SectionId::Addr, Bytes {}.u32(9).u16(5).u8(4).u8(0).u32(77), 8, {} },
        { "an odd length", SectionId::Addr, Bytes {}.u32(0xffff'fff0).u16(5).u8(4).u8(0).u32(77), 8, {} },
        { "a long length", SectionId::Addr, Bytes {}.u32(0xffff'ffff).u64(8).u64(0), 8, {} },
        { "another version", SectionId::Addr, Bytes {}.u32(8).u16(4).u8(4).u8(0).u32(77), 8, {} },
        { "another address size", SectionId::Addr, Bytes {}.u32(8).u16(5).u8(8).u8(0).u32(77), 8, {} },
        { "segments", SectionId::Addr, Bytes {}.u32(8).u16(5).u8(4).u8(1).u32(77), 8, {} },
        { "a base in the header", SectionId::Addr, Bytes {}.u32(8).u16(5).u8(4).u8(0).u32(77), 7, {} },
        { "a base past the section", SectionId::Addr, Bytes {}.u32(8).u16(5).u8(4).u8(0).u32(77), 900, {} },
        { "a header cut short", SectionId::StrOffsets, Bytes {}.u32(3).u16(5).u32(0), 8, {} },
        { "a good list", SectionId::RngLists, list(16, 1, 4), 12, 16 },
        { "more lists than bytes", SectionId::RngLists, list(16, 3, 4), 12, {} },
        { "no number of lists", SectionId::RngLists, list(7, 1, 4), 12, {} },
        { "a list past the section", SectionId::RngLists, list(16, 1, 8), 12, {} },
        { "a list far past the section", SectionId::LocLists, list(16, 1, 0xffff'ffff), 12, {} },
        { "a good location list", SectionId::LocLists, list(16, 1, 7), 12, 19 },
    });
    for (auto const& row: rows)
    {
        CAPTURE(row.what);
        auto builder = SectionBuilder {};
        builder.section(row.section) = row.table;
        builder.abbreviation(1,
                             Tag::CompileUnit,
                             HasChildren::No,
                             { { .name = At::StrOffsetsBase, .form = Form::SecOffset },
                               { .name = At::AddrBase, .form = Form::SecOffset },
                               { .name = At::RnglistsBase, .form = Form::SecOffset },
                               { .name = At::LoclistsBase, .form = Form::SecOffset } });
        builder.unit();
        builder.entry(1, Bytes {}.u32(row.base).u32(row.base).u32(row.base).u32(row.base));
        auto const info = open(builder);
        auto const& unit = info.units()[0];
        auto const element = [&] {
            switch (row.section)
            {
                case SectionId::Addr: return unit.addressAt(0);
                case SectionId::RngLists: return unit.rangeListAt(0);
                case SectionId::LocLists: return unit.locationListAt(0);
                // uint64_t, not size_t: they differ on libc++ (unsigned long long against unsigned long).
                default:
                    return unit.stringAt(0).transform(
                        [](std::string_view text) -> uint64_t { return text.size(); });
            }
        }();
        if (row.element.has_value())
            CHECK(element == *row.element);
        else
            CHECK(codeOf(element) == ErrorCode::BadOffset);
    }
}

TEST_CASE("DwarfUnits.readersOfOtherSections", "[dwarf]")
{
    auto builder = SectionBuilder {};
    declareCommon(builder);
    builder.section(SectionId::Line).u32(0x1234'5678);
    builder.unit();
    auto const info = open(builder);
    auto const& unit = info.units()[0];
    auto reader = unit.reader(SectionId::Line, 2);
    REQUIRE(reader.has_value());
    CHECK(reader->readU16() == 0x1234);
    CHECK(info.counters()[SectionId::Line] == 2);
    CHECK(unit.reader(SectionId::Line, 4).transform(&ByteReader::atEnd) == true);
    CHECK(codeOf(unit.reader(SectionId::Line, 5)) == ErrorCode::BadOffset);
    CHECK(codeOf(unit.reader(SectionId::Loc, 0)) == ErrorCode::NoSection);

    // A field of a line table's header is read as an attribute is.
    auto fields = unit.reader(SectionId::Line, 0);
    REQUIRE(fields.has_value());
    auto const field = Attribute::read(unit, *fields, At::Null, Form::Data2);
    REQUIRE(field.has_value());
    CHECK(field->asUnsigned() == 0x5678U);
    CHECK(fields->offset() == 2);
}

TEST_CASE("DwarfHostile.noDamageBreaksTheReader", "[dwarf]")
{
    // A module that has something of everything, then thousands of copies with a few bytes changed. The
    // sanitizers watch; what is asserted is that every walk ends within what the section can hold.
    auto builder = SectionBuilder {};
    auto const text = builder.string("text");
    builder.string("line", SectionId::LineStr);
    auto const strings = builder.stringOffsets({ text, text + 1 });
    auto const addresses = builder.addresses(4, { 1, 2 });
    auto const ranges = builder.lists(SectionId::RngLists, 4, { 4 }, Bytes {}.u8(0));
    builder.abbreviation(1,
                         Tag::CompileUnit,
                         HasChildren::Yes,
                         { { .name = At::Name, .form = Form::Strx1 },
                           { .name = At::StrOffsetsBase, .form = Form::SecOffset },
                           { .name = At::AddrBase, .form = Form::SecOffset },
                           { .name = At::RnglistsBase, .form = Form::SecOffset },
                           { .name = At::Ranges, .form = Form::Rnglistx } });
    builder.abbreviation(2,
                         Tag::Subprogram,
                         HasChildren::Yes,
                         { { .name = At::LowPc, .form = Form::Addrx },
                           { .name = At::Name, .form = Form::String },
                           { .name = At::FrameBase, .form = Form::Exprloc },
                           { .name = At::Specification, .form = Form::RefAddr } });
    builder.abbreviation(3,
                         Tag::Variable,
                         HasChildren::No,
                         { { .name = At::Name, .form = Form::Strp },
                           { .name = At::DeclLine, .form = Form::ImplicitConst, .implicit = 7 },
                           { .name = At::ConstValue, .form = Form::Indirect },
                           { .name = At::Type, .form = Form::Ref4 } });
    for (auto const version: { uint16_t { 5 }, uint16_t { 4 }, uint16_t { 5 } })
    {
        builder.unit({ .version = version });
        builder.entry(1, Bytes {}.u8(1).u32(strings).u32(addresses).u32(ranges).uleb(0));
        for ([[maybe_unused]] auto const function: std::views::iota(0, 3))
        {
            builder.entry(2, Bytes {}.uleb(1).string("f").uleb(2).raw({ 0x91, 0 }).u32(12));
            builder.entry(3, Bytes {}.u32(text).uleb(0x0b).u8(1).u32(12));
            builder.endChildren();
        }
        builder.endChildren();
    }
    auto const good = builder.sections();
    REQUIRE(DebugInfo::of(good).transform(visitAll) == std::pair<std::size_t, std::size_t> { 21, 21 });

    auto random = SplitMix { 17 };
    auto const below = [&random](std::size_t bound) {
        return static_cast<std::size_t>(random.next() % bound);
    };
    constexpr auto Damaged = std::array { SectionId::Info,     SectionId::Info,       SectionId::Info,
                                          SectionId::Abbrev,   SectionId::Abbrev,     SectionId::Addr,
                                          SectionId::RngLists, SectionId::StrOffsets, SectionId::Str };
    constexpr auto Telling = std::array { 0x00, 0x01, 0x16, 0x21, 0x7f, 0x80, 0xff };
    for (auto const round: std::views::iota(0, 4000))
    {
        auto copies = std::array<std::vector<std::byte>, SectionCount> {};
        auto sections = Sections {};
        for (auto const& row: SectionTable)
        {
            auto& copy = copies[std::to_underlying(row.section)];
            copy.assign(good[row.section].begin(), good[row.section].end());
        }
        for ([[maybe_unused]] auto const change: std::views::iota(std::size_t { 0 }, 1 + below(4)))
        {
            auto& copy = copies[std::to_underlying(Damaged[below(Damaged.size())])];
            if (copy.empty())
                continue;
            auto const place = below(copy.size());
            if (below(20) == 0)
                copy.resize(place);
            else
                copy[place] = static_cast<std::byte>(below(2) == 0 ? static_cast<int>(below(256))
                                                                   : Telling[below(Telling.size())]);
        }
        for (auto const& row: SectionTable)
            sections[row.section] = copies[std::to_underlying(row.section)];
        auto const info = DebugInfo::of(sections);
        if (!info.has_value())
            continue;
        auto const [byNext, byTree] = visitAll(*info);
        if (byNext > sections[SectionId::Info].size() || byTree != byNext)
            FAIL("round " << round << ": " << byNext << " and " << byTree << " entries");
    }
}
