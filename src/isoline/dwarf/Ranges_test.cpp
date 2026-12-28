// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include <isoline/dwarf/Attribute.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Limits.hpp>
#include <isoline/dwarf/Ranges.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/dwarf/Unit.hpp>
#include <isoline/dwarf/testing/SectionBuilder.hpp>

using namespace isoline::dwarf;
using isoline::dwarf::testing::Bytes;
using isoline::dwarf::testing::SectionBuilder;

namespace
{

using Ranges = std::vector<AddressRange>;

/// The dead address a linker writes, and the one it writes where the first means something else.
constexpr auto Dead = uint64_t { 0xffff'ffff };
constexpr auto DeadInList = uint64_t { 0xffff'fffe };

/// A unit whose root has a low address and one more attribute.
struct UnitUnderTest
{
    uint16_t version = 5;
    uint8_t addressSize = 4;
    uint64_t low = 0;          ///< DW_AT_low_pc of the root.
    At attribute = At::Ranges; ///< The attribute.
    Form form = Form::SecOffset;
    Bytes value = Bytes {}.u32(0);
};

/// Opens @p unit with the other sections of @p builder and gives its root to @p check.
void withRoot(SectionBuilder& builder,
              UnitUnderTest const& unit,
              std::function<void(Entry const&)> const& check,
              Limits const& limits = {})
{
    builder.abbreviation(1,
                         Tag::CompileUnit,
                         HasChildren::No,
                         { { .name = At::LowPc, .form = Form::Addr },
                           { .name = unit.attribute, .form = unit.form },
                           { .name = At::AddrBase, .form = Form::SecOffset } });
    builder.unit({ .version = unit.version, .addressSize = unit.addressSize });
    builder.entry(1, Bytes {}.word(unit.low, unit.addressSize).append(unit.value).u32(8));
    auto const info = DebugInfo::of(builder.sections(), limits);
    REQUIRE(info.has_value());
    auto const root = info->units().front().root();
    REQUIRE(root.has_value());
    check(*root);
}

/// The ranges of a unit with the range list @p list, or the error's code.
[[nodiscard]] std::expected<Ranges, ErrorCode> rangesIn(Bytes const& list,
                                                        UnitUnderTest const& unit = {},
                                                        Limits const& limits = {})
{
    auto builder = SectionBuilder {};
    builder.section(unit.version == 5 ? SectionId::RngLists : SectionId::Ranges).append(list);
    static_cast<void>(builder.addresses(unit.addressSize, { 0x1000, 0x1010, Dead, 0x2000 }));
    auto result = std::expected<Ranges, ErrorCode> {};
    withRoot(
        builder,
        unit,
        [&result](Entry const& root) {
            result = rangesOf(root).transform_error([](Error const& error) { return error.code; });
        },
        limits);
    return result;
}

/// The first byte of the expression that a location list gives at @p pc: 0 for none.
[[nodiscard]] std::expected<int, ErrorCode> markAt(Bytes const& list, uint64_t pc, UnitUnderTest unit = {})
{
    unit.attribute = At::Location;
    auto builder = SectionBuilder {};
    builder.section(unit.version == 5 ? SectionId::LocLists : SectionId::Loc).append(list);
    static_cast<void>(builder.addresses(unit.addressSize, { 0x1000, 0x1010, Dead, 0x2000 }));
    auto result = std::expected<int, ErrorCode> {};
    withRoot(builder, unit, [&](Entry const& root) {
        auto const attribute = root.attribute(At::Location);
        REQUIRE(attribute.has_value());
        REQUIRE(attribute->has_value());
        result = expressionAt(**attribute, pc)
                     .transform([](auto const& found) {
                         return found.has_value() ? std::to_integer<int>(found->front()) : 0;
                     })
                     .transform_error([](Error const& error) { return error.code; });
    });
    return result;
}

/// The code that the entry of a location list which holds at @p pc is for.
[[nodiscard]] std::optional<AddressRange> codeAt(Bytes const& list, uint64_t pc, UnitUnderTest unit = {})
{
    unit.attribute = At::Location;
    auto builder = SectionBuilder {};
    builder.section(unit.version == 5 ? SectionId::LocLists : SectionId::Loc).append(list);
    static_cast<void>(builder.addresses(unit.addressSize, { 0x1000, 0x1010, Dead, 0x2000 }));
    auto result = std::optional<AddressRange> {};
    withRoot(builder, unit, [&](Entry const& root) {
        auto const found = locationAt(*root.attribute(At::Location).value(), pc);
        REQUIRE(found.has_value());
        REQUIRE(found->has_value());
        result = (*found)->range;
    });
    return result;
}

/// The entry of a version 4 location list, whose expression is the byte @p mark.
[[nodiscard]] Bytes location4(uint64_t begin, uint64_t end, uint8_t mark)
{
    return Bytes {}.u32(begin).u32(end).u16(1).u8(mark);
}

/// A unit of version 4 whose root names a list.
[[nodiscard]] UnitUnderTest version4()
{
    return UnitUnderTest { .version = 4 };
}

} // namespace

TEST_CASE("DwarfRanges.highPcIsAnAddressOrALength", "[dwarf]")
{
    struct Row
    {
        Form form;
        Bytes high;
        uint64_t low;
        Ranges expected;
    };
    auto const rows = std::vector<Row> {
        { Form::Addr, Bytes {}.u32(0x140), 0x100, { { 0x100, 0x140 } } },
        { Form::Data4, Bytes {}.u32(0x40), 0x100, { { 0x100, 0x140 } } },
        { Form::Udata, Bytes {}.uleb(0x40), 0x100, { { 0x100, 0x140 } } },
        { Form::Addrx, Bytes {}.uleb(1), 0x1000, { { 0x1000, 0x1010 } } },
        // Nothing, an end before the start, a dropped function, and one of them that would wrap.
        { Form::Data4, Bytes {}.u32(0), 0x100, {} },
        { Form::Addr, Bytes {}.u32(0x80), 0x100, {} },
        { Form::Data4, Bytes {}.u32(0x40), Dead, {} },
        { Form::Data4, Bytes {}.u32(0x40), DeadInList, {} },
        { Form::Data4, Bytes {}.u32(0xffff'ffff), 0x100, {} },
        // The last address is one.
        { Form::Data4, Bytes {}.u32(0x10), 0xffff'fff0, { { 0xffff'fff0, 0x1'0000'0000 } } },
    };
    for (auto const& row: rows)
    {
        INFO("low " << row.low << ", form " << static_cast<int>(row.form));
        auto const unit =
            UnitUnderTest { .low = row.low, .attribute = At::HighPc, .form = row.form, .value = row.high };
        CHECK(rangesIn({}, unit) == row.expected);
    }
}

TEST_CASE("DwarfRanges.lengthsOf8ByteAddressesNeverWrap", "[dwarf]")
{
    auto const of = [](uint64_t low, uint64_t length) {
        return rangesIn({},
                        UnitUnderTest { .addressSize = 8,
                                        .low = low,
                                        .attribute = At::HighPc,
                                        .form = Form::Udata,
                                        .value = Bytes {}.uleb(length) });
    };
    CHECK(of(0x100, 0x40) == Ranges { { 0x100, 0x140 } });
    CHECK(of(0x100, ~uint64_t { 0 }).value().empty());
    CHECK(of(~uint64_t { 0 }, 1).value().empty());
    // A dead address of 4 bytes is a live one here.
    CHECK(of(Dead, 1) == Ranges { { Dead, Dead + 1 } });
}

TEST_CASE("DwarfRanges.entryWithoutCodeHasNone", "[dwarf]")
{
    // A low address alone.
    CHECK(rangesIn({},
                   UnitUnderTest {
                       .low = 0x100, .attribute = At::Name, .form = Form::Udata, .value = Bytes {}.uleb(0) })
              .value()
              .empty());
}

TEST_CASE("DwarfRanges.version4ListCountsFromItsBase", "[dwarf]")
{
    auto unit = version4();
    unit.low = 0x1000;
    // Unsorted and overlapping, as they are written.
    CHECK(rangesIn(Bytes {}.u32(0x20).u32(0x30).u32(0x10).u32(0x28).u32(0).u32(0), unit)
          == Ranges { { 0x1020, 0x1030 }, { 0x1010, 0x1028 } });
    // Another base, then a dead one with offsets that look alive, then a live one.
    CHECK(rangesIn(Bytes {}
                       .u32(Dead)
                       .u32(0x2000)
                       .u32(1)
                       .u32(2)
                       .u32(Dead)
                       .u32(DeadInList)
                       .u32(3)
                       .u32(0x63)
                       .u32(Dead)
                       .u32(0x3000)
                       .u32(4)
                       .u32(5)
                       .u32(0)
                       .u32(0),
                   unit)
          == Ranges { { 0x2001, 0x2002 }, { 0x3004, 0x3005 } });
    // A dead start, an empty range, and one that ends beyond the address space.
    CHECK(rangesIn(Bytes {}
                       .u32(DeadInList)
                       .u32(DeadInList + 1)
                       .u32(7)
                       .u32(7)
                       .u32(0x100)
                       .u32(0xffff'f800)
                       .u32(0)
                       .u32(0),
                   unit)
              .value()
              .empty());
    // A unit that was dropped.
    unit.low = Dead;
    CHECK(rangesIn(Bytes {}.u32(3).u32(0x63).u32(0).u32(0), unit).value().empty());
}

TEST_CASE("DwarfRanges.version4EntryThatEndsAt0IsNotTheEnd", "[dwarf]")
{
    CHECK(rangesIn(Bytes {}.u32(5).u32(0).u32(1).u32(2).u32(0).u32(0), version4()) == Ranges { { 1, 2 } });
}

TEST_CASE("DwarfRanges.listsOf8ByteAddresses", "[dwarf]")
{
    constexpr auto Last = ~uint64_t { 0 };
    // What is dead for 4 bytes, and what chooses a base there, are plain addresses here.
    auto const list4 = Bytes {}
                           .u64(Dead)
                           .u64(Dead + 0x10)
                           .u64(Last)
                           .u64(0x1'0000'0000)
                           .u64(1)
                           .u64(2)
                           .u64(Last - 1)
                           .u64(Last)
                           .u64(Last)
                           .u64(Last - 1)
                           .u64(3)
                           .u64(4)
                           .u64(0)
                           .u64(0);
    CHECK(rangesIn(list4, UnitUnderTest { .version = 4, .addressSize = 8, .low = 0x1000 })
          == Ranges { { 0x1000 + Dead, 0x1010 + Dead }, { 0x1'0000'0001, 0x1'0000'0002 } });
    auto const list5 = Bytes {}
                           .u8(5) // base_address
                           .u64(0x2'0000'0000)
                           .u8(4) // offset_pair
                           .uleb(1)
                           .uleb(2)
                           .u8(6) // start_end
                           .u64(Dead)
                           .u64(Dead + 1)
                           .u8(7) // start_length
                           .u64(Last - 1)
                           .uleb(1)
                           .u8(3) // startx_length
                           .uleb(3)
                           .uleb(4)
                           .u8(0);
    CHECK(rangesIn(list5, UnitUnderTest { .addressSize = 8 })
          == Ranges { { 0x2'0000'0001, 0x2'0000'0002 }, { Dead, Dead + 1 }, { 0x2000, 0x2004 } });
    // Location lists choose their base alike.
    auto const locations = Bytes {}
                               .u64(Dead)
                               .u64(Dead + 1)
                               .u16(1)
                               .u8(1)
                               .u64(Last)
                               .u64(0x1'0000'0000)
                               .u64(5)
                               .u64(6)
                               .u16(1)
                               .u8(2)
                               .u64(0)
                               .u64(0);
    auto const unit = UnitUnderTest { .version = 4, .addressSize = 8 };
    CHECK(markAt(locations, Dead, unit) == 1);
    CHECK(markAt(locations, 0x1'0000'0005, unit) == 2);
}

TEST_CASE("DwarfRanges.unitsOfBothVersionsInOneModule", "[dwarf]")
{
    // A program with libraries of another age: each unit's lists are in the sections of its version.
    auto builder = SectionBuilder {};
    builder.abbreviation(1,
                         Tag::CompileUnit,
                         HasChildren::No,
                         { { .name = At::Ranges, .form = Form::SecOffset },
                           { .name = At::Location, .form = Form::SecOffset } });
    for (auto const version: { uint16_t { 4 }, uint16_t { 5 } })
    {
        builder.unit({ .version = version, .abbreviations = 0 });
        builder.entry(1, Bytes {}.u32(0).u32(0));
    }
    builder.section(SectionId::Ranges).u32(0x104).u32(0x105).u32(0).u32(0);
    builder.section(SectionId::RngLists).u8(4).uleb(0x205).uleb(0x206).u8(0);
    builder.section(SectionId::Loc).append(location4(0x104, 0x105, 4)).u32(0).u32(0);
    builder.section(SectionId::LocLists).u8(4).uleb(0x205).uleb(0x206).uleb(1).u8(5).u8(0);
    auto const info = DebugInfo::of(builder.sections());
    REQUIRE(info.has_value());
    auto const check = [&](Unit const& unit, AddressRange const& range, uint8_t mark) {
        auto const root = unit.root();
        REQUIRE(root.has_value());
        CHECK(rangesOf(*root) == Ranges { range });
        auto const location = root->attribute(At::Location);
        REQUIRE(location.has_value());
        REQUIRE(location->has_value());
        auto const expression = expressionAt(**location, range.begin);
        REQUIRE(expression.has_value());
        REQUIRE(expression->has_value());
        CHECK((*expression)->front() == std::byte { mark });
    };
    check(info->units()[0], { 0x104, 0x105 }, 4);
    check(info->units()[1], { 0x205, 0x206 }, 5);
}

TEST_CASE("DwarfRanges.listWinsOverHighPc", "[dwarf]")
{
    auto builder = SectionBuilder {};
    builder.abbreviation(1,
                         Tag::CompileUnit,
                         HasChildren::No,
                         { { .name = At::LowPc, .form = Form::Addr },
                           { .name = At::HighPc, .form = Form::Data4 },
                           { .name = At::Ranges, .form = Form::SecOffset } });
    builder.unit({ .version = 4 });
    builder.entry(1, Bytes {}.u32(0).u32(0x100).u32(0));
    builder.section(SectionId::Ranges).u32(1).u32(2).u32(0).u32(0);
    auto const info = DebugInfo::of(builder.sections());
    REQUIRE(info.has_value());
    auto const root = info->units().front().root();
    REQUIRE(root.has_value());
    CHECK(rangesOf(*root) == Ranges { { 1, 2 } });
}

TEST_CASE("DwarfRanges.version5ListHasEveryKindOfEntry", "[dwarf]")
{
    auto const unit = UnitUnderTest { .low = 0x100 };
    auto const list = Bytes {}
                          .u8(4) // offset_pair, from the unit's address
                          .uleb(1)
                          .uleb(2)
                          .u8(1) // base_addressx
                          .uleb(0)
                          .u8(4)
                          .uleb(3)
                          .uleb(4)
                          .u8(2) // startx_endx
                          .uleb(0)
                          .uleb(1)
                          .u8(3) // startx_length
                          .uleb(3)
                          .uleb(5)
                          .u8(5) // base_address
                          .u32(0x4000)
                          .u8(4)
                          .uleb(6)
                          .uleb(7)
                          .u8(6) // start_end
                          .u32(0x5000)
                          .u32(0x5001)
                          .u8(7) // start_length
                          .u32(0x6000)
                          .uleb(2)
                          .u8(0);
    CHECK(rangesIn(list, unit)
          == Ranges { { 0x101, 0x102 },
                      { 0x1003, 0x1004 },
                      { 0x1000, 0x1010 },
                      { 0x2000, 0x2005 },
                      { 0x4006, 0x4007 },
                      { 0x5000, 0x5001 },
                      { 0x6000, 0x6002 } });
}

TEST_CASE("DwarfRanges.version5DropsWhatIsDead", "[dwarf]")
{
    auto const list = Bytes {}
                          .u8(1) // base_addressx of the dead one
                          .uleb(2)
                          .u8(4)
                          .uleb(3)
                          .uleb(0x63)
                          .u8(3) // startx_length of the dead one
                          .uleb(2)
                          .uleb(0x100)
                          .u8(7) // start_length of the other dead one
                          .u32(DeadInList)
                          .uleb(0x100)
                          .u8(5) // base_address
                          .u32(0x10)
                          .u8(4) // offsets that would wrap 32 and 64 bits
                          .uleb(0xffff'ffff)
                          .uleb(0x1'0000'0010)
                          .u8(4)
                          .uleb(~uint64_t { 0 } - 4)
                          .uleb(~uint64_t { 0 })
                          .u8(7)
                          .u32(0x10)
                          .uleb(~uint64_t { 0 })
                          .u8(0);
    CHECK(rangesIn(list) == Ranges {});
}

TEST_CASE("DwarfRanges.damagedListsAreErrors", "[dwarf]")
{
    auto const code = [](Bytes const& list, UnitUnderTest const& unit = {}, Limits const& limits = {}) {
        return rangesIn(list, unit, limits).error();
    };
    CHECK(code(Bytes {}.u8(4).uleb(1).uleb(2)) == ErrorCode::Truncated); // no end
    CHECK(code(Bytes {}.u8(4).uleb(1)) == ErrorCode::Truncated);         // half an entry
    CHECK(code(Bytes {}.u8(8).u8(0)) == ErrorCode::BadForm);             // no such entry
    CHECK(code(Bytes {}.u8(1).uleb(9).u8(0)) == ErrorCode::BadOffset);   // no such address
    CHECK(code(Bytes {}) == ErrorCode::NoSection);
    CHECK(code(Bytes {}.u32(1).u32(2), version4()) == ErrorCode::Truncated);
    CHECK(code(Bytes {}.u32(1).u16(2), version4()) == ErrorCode::Truncated);
    CHECK(code(Bytes {}.u8(0), UnitUnderTest { .value = Bytes {}.u32(9) }) == ErrorCode::BadOffset);
    // Entries that give nothing, and the end, are read, but not kept.
    auto const three = Bytes {}.u8(4).uleb(1).uleb(1).u8(4).uleb(1).uleb(1).u8(4).uleb(1).uleb(2).u8(0);
    CHECK(rangesIn(three, {}, Limits { .addressRanges = 1, .addressRangesRead = 4 }) == Ranges { { 1, 2 } });
    CHECK(code(three, {}, Limits { .addressRangesRead = 3 }) == ErrorCode::LimitReached);
}

TEST_CASE("DwarfRanges.damagedEntriesAreErrors", "[dwarf]")
{
    // A low address that the unit has no such one of, and a high one that is a string.
    auto const code = [](Form low, Form high, Bytes const& values) {
        auto builder = SectionBuilder {};
        builder.abbreviation(1,
                             Tag::CompileUnit,
                             HasChildren::No,
                             { { .name = At::LowPc, .form = low }, { .name = At::HighPc, .form = high } });
        builder.unit();
        builder.entry(1, values);
        auto const info = DebugInfo::of(builder.sections());
        REQUIRE(info.has_value());
        auto const root = info->units().front().root();
        REQUIRE(root.has_value());
        auto const ranges = rangesOf(*root);
        REQUIRE(!ranges.has_value());
        return ranges.error().code;
    };
    CHECK(code(Form::Addrx, Form::Data1, Bytes {}.uleb(0).u8(1)) == ErrorCode::NoSection);
    CHECK(code(Form::Addr, Form::String, Bytes {}.u32(1).string("x")) == ErrorCode::BadForm);
    CHECK(code(Form::Addr, Form::Data4, Bytes {}.u32(1).u16(1)) == ErrorCode::Truncated);
}

TEST_CASE("DwarfLocationList.findsTheEntryAroundTheAddress", "[dwarf]")
{
    auto unit = version4();
    unit.low = 0x1000;
    // Two that overlap: either is right, the first is taken.
    auto const list4 = Bytes {}
                           .append(location4(0x20, 0x30, 1))
                           .append(location4(0x10, 0x28, 2))
                           .u32(Dead)
                           .u32(DeadInList)
                           .append(location4(0, 0x100000, 3))
                           .u32(Dead)
                           .u32(0x2000)
                           .append(location4(0, 1, 4))
                           .u32(0)
                           .u32(0);
    CHECK(markAt(list4, 0x1020, unit) == 1);
    CHECK(markAt(list4, 0x1027, unit) == 1);
    CHECK(markAt(list4, 0x101f, unit) == 2);
    CHECK(markAt(list4, 0x1010, unit) == 2);
    CHECK(markAt(list4, 0x1030, unit) == 0);
    CHECK(markAt(list4, 0x100f, unit) == 0);
    CHECK(markAt(list4, 0x2000, unit) == 4);
    CHECK(markAt(list4, 0x61, unit) == 0); // where the dead base would wrap to
    CHECK(codeAt(list4, 0x1020, unit) == AddressRange { .begin = 0x1020, .end = 0x1030 });
    CHECK(codeAt(list4, 0x101f, unit) == AddressRange { .begin = 0x1010, .end = 0x1028 });
}

TEST_CASE("DwarfLocationList.version5HasEveryKindOfEntry", "[dwarf]")
{
    auto const list = Bytes {}
                          .u8(5) // default_location, wherever it stands
                          .uleb(1)
                          .u8(9)
                          .u8(1) // base_addressx
                          .uleb(0)
                          .u8(4) // offset_pair
                          .uleb(0)
                          .uleb(2)
                          .uleb(1)
                          .u8(1)
                          .u8(2) // startx_endx
                          .uleb(0)
                          .uleb(1)
                          .uleb(1)
                          .u8(2)
                          .u8(3) // startx_length
                          .uleb(3)
                          .uleb(1)
                          .uleb(1)
                          .u8(3)
                          .u8(6) // base_address
                          .u32(0x4000)
                          .u8(4)
                          .uleb(0)
                          .uleb(1)
                          .uleb(1)
                          .u8(4)
                          .u8(7) // start_end
                          .u32(0x5000)
                          .u32(0x5001)
                          .uleb(1)
                          .u8(5)
                          .u8(8) // start_length
                          .u32(0x6000)
                          .uleb(1)
                          .uleb(1)
                          .u8(6)
                          .u8(0);
    CHECK(markAt(list, 0x1001) == 1);
    CHECK(markAt(list, 0x1002) == 2);
    CHECK(markAt(list, 0x2000) == 3);
    CHECK(markAt(list, 0x4000) == 4);
    CHECK(markAt(list, 0x5000) == 5);
    CHECK(markAt(list, 0x6000) == 6);
    CHECK(markAt(list, 0x7000) == 9);
    CHECK(codeAt(list, 0x1001) == AddressRange { .begin = 0x1000, .end = 0x1002 });
    CHECK(codeAt(list, 0x4000) == AddressRange { .begin = 0x4000, .end = 0x4001 });
    CHECK(codeAt(list, 0x7000) == std::nullopt); // the default
    CHECK(markAt(Bytes {}.u8(9).u8(0), 0).error() == ErrorCode::BadForm);
    CHECK(markAt(Bytes {}.u8(5).uleb(4).u8(1), 0).error() == ErrorCode::Truncated);
}

TEST_CASE("DwarfLocationList.oneExpressionHoldsEverywhere", "[dwarf]")
{
    auto const unit = UnitUnderTest { .form = Form::Exprloc, .value = Bytes {}.uleb(1).u8(7) };
    CHECK(markAt({}, 0, unit) == 7);
    CHECK(markAt({}, ~uint64_t { 0 }, unit) == 7);
    CHECK(codeAt({}, 0, unit) == std::nullopt);
    // A constant is neither an expression nor a list.
    CHECK(markAt({}, 0, UnitUnderTest { .form = Form::Udata, .value = Bytes {}.uleb(1) }).error()
          == ErrorCode::BadForm);
}

TEST_CASE("DwarfLocationList.eachEntryInItsOrder", "[dwarf]")
{
    /// The marks of what a visitor gets, which stops at the mark @p last, and whether the list could be read.
    auto const marksOf = [](Bytes const& list, UnitUnderTest unit, uint8_t last) {
        unit.attribute = At::Location;
        auto builder = SectionBuilder {};
        builder.section(SectionId::Loc).append(list);
        auto result = std::pair { std::vector<uint8_t> {}, std::optional<ErrorCode> {} };
        withRoot(builder, unit, [&](Entry const& root) {
            auto const read =
                visitLocations(*root.attribute(At::Location).value(), [&](LocationAt const& each) {
                    result.first.push_back(std::to_integer<uint8_t>(each.expression.front()));
                    return result.first.back() == last ? Walk::Stop : Walk::GoOn;
                });
            if (!read.has_value())
                result.second = read.error().code;
        });
        return result;
    };
    using Marks = std::vector<uint8_t>;
    // The second one is empty, and the last one is cut off.
    auto const list = Bytes {}
                          .append(location4(0x30, 0x40, 1))
                          .append(location4(0x40, 0x40, 2))
                          .append(location4(0x10, 0x20, 3))
                          .u32(0x20);
    CHECK(marksOf(list, version4(), 3) == std::pair { Marks { 1, 3 }, std::optional<ErrorCode> {} });
    CHECK(marksOf(list, version4(), 0)
          == std::pair { Marks { 1, 3 }, std::optional { ErrorCode::Truncated } });
    auto const single = UnitUnderTest { .form = Form::Exprloc, .value = Bytes {}.uleb(1).u8(7) };
    CHECK(marksOf({}, single, 0) == std::pair { Marks { 7 }, std::optional<ErrorCode> {} });
}
