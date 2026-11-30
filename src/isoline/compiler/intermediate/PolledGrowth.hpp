// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <cstddef>
#include <memory_resource>
#include <ranges>
#include <type_traits>
#include <utility>
#include <vector>

#include <isoline/compiler/intermediate/Interruption.hpp>

namespace isoline::compiler::intermediate
{

/// How a pool grows ahead of its appends (growAhead()): once less than 1/aheadDivisor of its capacity is
/// free, it moves to a buffer of growthFactor times that capacity, its elements copied chunkElements at a
/// time.
struct PoolGrowth
{
    std::size_t aheadDivisor = 0;  ///< Grow once fewer than capacity / aheadDivisor elements are free.
    std::size_t growthFactor = 0;  ///< The new capacity, as a multiple of the old one.
    std::size_t chunkElements = 0; ///< The elements copied between two polls' counts.
};

/// Every growing pool's growth: ahead by a sixteenth, doubling as std::vector does, copied an interruption
/// interval of elements at a time. A sixteenth ahead means that only an append of more than a sixteenth of a
/// pool's capacity grows it unpolled: at the sizes whose copy takes long (millions of elements) no single
/// instruction appends that many.
inline constexpr auto DefaultPoolGrowth = PoolGrowth {
    .aheadDivisor = 16,
    .growthFactor = 2,
    .chunkElements = DefaultInterruptionInterval,
};

/// Grows @p pool ahead of its appends, polled (P5 Task 19): once it is nearly full
/// (PoolGrowth::aheadDivisor), it moves to a buffer of twice its capacity from the same memory, copied a
/// chunk at a time, each chunk's elements counted as steps on @p poll; and the old buffer, freed, counts as
/// its elements' steps too. So a pool of a hundred million elements grows as cancellably as any other work of
/// the compile, where std::vector's own growth is one copy and one free, unpolled, as long as the pool. A
/// Stop leaves @p pool as it was.
/// @param pool What grows; its elements copied, so that a Stop leaves it whole.
/// @param poll Counts the copy and the free.
/// @param growth How far ahead, and by how much.
/// @return Continue; or Stop once a question asked during the growth was answered so.
template <typename T>
[[nodiscard]] WalkControl growAhead(std::pmr::vector<T>& pool,
                                    InterruptionPoll& poll,
                                    PoolGrowth const& growth = DefaultPoolGrowth)
{
    static_assert(std::is_nothrow_copy_constructible_v<T>, "a pool grows by copying its elements");
    auto const capacity = pool.capacity();
    if ((capacity - pool.size()) * growth.aheadDivisor >= capacity)
        return WalkControl::Continue;
    auto grown = std::pmr::vector<T> { pool.get_allocator() };
    grown.reserve(capacity * growth.growthFactor);
    auto const chunks = (pool.size() + growth.chunkElements - 1) / growth.chunkElements;
    for (auto const chunk: std::views::iota(std::size_t { 0 }, chunks))
    {
        auto const begin = chunk * growth.chunkElements;
        auto const count = std::min(growth.chunkElements, pool.size() - begin);
        grown.insert(grown.end(),
                     pool.begin() + static_cast<std::ptrdiff_t>(begin),
                     pool.begin() + static_cast<std::ptrdiff_t>(begin + count));
        if (poll.take(count) == WalkControl::Stop)
            return WalkControl::Stop;
    }
    auto const freed = pool.size();
    {
        auto const outgrown = std::exchange(pool, std::move(grown)); // given back at the end of this scope
    }
    return poll.take(freed);
}

/// Gives @p pool's memory back, its elements counted as steps on @p poll after: so that a phase that frees
/// pools of millions, one after another, asks between them (P5 Task 19).
/// @param pool What is freed; empty after.
/// @param poll Counts the free.
/// @return Continue; or Stop once the question asked after the free was answered so.
template <typename T>
[[nodiscard]] WalkControl giveBack(std::pmr::vector<T>& pool, InterruptionPoll& poll)
{
    auto const freed = pool.size();
    {
        auto const gone = std::move(pool); // given back at the end of this scope
    }
    return poll.take(freed);
}

} // namespace isoline::compiler::intermediate
