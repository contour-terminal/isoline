// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>

#include <isoline/dwarf/AddressIndex.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Limits.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/dwarf/detail/AddressList.hpp>
#include <isoline/dwarf/testing/SectionBuilder.hpp>

using namespace isoline::dwarf;
using isoline::dwarf::testing::Bytes;
using isoline::dwarf::testing::SectionBuilder;

namespace
{

/// The abbreviations of the units below.
constexpr auto RootWithCode = 1U;    ///< A low address and a length.
constexpr auto RootWithoutCode = 2U; ///< Nothing but children.
constexpr auto Function = 3U;        ///< A low address and a length.
constexpr auto Block = 4U;           ///< A low address and a length, with children.
constexpr auto RootWithList = 5U;    ///< An offset in .debug_ranges.

[[nodiscard]] SectionBuilder builderWithAbbreviations()
{
    auto builder = SectionBuilder {};
    auto const code = { testing::Specification { .name = At::LowPc, .form = Form::Addr },
                        testing::Specification { .name = At::HighPc, .form = Form::Data4 } };
    builder.abbreviation(RootWithCode, Tag::CompileUnit, HasChildren::No, code);
    builder.abbreviation(RootWithoutCode, Tag::CompileUnit, HasChildren::Yes);
    builder.abbreviation(Function, Tag::Subprogram, HasChildren::No, code);
    builder.abbreviation(Block, Tag::LexicalBlock, HasChildren::Yes, code);
    builder.abbreviation(RootWithList,
                         Tag::CompileUnit,
                         HasChildren::Yes,
                         { { .name = At::Ranges, .form = Form::SecOffset } });
    return builder;
}

[[nodiscard]] Bytes code(uint32_t low, uint32_t length)
{
    return Bytes {}.u32(low).u32(length);
}

/// The number of the unit at @p pc, nothing without one.
[[nodiscard]] std::optional<std::ptrdiff_t> unitNumber(DebugInfo const& info,
                                                       AddressIndex const& index,
                                                       uint64_t pc)
{
    auto const* const unit = index.unitOf(pc);
    return unit != nullptr ? std::optional { unit - info.units().data() } : std::nullopt;
}

} // namespace

