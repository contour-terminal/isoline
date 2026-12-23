// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <ranges>
#include <utility>
#include <vector>

#include <isoline/debug/CodeMap.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Unit.hpp>
#include <isoline/dwarf/testing/DebugGuest.hpp>
#include <isoline/dwarf/testing/SectionBuilder.hpp>
#include <isoline/symbols/DwarfSymbols.hpp>
#include <isoline/symbols/detail/CodeFunctions.hpp>
#include <isoline/symbols/detail/FunctionSearch.hpp>
#include <isoline/symbols/detail/InlinedCalls.hpp>
#include <isoline/symbols/detail/ReadMeter.hpp>
#include <isoline/symbols/testing/MadeUp.hpp>
#include <isoline/symbols/testing/TestModule.hpp>

using namespace isoline::symbols;
using namespace isoline::symbols::testing;
using detail::InlinedCalls;
namespace debug = isoline::debug;
namespace dwarf = isoline::dwarf;
using dwarf::At;
using dwarf::Form;
using dwarf::HasChildren;
using dwarf::Tag;
using dwarf::testing::Bytes;

namespace
{

constexpr auto NoBudget = std::numeric_limits<uint64_t>::max();

/// The place of the entry that is found for a function in the first unit; nothing if none is.
[[nodiscard]] std::optional<uint64_t> found(dwarf::Sections const& sections,
                                            debug::CodeMap const& map,
                                            uint32_t function,
                                            uint64_t budget = NoBudget)
{
    auto const info = dwarf::DebugInfo::of(sections);
    REQUIRE(info.has_value());
    auto const meter = detail::ReadMeter { info->counters(), budget };
    auto const entry =
        detail::searchFunction(*info, info->units().front(), map.bodyOf(function).value(), map, meter);
    return entry.transform([](dwarf::Entry const& each) { return each.offset(); });
}

/// Declares what a unit of functions is written with: 1 for the root, 2 and 200 for functions, 3 for an
/// inlined call, 4 for bytes of any kind, 5 for a function without code.
void declare(dwarf::testing::SectionBuilder& builder, Form address)
{
    builder.abbreviation(
        1, Tag::CompileUnit, HasChildren::Yes, { { .name = At::AddrBase, .form = Form::SecOffset } });
    for (auto const code: { 2U, 200U })
        builder.abbreviation(
            code,
            Tag::Subprogram,
            HasChildren::Yes,
            { { .name = At::LowPc, .form = address }, { .name = At::HighPc, .form = Form::Data4 } });
    builder.abbreviation(
        3,
        Tag::InlinedSubroutine,
        HasChildren::No,
        { { .name = At::LowPc, .form = address }, { .name = At::HighPc, .form = Form::Data4 } });
    builder.abbreviation(
        4, Tag::Variable, HasChildren::No, { { .name = At::ConstValue, .form = Form::Block1 } });
    builder.abbreviation(
        5,
        Tag::Subprogram,
        HasChildren::No,
        { { .name = At::DeclLine, .form = Form::Data4 }, { .name = At::DeclColumn, .form = Form::Data4 } });
}

} // namespace

TEST_CASE("FunctionSearch.findsWhatTheWalkFindsInTheGuests")
{
    auto searched = 0;
    auto copies = 0;
    for (auto const& name: dwarf::testing::guestNames())
    {
        CAPTURE(name);
        auto const map = guestMap(name);
        auto const module = map.customSections();
        auto sections = dwarf::Sections {};
        for (auto const& custom: module)
            if (auto const section = dwarf::sectionOf(custom.name))
                sections[*section] = custom.bytes;
        auto const info = dwarf::DebugInfo::of(sections);
        REQUIRE(info.has_value());
        for (auto const& unit: info->units())
        {
            // The functions of the module, by a walk.
            auto functions = std::map<uint32_t, std::vector<uint64_t>> {};
            auto entry =
                unit.root().transform([](dwarf::Entry const& root) { return std::optional { root }; });
            while (entry.has_value() && entry->has_value())
            {
                auto const code = detail::codeOf(**entry, map);
                if ((*entry)->tag() == Tag::Subprogram && code.has_value() && code->size() == 1)
                    if (auto const function = map.functionAt(code->front().begin).value();
                        map.bodyOf(function) == code->front())
                        functions[function].push_back((*entry)->offset());
                entry = (*entry)->next();
            }
            REQUIRE(entry.has_value());

            auto const all = InlinedCalls::of(*info, unit, map, NoBudget);
            REQUIRE(all.has_value());
            for (auto const& [function, entries]: functions)
            {
                CAPTURE(function);
                auto const body = map.bodyOf(function).value();
                auto const meter = detail::ReadMeter { info->counters(), NoBudget };
                auto const result = detail::searchFunction(*info, unit, body, map, meter);
                REQUIRE(entries.size() == 1);
                REQUIRE(result.has_value());
                REQUIRE(result->offset() == entries.front());
                ++searched;
                // Its entries tell the same of its code as those of the unit.
                auto const own = InlinedCalls::of(*info, *result, map, NoBudget);
                REQUIRE(own.has_value());
                REQUIRE(std::ranges::all_of(std::views::iota(body.begin, body.end), [&](uint32_t offset) {
                    return own->at(offset) == all->at(offset);
                }));
                copies += std::ranges::any_of(
                              std::views::iota(body.begin, body.end),
                              [&own](uint32_t offset) { return own->at(offset) != InlinedCalls::None; })
                              ? 1
                              : 0;
            }
        }
    }
    CHECK(searched > 500);
    CHECK(copies > 5);
}

