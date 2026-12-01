// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <memory_resource>
#include <ranges>
#include <utility>
#include <vector>

#include <isoline/compiler/intermediate/PolledGrowth.hpp>
#include <isoline/compiler/intermediate/testing/FixedInterruption.hpp>

using isoline::compiler::intermediate::growAhead;
using isoline::compiler::intermediate::InterruptionPoll;
using isoline::compiler::intermediate::PoolGrowth;
using isoline::compiler::intermediate::WalkControl;
using isoline::compiler::intermediate::testing::StoppingInterruption;

namespace
{

/// Chunks of 8 elements, so that a small pool's growth takes several of them.
constexpr auto SmallChunks = PoolGrowth { .aheadDivisor = 16, .growthFactor = 2, .chunkElements = 8 };

/// A pool of capacity 64 holding 0, 1, …, @p size − 1.
[[nodiscard]] std::pmr::vector<uint32_t> poolOf(uint32_t size)
{
    auto pool = std::pmr::vector<uint32_t> {};
    pool.reserve(64);
    for (auto const value: std::views::iota(uint32_t { 0 }, size))
        pool.push_back(value);
    return pool;
}

} // namespace

TEST_CASE("PolledGrowth.growsOnceLessThanASixteenthIsFree")
{
    // 61 of 64: 3 free, under a sixteenth (4): it doubles, its elements kept. 60 of 64 leaves 4: it stays.
    for (auto const& [size, capacity]: { std::pair { 60U, 64U }, std::pair { 61U, 128U } })
    {
        INFO(size << " of 64");
        auto pool = poolOf(size);
        auto const interruption = StoppingInterruption { 1'000, 1 };
        auto poll = InterruptionPoll { &interruption };
        CHECK(growAhead(pool, poll, SmallChunks) == WalkControl::Continue);
        CHECK(pool.capacity() == capacity);
        CHECK(std::ranges::equal(pool, std::views::iota(uint32_t { 0 }, size)));
    }
}

TEST_CASE("PolledGrowth.countsTheCopyAndTheFree")
{
    // 61 elements in chunks of 8: 8 questions while copying, one after the free.
    auto pool = poolOf(61);
    auto const interruption = StoppingInterruption { 1'000, 1 };
    auto poll = InterruptionPoll { &interruption };
    REQUIRE(growAhead(pool, poll, SmallChunks) == WalkControl::Continue);
    CHECK(interruption.questions() == 9);
}

TEST_CASE("PolledGrowth.aStopLeavesThePoolWhole")
{
    // A Stop at each of the growth's questions while copying: the pool keeps its buffer and its elements.
    for (auto const continues: std::views::iota(uint64_t { 0 }, uint64_t { 8 }))
    {
        INFO("stopped at question " << continues + 1);
        auto pool = poolOf(61);
        auto const* const buffer = pool.data();
        auto const interruption = StoppingInterruption { continues, 1 };
        auto poll = InterruptionPoll { &interruption };
        CHECK(growAhead(pool, poll, SmallChunks) == WalkControl::Stop);
        CHECK(interruption.questions() == continues + 1);
        CHECK(pool.data() == buffer);
        CHECK(pool.capacity() == 64);
        CHECK(std::ranges::equal(pool, std::views::iota(uint32_t { 0 }, uint32_t { 61 })));
    }
}
