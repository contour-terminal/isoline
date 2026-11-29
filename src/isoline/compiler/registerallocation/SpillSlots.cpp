// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/registerallocation/SpillSlots.hpp>

#include <algorithm>
#include <ranges>
#include <utility>

#include <isoline/compiler/CountingSort.hpp>

namespace isoline::compiler::registerallocation
{

std::expected<SlotPacking, CompileError> packSpillSlots(std::span<SlotLifetime const> lifetimes,
                                                        CancellationPoll& poll,
                                                        std::pmr::memory_resource& memory)
{
    auto result = SlotPacking { .slots = std::pmr::vector<uint32_t>(lifetimes.size(), 0, &memory) };
    // (start, index), in index order: a count by start leaves each start's in index order.
    using Keyed = std::pair<uint32_t, uint32_t>;
    auto order = std::pmr::vector<Keyed> { &memory };
    order.reserve(lifetimes.size());
    auto starts = uint64_t { 0 };
    for (auto const index: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(lifetimes.size())))
    {
        if (auto polled = poll.step(1); !polled)
            return std::unexpected { polled.error() };
        order.emplace_back(lifetimes[index].start, index);
        starts = std::max(starts, uint64_t { lifetimes[index].start } + 1);
    }
    if (auto sorted = countingSort<Keyed>(
            order, { { .count = starts, .of = [](Keyed const& entry) { return entry.first; } } }, poll);
        !sorted)
        return std::unexpected { sorted.error() };

    // (free from, slot): a min-heap, its comparisons counted as the work.
    auto freeAt = std::pmr::vector<std::pair<uint32_t, uint32_t>> { &memory };
    freeAt.reserve(lifetimes.size());
    auto const later = [&](auto const& left, auto const& right) {
        ++result.steps;
        return left > right;
    };
    for (auto const& [start, index]: order)
    {
        if (auto polled = poll.step(1); !polled)
            return std::unexpected { polled.error() };
        auto const& lifetime = lifetimes[index];
        ++result.steps; // the one slot candidate looked at: the heap's top
        auto slot = result.slotCount;
        if (!freeAt.empty() && freeAt.front().first <= lifetime.start)
        {
            std::ranges::pop_heap(freeAt, later);
            slot = freeAt.back().second;
            freeAt.pop_back();
        }
        else
            ++result.slotCount;
        result.slots[index] = slot;
        freeAt.emplace_back(lifetime.end, slot);
        std::ranges::push_heap(freeAt, later);
    }
    return result;
}

} // namespace isoline::compiler::registerallocation