TEST_CASE("FunctionSearch.takesOnlyAFunctionOfJustTheCode")
{
    auto const map = codeMapOf(moduleOf(std::vector<std::vector<uint8_t>> { nops(10), nops(4) }));
    auto const address = addressOf(map, 0, 0);
    auto const size = map.bodyOf(0)->end - map.bodyOf(0)->begin;
    auto const both = Bytes {}.u32(address).u32(size);

    // An inlined call of all the code, bytes that read so, and other numbers come before it.
    auto builder = dwarf::testing::SectionBuilder {};
    declare(builder, Form::Addr);
    builder.unit({ .version = 4 });
    builder.entry(1, Bytes {}.u32(0));
    builder.entry(3, both);
    builder.entry(4, Bytes {}.u8(8).append(both));
    // A function whose numbers mean something else.
    builder.entry(5, both);
    auto const entry = builder.entry(200, both);
    builder.endChildren();
    auto once = builder;
    once.endChildren();
    CHECK(found(once.sections(), map, 0) == entry);
    // The other function has none, and nor has the first one of another size.
    CHECK_FALSE(found(once.sections(), map, 1).has_value());

    // Of two, neither is taken, nor is one where the search was broken off.
    builder.entry(2, both);
    builder.endChildren();
    builder.endChildren();
    CHECK_FALSE(found(builder.sections(), map, 0).has_value());
    for (auto const budget: std::views::iota(uint64_t { 0 }, uint64_t { 200 }))
        REQUIRE_FALSE(found(builder.sections(), map, 0, budget).has_value());
    CHECK_FALSE(found(once.sections(), map, 0, 0).has_value());

    auto other = dwarf::testing::SectionBuilder {};
    declare(other, Form::Addr);
    other.unit({ .version = 4 });
    other.entry(1, Bytes {}.u32(0));
    other.entry(2, Bytes {}.u32(address).u32(size - 1));
    other.endChildren();
    other.endChildren();
    CHECK_FALSE(found(other.sections(), map, 0).has_value());
}

TEST_CASE("FunctionSearch.givesUpAmongManyNearMatches")
{
    auto const map = codeMapOf(moduleOf(std::vector<std::vector<uint8_t>> { nops(10) }));
    auto const both = Bytes {}.u32(addressOf(map, 0, 0)).u32(map.bodyOf(0)->end - map.bodyOf(0)->begin);
    auto const isFoundBehind = [&](uint32_t count) {
        auto builder = dwarf::testing::SectionBuilder {};
        declare(builder, Form::Addr);
        builder.unit({ .version = 4 });
        builder.entry(1, Bytes {}.u32(0));
        for ([[maybe_unused]] auto const index: std::views::iota(0U, count))
            builder.entry(5, both);
        builder.entry(2, both);
        builder.endChildren();
        builder.endChildren();
        return found(builder.sections(), map, 0).has_value();
    };
    CHECK(isFoundBehind(0));
    CHECK(isFoundBehind(detail::MostMisses - 1));
    CHECK_FALSE(isFoundBehind(detail::MostMisses));
}

TEST_CASE("FunctionSearch.staysInItsUnit")
{
    auto const map = codeMapOf(moduleOf(std::vector<std::vector<uint8_t>> { nops(10) }));
    auto const both = Bytes {}.u32(addressOf(map, 0, 0)).u32(map.bodyOf(0)->end - map.bodyOf(0)->begin);
    auto builder = dwarf::testing::SectionBuilder {};
    declare(builder, Form::Addr);
    for (auto const hasFunction: { false, true })
    {
        builder.unit({ .version = 4 });
        builder.entry(1, Bytes {}.u32(0));
        if (hasFunction)
        {
            builder.entry(2, both);
            builder.endChildren();
        }
        builder.endChildren();
    }
    CHECK_FALSE(found(builder.sections(), map, 0).has_value());

    // A unit that cannot be read has none.
    auto damaged = dwarf::testing::SectionBuilder {};
    declare(damaged, Form::Addr);
    damaged.unit({ .version = 3 });
    CHECK_FALSE(found(damaged.sections(), map, 0).has_value());
}

TEST_CASE("FunctionSearch.knowsTheNumbersOfAddresses")
{
    auto const map = codeMapOf(moduleOf(std::vector<std::vector<uint8_t>> { nops(10), nops(4), nops(6) }));
    auto builder = dwarf::testing::SectionBuilder {};
    declare(builder, Form::Addrx);
    // The last one's number takes two bytes.
    auto& addresses = builder.section(dwarf::SectionId::Addr);
    addresses.u32(4 + (4 * 201)).u16(5).u8(4).u8(0);
    addresses.u32(addressOf(map, 1, 0));
    for (auto const index: std::views::iota(0U, 199U))
        addresses.u32(1'000'000 + index);
    addresses.u32(addressOf(map, 0, 0));
    builder.unit({ .version = 5 });
    builder.entry(1, Bytes {}.u32(8));
    auto entries = std::vector<uint64_t> {};
    for (auto const& [function, number]: { std::pair { 0U, 200U }, std::pair { 1U, 0U } })
    {
        auto const body = map.bodyOf(function).value();
        entries.push_back(builder.entry(2, Bytes {}.uleb(number).u32(body.end - body.begin)));
        builder.endChildren();
    }
    builder.endChildren();
    CHECK(found(builder.sections(), map, 0) == entries[0]);
    CHECK(found(builder.sections(), map, 1) == entries[1]);
    // Function 2 has no address there.
    CHECK_FALSE(found(builder.sections(), map, 2).has_value());
    CHECK_FALSE(found(builder.sections(), map, 0, 100).has_value());
}
