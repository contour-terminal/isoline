// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/registerallocation/SpillSlots.hpp>

#include <algorithm>
#include <functional>
#include <limits>
#include <ranges>
#include <tuple>
#include <utility>

#include <isoline/compiler/CountingSort.hpp>

namespace isoline::compiler::registerallocation
{

namespace
{
    /// packSpillSlots() of lifetimes of one size, whose partners are among them: their slots' indices, the
    /// slot count and the work; the offsets are the caller's.
    [[nodiscard]] std::expected<SlotPacking, CompileError> packOneSize(
        std::span<SlotLifetime const> lifetimes, CancellationPoll& poll, std::pmr::memory_resource& memory)
    {
        auto result =
            SlotPacking { .slots = std::pmr::vector<uint32_t>(lifetimes.size(), NoSlotPartner, &memory),
                          .offsets = std::pmr::vector<uint32_t> { &memory } };
        // Whether a lifetime is a partner's, or has one: of those starting together, these are taken first,
        // so that one with neither does not take from the heap the slot a partner offers one of them.
        auto linked = std::pmr::vector<uint8_t>(lifetimes.size(), 0, &memory);
        for (auto const index: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(lifetimes.size())))
        {
            if (auto polled = poll.step(1); !polled)
                return std::unexpected { polled.error() };
            if (auto const partner = lifetimes[index].partner; partner < lifetimes.size())
            {
                linked[index] = 1;
                linked[partner] = 1;
            }
        }
        // (start, index), by start, the linked first, then in index order: a count by key leaves each key's
        // in index order.
        struct Keyed
        {
            uint32_t start = 0;
            uint32_t unlinked = 0; ///< 0 for a linked lifetime, 1 for another.
            uint32_t index = 0;
        };
        auto order = std::pmr::vector<Keyed> { &memory };
        order.reserve(lifetimes.size());
        auto starts = uint64_t { 0 };
        for (auto const index: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(lifetimes.size())))
        {
            if (auto polled = poll.step(1); !polled)
                return std::unexpected { polled.error() };
            order.push_back(
                Keyed { .start = lifetimes[index].start, .unlinked = 1U - linked[index], .index = index });
            starts = std::max(starts, uint64_t { lifetimes[index].start } + 1);
        }
        if (auto sorted = countingSort<Keyed>(
                order,
                { { .count = starts, .of = [](Keyed const& entry) { return entry.start; } },
                  { .count = 2, .of = [](Keyed const& entry) { return entry.unlinked; } } },
                poll);
            !sorted)
            return std::unexpected { sorted.error() };

        // (free from, slot, generation): a min-heap, its comparisons counted as the work. Each time a slot is
        // taken or given back its generation moves on, so that an entry of an older one is stale, skipped
        // when it comes up: a slot has one live entry at most, or none while it is kept for a partner.
        using Free = std::tuple<uint32_t, uint32_t, uint32_t>;
        auto freeAt = std::pmr::vector<Free> { &memory };
        freeAt.reserve(2 * lifetimes.size());
        auto slotFreeAt = std::pmr::vector<uint32_t> { &memory }; // per slot, when its last lifetime ends
        // per slot, when its last lifetime's reservation ends: when a lifetime other than its partner may
        // take it
        auto slotReservedUntil = std::pmr::vector<uint32_t> { &memory };
        auto generations = std::pmr::vector<uint32_t> { &memory }; // per slot, its live entry's generation
        auto kept =
            std::pmr::vector<uint32_t>(lifetimes.size(), NoSlotPartner, &memory); // per lifetime, its slot
        auto const later = [&](Free const& left, Free const& right) {
            ++result.steps;
            return left > right;
        };
        auto const popTop = [&] {
            std::ranges::pop_heap(freeAt, later);
            auto const slot = std::get<1>(freeAt.back());
            freeAt.pop_back();
            return slot;
        };
        // Gives @p slot back to the heap, free from its last lifetime's end.
        auto const release = [&](uint32_t slot) {
            freeAt.emplace_back(
                std::max(slotFreeAt[slot], slotReservedUntil[slot]), slot, ++generations[slot]);
            std::ranges::push_heap(freeAt, later);
        };
        auto const isPlaced = [&](uint32_t index) {
            return result.slots[index] != NoSlotPartner;
        };
        for (auto const& [start, unlinked, index]: order)
        {
            if (auto polled = poll.step(1); !polled)
                return std::unexpected { polled.error() };
            auto const& lifetime = lifetimes[index];
            ++result
                  .steps; // the one slot candidate looked at: the partner's, the one kept for it, or the top
            while (!freeAt.empty() && std::get<2>(freeAt.front()) != generations[std::get<1>(freeAt.front())])
                popTop(); // stale: each entry is pushed once, so popped at most once
            auto const partner = lifetime.partner < lifetimes.size() ? lifetime.partner : NoSlotPartner;
            auto const isFreeBy = [&](uint32_t slot) {
                return slot != NoSlotPartner && slotFreeAt[slot] <= lifetime.start;
            };
            auto const partners =
                partner != NoSlotPartner && isPlaced(partner) ? result.slots[partner] : NoSlotPartner;
            auto slot = result.slotCount;
            if (isFreeBy(partners))
                slot = partners;
            else if (isFreeBy(kept[index]))
                slot = kept[index];
            else if (!freeAt.empty() && std::get<0>(freeAt.front()) <= lifetime.start)
                slot = popTop();
            else
            {
                ++result.slotCount;
                slotFreeAt.push_back(0);
                slotReservedUntil.push_back(0);
                generations.push_back(0);
            }
            if (kept[index] != NoSlotPartner && kept[index] != slot)
                release(kept[index]); // kept for it, but not taken
            result.slots[index] = slot;
            slotFreeAt[slot] = lifetime.end;
            slotReservedUntil[slot] = slot == partners
                                          ? std::max(slotReservedUntil[slot], lifetime.reservedUntil)
                                          : lifetime.reservedUntil;
            ++generations[slot];
            // A partner that starts after it ends has its slot kept for it, out of the heap, so that no
            // lifetime in between takes it; else the slot goes back to the heap.
            if (partner != NoSlotPartner && !isPlaced(partner) && lifetimes[partner].start >= lifetime.end)
            {
                if (kept[partner] != NoSlotPartner)
                    release(kept[partner]); // another kept one for it: the later offer stands
                kept[partner] = slot;
            }
            else
                release(slot);
        }
        return result;
    }
} // namespace

