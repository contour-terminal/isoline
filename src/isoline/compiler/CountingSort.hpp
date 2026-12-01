// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Assert.hpp>

#include <cstdint>
#include <expected>
#include <initializer_list>
#include <limits>
#include <memory_resource>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include <isoline/compiler/CancellationPoll.hpp>
#include <isoline/compiler/CompileError.hpp>

namespace isoline::compiler
{

/// One key of a countingSort(): the count its values lie below, and how an entry gives its value.
template <typename Entry>
struct CountingKey
{
    uint64_t count = 0;                     ///< Every entry's value lies below it.
    uint32_t (*of)(Entry const&) = nullptr; ///< The entry's value.
};

/// Orders @p entries by @p keys, the first the most significant, stably: entries equal in every key keep the
/// order they came in. A counting sort per key, the least significant first (a radix sort): in time linear in
/// the entries and the keys' counts, with no comparison, so in the same order with every standard library,
/// and polled throughout, each entry a pass looks at and each key value it sums counted as a unit of work on
/// @p poll (P5 Task 18: an unpolled sort of millions takes longer than a cancellation may). Each pass
/// allocates, from the entries' own memory, a counter per key value and the entries' new places, and gives
/// the old ones back before the next pass.
/// @param entries What is ordered (Require: fewer than 2^32).
/// @param keys The keys, most significant first (Require: every entry's value of each lies below its count).
/// @param poll The compile's cancellation, asked as the passes work.
/// @return Nothing; or Cancelled, the entries then in no particular order.
template <typename Entry>
[[nodiscard]] std::expected<void, CompileError> countingSort(std::pmr::vector<Entry>& entries,
                                                             std::span<CountingKey<Entry> const> keys,
                                                             CancellationPoll& poll)
{
    Require(entries.size() < std::numeric_limits<uint32_t>::max());
    if (entries.size() < 2)
        return {};
    auto* const memory = entries.get_allocator().resource();
    for (auto const& key: keys | std::views::reverse)
    {
        // next[value] is where the next entry of that value goes: counted one up, then summed.
        auto next = std::pmr::vector<uint32_t>(key.count + 1, 0, memory);
        for (auto const& entry: entries)
        {
            if (auto polled = poll.step(1); !polled)
                return polled;
            auto const value = key.of(entry);
            Require(value < key.count);
            ++next[std::size_t { value } + 1];
        }
        for (auto const value: std::views::iota(uint64_t { 0 }, key.count))
        {
            if (auto polled = poll.step(1); !polled)
                return polled;
            next[value + 1] += next[value];
        }
        auto placed = std::pmr::vector<Entry>(entries.size(), Entry {}, memory);
        for (auto const& entry: entries)
        {
            if (auto polled = poll.step(1); !polled)
                return polled;
            placed[next[key.of(entry)]++] = entry;
        }
        entries = std::move(placed);
    }
    return {};
}

/// countingSort() by @p keys, as a list.
template <typename Entry>
[[nodiscard]] std::expected<void, CompileError> countingSort(std::pmr::vector<Entry>& entries,
                                                             std::initializer_list<CountingKey<Entry>> keys,
                                                             CancellationPoll& poll)
{
    return countingSort(entries, std::span<CountingKey<Entry> const> { keys.begin(), keys.size() }, poll);
}

} // namespace isoline::compiler
