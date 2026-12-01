// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory_resource>
#include <ranges>
#include <tuple>
#include <vector>

#include <isoline/compiler/CancellationPoll.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/CountingSort.hpp>
#include <isoline/compiler/intermediate/testing/FixedInterruption.hpp>

using isoline::compiler::CancellationPoll;
using isoline::compiler::CompileErrorCode;
using isoline::compiler::CountingKey;
using isoline::compiler::countingSort;
using isoline::compiler::intermediate::WalkControl;
using isoline::compiler::intermediate::testing::FixedInterruption;
using isoline::compiler::intermediate::testing::StoppingInterruption;

namespace
{

/// An entry of two keys and the order it came in.
struct Entry
{
    uint32_t major = 0; ///< The most significant key.
    uint32_t minor = 0; ///< The other key.
    uint32_t order = 0; ///< Where it came in: what stability keeps.

    [[nodiscard]] bool operator==(Entry const&) const noexcept = default;
};

/// The two keys, most significant first: majors below 7, minors below 50.
constexpr auto Keys = std::to_array<CountingKey<Entry>>({
    { .count = 7, .of = [](Entry const& entry) { return entry.major; } },
    { .count = 50, .of = [](Entry const& entry) { return entry.minor; } },
});

/// @p count entries of scattered keys (a multiplicative hash of their order), in order.
[[nodiscard]] std::pmr::vector<Entry> scatteredEntries(uint32_t count, std::pmr::memory_resource& memory)
{
    auto entries = std::pmr::vector<Entry> { &memory };
    for (auto const order: std::views::iota(uint32_t { 0 }, count))
    {
        auto const hash = static_cast<uint32_t>((uint64_t { order } * 0x9E37'79B9'7F4A'7C15) >> 32U);
        entries.push_back(Entry { .major = hash % 7, .minor = (hash >> 8U) % 50, .order = order });
    }
    return entries;
}

} // namespace

TEST_CASE("CountingSort.ordersStablyByItsKeys")
{
    // A radix sort, the least significant key first: the order std::stable_sort gives by (major, minor), the
    // entries of equal keys in the order they came in.
    auto memory = std::pmr::monotonic_buffer_resource {};
    for (auto const count: { 0U, 1U, 2U, 1'000U })
    {
        INFO(count << " entries");
        auto entries = scatteredEntries(count, memory);
        auto expected = std::vector<Entry>(entries.begin(), entries.end());
        std::ranges::stable_sort(
            expected, {}, [](Entry const& entry) { return std::tuple { entry.major, entry.minor }; });
        auto const interruption = FixedInterruption { WalkControl::Continue };
        auto poll = CancellationPoll { interruption };
        REQUIRE(countingSort<Entry>(entries, Keys, poll).has_value());
        CHECK(std::ranges::equal(entries, expected));
    }
}

TEST_CASE("CountingSort.stopsWhenCancelled")
{
    // 100'000 entries: each pass counts each entry twice (its count and its placing) and each key value once
    // on the poll, past an interval (65'536) in every walk over the entries, so that every question it asks
    // is one a Stop ends it at.
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto const entries = scatteredEntries(100'000, memory);
    auto const continuing = FixedInterruption { WalkControl::Continue };
    auto counting = CancellationPoll { continuing };
    auto sorted = entries;
    REQUIRE(countingSort<Entry>(sorted, Keys, counting).has_value());
    auto const questions = continuing.questions();
    CHECK(questions == 6); // 2 passes of 200'007 and 200'050 units
    for (auto const continues: std::views::iota(uint64_t { 0 }, questions))
    {
        INFO("stopped at question " << continues + 1 << " of " << questions);
        auto const interruption = StoppingInterruption { continues };
        auto poll = CancellationPoll { interruption };
        auto stopped = entries;
        auto const outcome = countingSort<Entry>(stopped, Keys, poll);
        REQUIRE_FALSE(outcome.has_value());
        CHECK(outcome.error().code == CompileErrorCode::Cancelled);
        CHECK(interruption.questions() == continues + 1);
    }
}