TEST_CASE("DwarfAddressIndex.leadsToTheUnit", "[dwarf]")
{
    auto builder = builderWithAbbreviations();
    auto const abbreviations = std::optional { uint32_t { 0 } };
    auto const options = testing::UnitOptions { .version = 4, .abbreviations = abbreviations };
    builder.unit(options); // 0: around the others
    builder.entry(RootWithCode, code(0x100, 0x100));
    builder.unit(options); // 1: inside of 0
    builder.entry(RootWithCode, code(0x140, 0x20));
    builder.unit(options); // 2: the same as 1
    builder.entry(RootWithCode, code(0x140, 0x20));
    builder.unit(options); // 3: gives no ranges, its functions do, one in a block
    builder.entry(RootWithoutCode);
    builder.entry(Function, code(0x300, 0x10));
    builder.entry(Block, code(0x900, 0x10));
    builder.entry(Function, code(0x400, 0x10));
    builder.endChildren();
    builder.entry(Function, code(0xffff'ffff, 0x10));
    builder.endChildren();
    builder.unit({ .version = 3, .abbreviations = abbreviations }); // 4: cannot be read
    builder.unit(options);                                          // 5: overlaps the end of 0
    builder.entry(RootWithCode, code(0x1f0, 0x20));
    builder.unit(options); // 6: a damaged list, and a function
    builder.entry(RootWithList, Bytes {}.u32(0x100));
    builder.entry(Function, code(0x500, 0x10));
    builder.endChildren();
    builder.unit(options); // 7: an empty list; its function was dropped as well
    builder.entry(RootWithList, Bytes {}.u32(0));
    builder.entry(Function, code(0x600, 0x10));
    builder.endChildren();
    builder.section(SectionId::Ranges).u32(0).u32(0);

    auto const info = DebugInfo::of(builder.sections());
    REQUIRE(info.has_value());
    auto const index = AddressIndex::of(*info);
    REQUIRE(index.has_value());
    auto const at = [&](uint64_t pc) {
        return unitNumber(*info, *index, pc);
    };
    CHECK(at(0xff) == std::nullopt);
    CHECK(at(0x100) == 0);
    CHECK(at(0x13f) == 0);
    CHECK(at(0x140) == 1);
    CHECK(at(0x15f) == 1);
    CHECK(at(0x160) == 0);
    CHECK(at(0x1ef) == 0);
    CHECK(at(0x1f0) == 5);
    CHECK(at(0x20f) == 5);
    CHECK(at(0x210) == std::nullopt);
    CHECK(at(0x300) == 3);
    CHECK(at(0x310) == std::nullopt);
    CHECK(at(0x400) == 3);
    CHECK(at(0x500) == 6);
    CHECK(at(0x600) == std::nullopt);
    CHECK(at(0x900) == std::nullopt);
    CHECK(at(0xf) == std::nullopt); // where the dropped function would wrap to
    CHECK(at(~uint64_t { 0 }) == std::nullopt);
}

TEST_CASE("DwarfAddressIndex.manyUnitsShareOneBudget", "[dwarf]")
{
    auto builder = builderWithAbbreviations();
    builder.section(SectionId::Ranges).u32(1).u32(2).u32(3).u32(4).u32(0).u32(0);
    auto const abbreviations = std::optional { uint32_t { 0 } };
    for ([[maybe_unused]] auto const number: std::views::iota(0, 3))
    {
        builder.unit({ .version = 4, .abbreviations = abbreviations });
        builder.entry(RootWithList, Bytes {}.u32(0));
        builder.endChildren();
    }
    auto const sections = builder.sections();
    auto const enough = DebugInfo::of(sections, Limits { .addressRanges = 3 });
    REQUIRE(enough.has_value());
    CHECK(AddressIndex::of(*enough).has_value());
    auto const tooFew = DebugInfo::of(sections, Limits { .addressRanges = 2 });
    REQUIRE(tooFew.has_value());
    auto const index = AddressIndex::of(*tooFew);
    REQUIRE(!index.has_value());
    CHECK(index.error().code == ErrorCode::LimitReached);
}

TEST_CASE("DwarfAddressIndex.functionsSpendTheBudget", "[dwarf]")
{
    auto builder = SectionBuilder {};
    builder.abbreviation(1, Tag::CompileUnit, HasChildren::Yes);
    builder.abbreviation(
        2, Tag::Subprogram, HasChildren::No, { { .name = At::Ranges, .form = Form::SecOffset } });
    builder.section(SectionId::Ranges).u32(1).u32(2).u32(0).u32(0).u32(0x100).u32(0x110).u32(0).u32(0);
    builder.unit({ .version = 4 });
    builder.entry(1);
    builder.entry(2, Bytes {}.u32(0x100)); // a damaged one, which is left out
    builder.entry(2, Bytes {}.u32(0));
    builder.entry(2, Bytes {}.u32(0)); // the same again, which costs nothing
    builder.entry(2, Bytes {}.u32(16));
    builder.endChildren();
    auto const sections = builder.sections();
    auto const enough = DebugInfo::of(sections, Limits { .addressRanges = 2 });
    REQUIRE(enough.has_value());
    auto const index = AddressIndex::of(*enough);
    REQUIRE(index.has_value());
    CHECK(unitNumber(*enough, *index, 1) == 0);
    auto const tooFew = DebugInfo::of(sections, Limits { .addressRanges = 1 });
    REQUIRE(tooFew.has_value());
    auto const none = AddressIndex::of(*tooFew);
    REQUIRE(!none.has_value());
    CHECK(none.error().code == ErrorCode::LimitReached);
    // The reading of them is bounded as well.
    auto const tooLong = DebugInfo::of(sections, Limits { .addressRangesRead = 3 });
    REQUIRE(tooLong.has_value());
    auto const noneRead = AddressIndex::of(*tooLong);
    REQUIRE(!noneRead.has_value());
    CHECK(noneRead.error().code == ErrorCode::LimitReached);
}

TEST_CASE("DwarfAddressIndex.rangesWithoutAListCount", "[dwarf]")
{
    auto builder = builderWithAbbreviations();
    builder.unit({ .version = 4, .abbreviations = 0 });
    builder.entry(RootWithoutCode);
    builder.entry(Function, code(0x100, 0x10));
    builder.entry(Function, code(0x200, 0x10));
    builder.endChildren();
    auto const sections = builder.sections();
    auto const enough = DebugInfo::of(sections, Limits { .addressRanges = 2 });
    REQUIRE(enough.has_value());
    auto const index = AddressIndex::of(*enough);
    REQUIRE(index.has_value());
    // Two rows of two addresses and a unit each, and nothing to spare.
    CHECK(index->keptBytes() == 2 * ((2 * sizeof(uint64_t)) + sizeof(uint64_t)));
    auto const tooFew = DebugInfo::of(sections, Limits { .addressRanges = 1 });
    REQUIRE(tooFew.has_value());
    auto const none = AddressIndex::of(*tooFew);
    REQUIRE(!none.has_value());
    CHECK(none.error().code == ErrorCode::LimitReached);
}

TEST_CASE("DwarfAddressIndex.droppedRangesAreNotKept", "[dwarf]")
{
    // A linker drops most of what templates give to a unit.
    constexpr auto Dropped = 1000U;
    auto builder = builderWithAbbreviations();
    auto& list = builder.section(SectionId::Ranges);
    for ([[maybe_unused]] auto const number: std::views::iota(0U, Dropped))
        list.u32(0xffff'fffe).u32(0xffff'fffe);
    list.u32(0x100).u32(0x110).u32(0).u32(0);
    builder.unit({ .version = 4, .abbreviations = 0 });
    builder.entry(RootWithList, Bytes {}.u32(0));
    builder.endChildren();
    auto const sections = builder.sections();
    auto const enough =
        DebugInfo::of(sections, Limits { .addressRanges = 1, .addressRangesRead = Dropped + 2 });
    REQUIRE(enough.has_value());
    auto const index = AddressIndex::of(*enough);
    REQUIRE(index.has_value());
    CHECK(unitNumber(*enough, *index, 0x100) == 0);
    auto const tooFew = DebugInfo::of(sections, Limits { .addressRangesRead = Dropped + 1 });
    REQUIRE(tooFew.has_value());
    auto const none = AddressIndex::of(*tooFew);
    REQUIRE(!none.has_value());
    CHECK(none.error().code == ErrorCode::LimitReached);
}

TEST_CASE("DwarfAddressIndex.functionsSideBySideAreOneRow", "[dwarf]")
{
    // Between the functions of one source lie the 1 to 3 bytes of a function's size, which say nothing.
    auto builder = builderWithAbbreviations();
    auto& list = builder.section(SectionId::Ranges);
    list.u32(0x120).u32(0x12f).u32(0x100).u32(0x10f).u32(0x110).u32(0x11d); // two gaps of 1 and of 3 bytes
    list.u32(0x133).u32(0x140).u32(0).u32(0); // and one of 4, room for a function
    for (auto const entry: { RootWithList, RootWithCode })
    {
        builder.unit({ .version = 4, .abbreviations = 0 });
        builder.entry(entry, entry == RootWithList ? Bytes {}.u32(0) : code(0x130, 2));
        if (entry == RootWithList)
            builder.endChildren();
    }
    auto const info = DebugInfo::of(builder.sections(), Limits { .addressRanges = 3 });
    REQUIRE(info.has_value());
    auto const index = AddressIndex::of(*info);
    REQUIRE(index.has_value());
    CHECK(index->keptBytes() == std::size_t { 9 } * sizeof(uint64_t)); // 3 rows of 3 numbers
    CHECK(unitNumber(*info, *index, 0x11f) == 0);
    CHECK(unitNumber(*info, *index, 0x12f) == std::nullopt);
    CHECK(unitNumber(*info, *index, 0x130) == 1);
    CHECK(unitNumber(*info, *index, 0x132) == std::nullopt);
    CHECK(unitNumber(*info, *index, 0x133) == 0);
}

TEST_CASE("DwarfAddressIndex.joiningCostsAsMuchAsReading", "[dwarf]")
{
    // Whatever the ranges are and however they are ordered: counted, since a time tells little.
    constexpr auto Kept = uint64_t { 1'000 };
    constexpr auto Read = uint64_t { 50'000 };
    auto builder = builderWithAbbreviations();
    builder.unit({ .version = 4 });
    builder.entry(RootWithCode, code(1, 1));
    auto const info = DebugInfo::of(builder.sections());
    REQUIRE(info.has_value());
    auto const& unit = info->units().front();
    struct Case
    {
        std::string_view name;
        uint64_t (*begin)(uint64_t); ///< Where the range of a number begins; each has 1 byte.
        bool isTaken;                ///< Whether the ranges, once joined, are within the limit.
    };
    constexpr auto Cases = std::to_array<Case>({
        { "far apart up to twice the limit, then the first one again and again",
          [](uint64_t number) { return number < 2 * Kept ? number * 0x100 : 0; },
          false },
        { "far apart up to the limit, then again and again",
          [](uint64_t number) { return (number % Kept) * 0x100; },
          true },
        { "one range", [](uint64_t /*number*/) { return uint64_t { 7 }; }, true },
        { "side by side", [](uint64_t number) { return number; }, true },
        { "side by side, from the last one", [](uint64_t number) { return Read - number; }, true },
        { "far apart", [](uint64_t number) { return number * 0x100; }, false },
    });
    for (auto const& each: Cases)
    {
        INFO(each.name);
        auto collector =
            detail::RangeCollector { Limits { .addressRanges = uint32_t { Kept } }, detail::Joining::Yes };
        auto read = uint64_t { 0 };
        auto const isCheap = [&] {
            return collector.joinedRanges() <= (3 * read) + (2 * Kept);
        };
        for (auto const number: std::views::iota(uint64_t { 0 }, Read))
        {
            auto const begin = each.begin(number);
            auto const entry = detail::ListEntry { .kind = detail::ListEntryKind::Range,
                                                   .range = { .begin = begin, .end = begin + 1 } };
            ++read;
            if (!collector.add(entry, unit).has_value() || !isCheap())
                break;
        }
        CHECK(collector.take(unit).has_value() == each.isTaken);
        CHECK(collector.isFull() != each.isTaken);
        CHECK(isCheap());
    }
}

TEST_CASE("DwarfAddressIndex.saysWhatIsLeftOut", "[dwarf]")
{
    auto builder = builderWithAbbreviations();
    builder.unit({ .version = 3, .abbreviations = 0 }); // 0: not supported
    builder.unit({ .version = 4, .abbreviations = 0 }); // 1: whole
    builder.entry(RootWithCode, code(0x100, 0x10));
    builder.unit({ .version = 4, .abbreviations = 0 }); // 2: a damaged list, a function
    builder.entry(RootWithList, Bytes {}.u32(0x1000));
    builder.entry(Function, code(0x200, 0x10));
    builder.endChildren();
    builder.unit({ .version = 4, .abbreviations = 0 }); // 3: a function, then an entry that is none
    builder.entry(RootWithoutCode);
    builder.entry(Function, code(0x300, 0x10));
    builder.section(SectionId::Info).uleb(99);
    builder.section(SectionId::Ranges).u32(0).u32(0);
    auto const info = DebugInfo::of(builder.sections());
    REQUIRE(info.has_value());
    auto const index = AddressIndex::of(*info);
    REQUIRE(index.has_value());
    CHECK(unitNumber(*info, *index, 0x200) == 2);
    CHECK(unitNumber(*info, *index, 0x300) == 3);
    REQUIRE(index->leftOut().size() == 3);
    CHECK(index->leftOutCount() == 3);
    CHECK(index->leftOut()[0].unit == info->units().data());
    CHECK(index->leftOut()[0].error == info->units()[0].problem());
    CHECK(index->leftOut()[1].unit == &info->units()[2]);
    CHECK(index->leftOut()[1].error.section == SectionId::Ranges);
    CHECK(index->leftOut()[2].unit == &info->units()[3]);
    CHECK(index->leftOut()[2].error.code == ErrorCode::BadAbbreviation);
}

TEST_CASE("DwarfAddressIndex.leftOutUnitsAreBounded", "[dwarf]")
{
    auto builder = builderWithAbbreviations();
    for ([[maybe_unused]] auto const number: std::views::iota(0U, 300U))
        builder.unit({ .version = 3, .abbreviations = 0 });
    auto const info = DebugInfo::of(builder.sections());
    REQUIRE(info.has_value());
    auto const index = AddressIndex::of(*info);
    REQUIRE(index.has_value());
    CHECK(index->leftOut().size() == AddressIndex::MaxLeftOut);
    CHECK(index->leftOutCount() == 300);
}

TEST_CASE("DwarfAddressIndex.rootIsNotReadForEachList", "[dwarf]")
{
    // The root's name is half of the section; each function of the other half names one empty list.
    constexpr auto Functions = 20'000U;
    for (auto const version: { uint16_t { 4 }, uint16_t { 5 } })
    {
        INFO("version " << version);
        auto builder = SectionBuilder {};
        builder.abbreviation(
            1, Tag::CompileUnit, HasChildren::Yes, { { .name = At::Name, .form = Form::String } });
        builder.abbreviation(
            2, Tag::Subprogram, HasChildren::No, { { .name = At::Ranges, .form = Form::SecOffset } });
        builder.unit({ .version = version });
        builder.entry(1, Bytes {}.string(std::string(std::size_t { Functions } * 5, 'x')));
        for ([[maybe_unused]] auto const number: std::views::iota(0U, Functions))
            builder.entry(2, Bytes {}.u32(0));
        builder.endChildren();
        builder.section(version == 4 ? SectionId::Ranges : SectionId::RngLists).u64(0);
        auto const info = DebugInfo::of(builder.sections());
        REQUIRE(info.has_value());
        REQUIRE(AddressIndex::of(*info).has_value());
        auto const size = info->sections()[SectionId::Info].size();
        CHECK(info->counters()[SectionId::Info] <= 10 * uint64_t { size });
    }
}

TEST_CASE("DwarfAddressIndex.readsRootsAlone", "[dwarf]")
{
    constexpr auto Units = 10'000U;
    auto builder = builderWithAbbreviations();
    auto const abbreviations = std::optional { uint32_t { 0 } };
    for (auto const number: std::views::iota(0U, Units))
    {
        builder.unit({ .version = 4, .abbreviations = abbreviations });
        builder.entry(RootWithCode, code(0x100 + (number * 0x10), 0x10));
        builder.section(SectionId::Info).raw({ 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 });
    }
    auto const info = DebugInfo::of(builder.sections());
    REQUIRE(info.has_value());
    auto const before = info->counters()[SectionId::Info];
    auto const index = AddressIndex::of(*info);
    REQUIRE(index.has_value());
    CHECK(unitNumber(*info, *index, 0x100 + (0x10 * 7'777) + 3) == 7'777);
    // The root's 9 bytes are read a few times, once for each attribute; what is behind them never is.
    CHECK(info->counters()[SectionId::Info] - before <= uint64_t { Units } * 9 * 6);
}