std::expected<SlotPacking, CompileError> packSpillSlots(std::span<SlotLifetime const> lifetimes,
                                                        CancellationPoll& poll,
                                                        std::pmr::memory_resource& memory)
{
    auto result = SlotPacking { .slots = std::pmr::vector<uint32_t>(lifetimes.size(), 0, &memory),
                                .offsets = std::pmr::vector<uint32_t>(lifetimes.size(), 0, &memory) };
    // Per lifetime, its index among those of its size: what a partner's index becomes there.
    auto positions = std::pmr::vector<uint32_t>(lifetimes.size(), NoSlotPartner, &memory);
    auto members = std::pmr::vector<uint32_t> { &memory };
    auto group = std::pmr::vector<SlotLifetime> { &memory };
    for (auto const& row: SlotSizeTable)
    {
        members.clear();
        group.clear();
        for (auto const index: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(lifetimes.size())))
        {
            if (auto polled = poll.step(1); !polled)
                return std::unexpected { polled.error() };
            if (lifetimes[index].size != row.size)
                continue;
            positions[index] = static_cast<uint32_t>(members.size());
            members.push_back(index);
        }
        if (members.empty())
            continue;
        for (auto const index: members)
        {
            auto lifetime = lifetimes[index];
            auto const partner = lifetime.partner;
            lifetime.partner = partner < lifetimes.size() && lifetimes[partner].size == row.size
                                   ? positions[partner]
                                   : NoSlotPartner;
            group.push_back(lifetime);
        }
        auto packed = packOneSize(group, poll, memory);
        if (!packed)
            return std::unexpected { packed.error() };
        // Each slot's rank by the weight of its lifetimes, the heaviest first, ties by slot.
        auto weights = std::pmr::vector<uint64_t>(packed->slotCount, 0, &memory);
        for (auto const position: std::views::iota(std::size_t { 0 }, members.size()))
            weights[packed->slots[position]] += lifetimes[members[position]].weight;
        auto order = std::pmr::vector<uint32_t>(packed->slotCount, 0, &memory);
        std::ranges::copy(std::views::iota(uint32_t { 0 }, packed->slotCount), order.begin());
        std::ranges::stable_sort(
            order, std::ranges::greater {}, [&](uint32_t slot) { return weights[slot]; });
        auto ranks = std::pmr::vector<uint32_t>(packed->slotCount, 0, &memory);
        for (auto const rank: std::views::iota(uint32_t { 0 }, packed->slotCount))
            ranks[order[rank]] = rank;
        if (auto polled = poll.step(packed->slotCount); !polled)
            return std::unexpected { polled.error() };
        for (auto const position: std::views::iota(std::size_t { 0 }, members.size()))
        {
            auto const slot = ranks[packed->slots[position]];
            auto const offset = result.bytes + (uint64_t { slot } * row.bytes);
            if (offset > std::numeric_limits<uint32_t>::max())
                // uncovered-begin(spill-offset-beyond-u32)
                return std::unexpected { CompileError { .code = CompileErrorCode::FrameTooLarge,
                                                        .requested = offset,
                                                        .limit = std::numeric_limits<uint32_t>::max() } };
            // uncovered-end(spill-offset-beyond-u32)
            result.slots[members[position]] = result.slotCount + slot;
            result.offsets[members[position]] = static_cast<uint32_t>(offset);
        }
        result.slotCount += packed->slotCount;
        result.bytes += uint64_t { packed->slotCount } * row.bytes;
        result.steps += packed->steps;
    }
    return result;
}

} // namespace isoline::compiler::registerallocation
