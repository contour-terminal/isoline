// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>

#include <isoline/dwarf/AddressIndex.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Limits.hpp>
#include <isoline/dwarf/Sections.hpp>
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
    auto const enough = DebugInfo::of(sections, Limits { .addressRanges = 6 });
    REQUIRE(enough.has_value());
    CHECK(AddressIndex::of(*enough).has_value());
    auto const tooFew = DebugInfo::of(sections, Limits { .addressRanges = 5 });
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
    builder.section(SectionId::Ranges).u32(1).u32(2).u32(0).u32(0);
    builder.unit({ .version = 4 });
    builder.entry(1);
    builder.entry(2, Bytes {}.u32(0x100)); // a damaged one, which is left out
    builder.entry(2, Bytes {}.u32(0));
    builder.entry(2, Bytes {}.u32(0));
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
        DebugInfo::of(sections, Limits { .addressRanges = 1, .addressRangesRead = Dropped + 1 });
    REQUIRE(enough.has_value());
    auto const index = AddressIndex::of(*enough);
    REQUIRE(index.has_value());
    CHECK(unitNumber(*enough, *index, 0x100) == 0);
    auto const tooFew = DebugInfo::of(sections, Limits { .addressRangesRead = Dropped });
    REQUIRE(tooFew.has_value());
    auto const none = AddressIndex::of(*tooFew);
    REQUIRE(!none.has_value());
    CHECK(none.error().code == ErrorCode::LimitReached);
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
