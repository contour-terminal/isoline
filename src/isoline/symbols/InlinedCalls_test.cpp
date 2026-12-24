// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <ranges>
#include <utility>
#include <vector>

#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Limits.hpp>
#include <isoline/dwarf/testing/SectionBuilder.hpp>
#include <isoline/symbols/detail/InlinedCalls.hpp>
#include <isoline/symbols/testing/MadeUp.hpp>
#include <isoline/symbols/testing/TestModule.hpp>

using namespace isoline::symbols;
using namespace isoline::symbols::testing;
using detail::InlinedCalls;
namespace dwarf = isoline::dwarf;

namespace
{

constexpr auto NoBudget = std::numeric_limits<uint64_t>::max();

/// The inlined calls of the first unit of @p made.
[[nodiscard]] dwarf::Expected<InlinedCalls> callsOf(MadeUp& made,
                                                    uint64_t readBudget = NoBudget,
                                                    dwarf::Limits const& limits = {})
{
    auto const info = dwarf::DebugInfo::of(made.sections(), limits);
    REQUIRE(info.has_value());
    return InlinedCalls::of(*info, info->units().front(), made.map(), readBudget);
}

/// The calls at each byte of a function's body, numbered in the order they are met; 0 for none.
[[nodiscard]] std::vector<uint32_t> callsAt(InlinedCalls const& calls, MadeUp const& made, uint32_t function)
{
    auto const body = made.map().bodyOf(function).value();
    auto met = std::vector<uint32_t> { InlinedCalls::None };
    auto numbers = std::vector<uint32_t> {};
    for (auto const offset: std::views::iota(body.begin, body.end))
    {
        auto const call = calls.at(offset);
        if (std::ranges::find(met, call) == met.end())
            met.push_back(call);
        numbers.push_back(static_cast<uint32_t>(std::ranges::find(met, call) - met.begin()));
    }
    return numbers;
}

} // namespace

TEST_CASE("InlinedCalls.findsTheInnermostCall")
{
    auto made = MadeUp { { nops(10), nops(4) } };
    made.unitWithTable(0);
    made.inlined(
        made.at(0, 2), made.at(0, 9), { { made.at(0, 3), made.at(0, 5) }, { made.at(0, 5), made.at(0, 6) } });
    // One inlined in another with the same code, and one that ends with the body.
    made.inlined(made.at(1, 1), made.at(1, 3), { { made.at(1, 1), made.at(1, 3) } });
    made.inlined(made.at(1, 4), made.at(1, 6));
    auto const calls = callsOf(made);
    REQUIRE(calls.has_value());
    CHECK(callsAt(*calls, made, 0) == std::vector<uint32_t> { 0, 0, 1, 2, 2, 3, 1, 1, 1, 0, 0, 0 });
    CHECK(callsAt(*calls, made, 1) == std::vector<uint32_t> { 0, 1, 1, 0, 2, 2 });
    CHECK(calls->at(0) == InlinedCalls::None);
    CHECK(calls->at(std::numeric_limits<uint32_t>::max()) == InlinedCalls::None);
    CHECK(calls->keptBytes() >= sizeof(InlinedCalls) + 72);
}

TEST_CASE("InlinedCalls.takesTheLaterOfTwoThatOverlap")
{
    // No compiler writes this.
    auto made = MadeUp { { nops(10) } };
    made.unitWithTable(0);
    made.inlined(made.at(0, 4), made.at(0, 6));
    made.inlined(made.at(0, 2), made.at(0, 9));
    auto const calls = callsOf(made);
    REQUIRE(calls.has_value());
    CHECK(callsAt(*calls, made, 0) == std::vector<uint32_t> { 0, 0, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0 });
}

TEST_CASE("InlinedCalls.leavesOutWhatIsNoCodeOfAFunction")
{
    auto made = MadeUp { { nops(10), nops(10) } };
    made.unitWithTable(0);
    for (auto const& [begin, end]: std::vector<std::pair<uint64_t, uint64_t>> {
             { 0, 5 },                                       // Before the first body.
             { made.at(0, 3), made.at(0, 13) },              // Beyond its body.
             { made.at(0, 3), made.at(1, 3) },               // From one into another.
             { made.at(1, 3), made.at(1, 3) },               // Empty.
             { 5000, 5010 },                                 // Behind all code.
             { 0xffff'ff00, 0xffff'fff0 },                   // Beyond every module.
             { 0xffff'ffff, uint64_t { 0xffff'ffff } + 10 }, // Dropped.
         })
        made.inlined(begin, end);
    auto const calls = callsOf(made);
    REQUIRE(calls.has_value());
    for (auto const function: { 0U, 1U })
        CHECK(callsAt(*calls, made, function) == std::vector<uint32_t>(12, 0));
}

TEST_CASE("InlinedCalls.stopsAtItsLimits")
{
    auto made = MadeUp { { nops(10) } };
    made.unitWithTable(0);
    for (auto const byte: { 1U, 3U, 5U })
        made.inlined(made.at(0, byte), made.at(0, byte + 1));
    CHECK(callsOf(made).has_value());
    auto const poor = callsOf(made, 20);
    REQUIRE_FALSE(poor.has_value());
    CHECK(poor.error().code == dwarf::ErrorCode::LimitReached);
    CHECK(callsOf(made, NoBudget, { .addressRanges = 3 }).has_value());
    auto const many = callsOf(made, NoBudget, { .addressRanges = 2 });
    REQUIRE_FALSE(many.has_value());
    CHECK(many.error().code == dwarf::ErrorCode::LimitReached);
}

TEST_CASE("InlinedCalls.saysWhatCannotBeRead")
{
    auto made = MadeUp { { nops(10) } };
    made.builder().abbreviation(9,
                                dwarf::Tag::InlinedSubroutine,
                                dwarf::HasChildren::No,
                                { { .name = dwarf::At::Ranges, .form = dwarf::Form::SecOffset } });
    made.unitWithTable(0);
    // Its ranges are in a section that is not there.
    made.builder().entry(9, dwarf::testing::Bytes {}.u32(0));
    auto const calls = callsOf(made);
    REQUIRE_FALSE(calls.has_value());
    CHECK(calls.error().code == dwarf::ErrorCode::NoSection);
}
