// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <memory_resource>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include <isoline/compiler/CancellationPoll.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/intermediate/testing/FixedInterruption.hpp>
#include <isoline/compiler/registerallocation/SpillSlots.hpp>

using isoline::compiler::CancellationPoll;
using isoline::compiler::CompileErrorCode;
using isoline::compiler::intermediate::WalkControl;
using isoline::compiler::intermediate::testing::FixedInterruption;
using isoline::compiler::intermediate::testing::StoppingInterruption;
using isoline::compiler::registerallocation::SlotLifetime;
using isoline::compiler::registerallocation::SlotPacking;
using isoline::compiler::registerallocation::SlotSize;

namespace
{

/// packSpillSlots() of @p lifetimes, never cancelled (Require: it packs them).
[[nodiscard]] SlotPacking packSpillSlots(std::span<SlotLifetime const> lifetimes,
                                         std::pmr::memory_resource& memory)
{
    auto const interruption = FixedInterruption { WalkControl::Continue };
    auto poll = CancellationPoll { interruption };
    auto packing = isoline::compiler::registerallocation::packSpillSlots(lifetimes, poll, memory);
    REQUIRE(packing.has_value());
    return std::move(*packing);
}

/// The most packSpillSlots() may work on @p count lifetimes: one look at the heap's top and a heap
/// operation of at most 2 × log2 comparisons each, O(n log n).
uint64_t bound(uint64_t count)
{
    return count * (1 + (2 * (std::bit_width(count) + 1)));
}

} // namespace

TEST_CASE("SpillSlots.packIntoTheFewestSlots")
{
    auto memory = std::pmr::monotonic_buffer_resource {};
    // [0, 10) [2, 4) [5, 12) [11, 20) [12, 14): never more than two live at once, so two slots, each reused
    // from the one that freed first.
    auto const lifetimes = std::to_array<SlotLifetime>({
        { .start = 0, .end = 10 },
        { .start = 2, .end = 4 },
        { .start = 5, .end = 12 },
        { .start = 11, .end = 20 },
        { .start = 12, .end = 14 },
    });
    auto const packing = packSpillSlots(lifetimes, memory);
    CHECK(packing.slotCount == 2);
    CHECK(packing.slots[0] != packing.slots[1]);
    CHECK(packing.slots[2] == packing.slots[1]); // [2, 4) ended before [5, 12) began
    CHECK(packing.slots[3] == packing.slots[0]); // [0, 10) before [11, 20)
    CHECK(packing.slots[4] == packing.slots[2]); // [5, 12) before [12, 14)
    // Overlapping lifetimes never share a slot.
    for (auto const left: std::views::iota(std::size_t { 0 }, lifetimes.size()))
        for (auto const right: std::views::iota(left + 1, lifetimes.size()))
            if (lifetimes[left].start < lifetimes[right].end && lifetimes[right].start < lifetimes[left].end)
                CHECK(packing.slots[left] != packing.slots[right]);
    CHECK(packSpillSlots({}, memory).slotCount == 0);
}

TEST_CASE("SpillSlots.partnersShareASlotWhereItIsFree")
{
    // A lifetime takes its partner's slot where the partner's is free by its start, though another freed
    // first, whichever of the two is taken first; and never where the two meet. A slot so taken leaves a
    // stale entry in the heap, skipped.
    auto memory = std::pmr::monotonic_buffer_resource {};
    using isoline::compiler::registerallocation::NoSlotPartner;
    auto const lifetimes = std::to_array<SlotLifetime>({
        { .start = 0, .end = 4, .partner = NoSlotPartner },   // 0: X
        { .start = 1, .end = 10, .partner = 3 },              // 1: A, the argument
        { .start = 5, .end = 9, .partner = NoSlotPartner },   // 2: Y, in X's slot
        { .start = 10, .end = 20, .partner = 1 },             // 3: B, A's parameter: A's slot, not Y's
        { .start = 12, .end = 18, .partner = NoSlotPartner }, // 4: Z, Y's slot (A's entry is stale)
        { .start = 15, .end = 25, .partner = 3 },             // 5: B's partner, but B lives on: another slot
        { .start = 30, .end = 35, .partner = 8 },             // 6: Z's slot, offered to 8
        { .start = 36, .end = 39, .partner = NoSlotPartner }, // 7: B's slot, the heap's top
        { .start = 40, .end = 50, .partner = NoSlotPartner }, // 8: names none, but 6 names it: 6's slot
    });
    auto const packing = packSpillSlots(lifetimes, memory);
    CHECK(packing.slots[2] == packing.slots[0]);
    CHECK(packing.slots[3] == packing.slots[1]);
    CHECK(packing.slots[4] == packing.slots[2]);
    CHECK(packing.slots[5] != packing.slots[3]);
    CHECK(packing.slots[6] == packing.slots[4]);
    CHECK(packing.slots[7] == packing.slots[3]);
    CHECK(packing.slots[8] == packing.slots[6]); // not 5's, which the heap would have given
    CHECK(packing.slotCount == 3);
    for (auto const left: std::views::iota(std::size_t { 0 }, lifetimes.size()))
        for (auto const right: std::views::iota(left + 1, lifetimes.size()))
            if (lifetimes[left].start < lifetimes[right].end && lifetimes[right].start < lifetimes[left].end)
                CHECK(packing.slots[left] != packing.slots[right]);
}

TEST_CASE("SpillSlots.aSlotIsKeptForALaterPartner")
{
    // A partner that starts after its lifetime ends has the slot kept for it: a lifetime in between, which
    // would take it from the heap, takes another, and the partner the kept one.
    auto memory = std::pmr::monotonic_buffer_resource {};
    using isoline::compiler::registerallocation::NoSlotPartner;
    auto const lifetimes = std::to_array<SlotLifetime>({
        { .start = 0, .end = 4, .partner = 2 },
        { .start = 5, .end = 9, .partner = NoSlotPartner },
        { .start = 8, .end = 12, .partner = NoSlotPartner },
    });
    auto const packing = packSpillSlots(lifetimes, memory);
    CHECK(packing.slots[2] == packing.slots[0]);
    CHECK(packing.slots[1] != packing.slots[0]);
    CHECK(packing.slotCount == 2);
}

TEST_CASE("SpillSlots.aLoopParameterKeepsItsSlotToTheBackEdge")
{
    // A loop header's parameter, last read mid-loop, is written again by the back edge at the loop's end: an
    // argument of that edge other than its own (spilled by then) taking its slot would make the edge's moves
    // a cycle through the scratch slot. Its own argument shares it, so that the edge moves nothing; a value
    // past the loop takes it from the heap.
    auto memory = std::pmr::monotonic_buffer_resource {};
    using isoline::compiler::registerallocation::NoSlotPartner;
    auto const lifetimes = std::to_array<SlotLifetime>({
        { .start = 0, .end = 10, .partner = 3, .reservedUntil = 40 },             // 0: P, the parameter
        { .start = 0, .end = 12, .partner = NoSlotPartner, .reservedUntil = 40 }, // 1: Q, another one
        { .start = 15, .end = 45, .partner = NoSlotPartner },                     // 2: B, another argument
        { .start = 20, .end = 45, .partner = 0 },                                 // 3: A, P's argument
        { .start = 46, .end = 50, .partner = NoSlotPartner },                     // 4: past the loop
    });
    auto const packing = packSpillSlots(lifetimes, memory);
    CHECK(packing.slots[2] != packing.slots[0]);
    CHECK(packing.slots[2] != packing.slots[1]); // free by 12, but Q's back edge writes it at 40
    CHECK(packing.slots[3] == packing.slots[0]); // P's own argument: the edge's move is onto itself
    CHECK(packing.slots[4] == packing.slots[1]);
    CHECK(packing.slotCount == 3);
}

TEST_CASE("SpillSlots.theHeaviestSlotsSitNearestTheBase")
{
    // Three 8-byte slots, all live at once, the last the hottest and the first the coldest: the hottest takes
    // offset 0, the coldest the last. Two lifetimes sharing a slot add up: the slot of the cold pair past the
    // others outweighs the middle one. The 16-byte slots still come first.
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto const lifetimes = std::to_array<SlotLifetime>({
        { .start = 0, .end = 10, .weight = 1 },                            // 0: the coldest
        { .start = 0, .end = 12, .weight = 64 },                           // 1
        { .start = 0, .end = 20, .weight = 512 },                          // 2: the hottest
        { .start = 10, .end = 20, .weight = 64 },                          // 3: takes 0's slot (1 + 64)
        { .start = 0, .end = 20, .size = SlotSize::Bytes16, .weight = 0 }, // 4: a v128, cold
    });
    auto const packing = packSpillSlots(lifetimes, memory);
    CHECK(packing.offsets[4] == 0);
    CHECK(packing.offsets[2] == 16);
    CHECK(packing.offsets[3] == packing.offsets[0]);
    CHECK(packing.offsets[0] == 24);
    CHECK(packing.offsets[1] == 32);
    CHECK(packing.bytes == 40);
}

TEST_CASE("SpillSlots.workIsNLogN")
{
    // The crafted worst cases, counted rather than timed: n lifetimes live at once (a new slot each, a push
    // onto a heap of all of them), and a staircase where each reuses the slot the one before freed (a pop and
    // a push each). First-fit packing looks at every slot for the first and is quadratic there.
    auto memory = std::pmr::monotonic_buffer_resource {};
    for (auto const count: { 1'000U, 4'000U, 50'000U })
    {
        auto overlapping = std::vector<SlotLifetime> {};
        auto staircase = std::vector<SlotLifetime> {};
        for (auto const index: std::views::iota(0U, count))
        {
            overlapping.push_back(SlotLifetime { .start = index, .end = 2 * count });
            staircase.push_back(SlotLifetime { .start = 2 * index, .end = (2 * index) + 3 });
        }
        auto const wide = packSpillSlots(overlapping, memory);
        CHECK(wide.slotCount == count);
        CHECK(wide.steps <= bound(count));
        auto const narrow = packSpillSlots(staircase, memory);
        CHECK(narrow.slotCount == 2);
        CHECK(narrow.steps <= bound(count));
    }
}

TEST_CASE("SpillSlots.sixteenByteSlotsDoNotOverlap")
{
    // A v128's slot is 16 bytes (P5b Decision D4), and never shares bytes with a word's: interleaved sizes,
    // live together or one after another, take disjoint bytes wherever their lifetimes meet. The 16-byte
    // slots lie first, each at a multiple of 16; the packing stays O(n log n) and gives the same answer every
    // time.
    auto memory = std::pmr::monotonic_buffer_resource {};
    constexpr auto Count = 4'000U;
    auto lifetimes = std::vector<SlotLifetime> {};
    for (auto const index: std::views::iota(0U, Count))
    {
        auto const size = index % 2 == 0 ? SlotSize::Bytes16 : SlotSize::Bytes8;
        // A third live at once to the end, the rest a staircase: some slots are reused, others not.
        auto const end = index % 3 == 0 ? 2 * Count : (2 * index) + 3;
        // Partners across sizes are none: a word never takes a v128's slot. A partner of its own size,
        // index - 2, is given by its index among all, and taken by its position among its size's.
        auto const partner =
            index > 2 ? index - 1 - ((index % 4) / 2) : isoline::compiler::registerallocation::NoSlotPartner;
        lifetimes.push_back(
            SlotLifetime { .start = 2 * index, .end = end, .partner = partner, .size = size });
    }
    auto const packing = packSpillSlots(lifetimes, memory);
    CHECK(packing.steps <= bound(Count));
    auto const bytesOf = [](SlotSize size) {
        return size == SlotSize::Bytes16 ? 16U : 8U;
    };
    auto sixteens = uint64_t { 0 };
    auto eights = uint64_t { 0 };
    for (auto const index: std::views::iota(0U, Count))
    {
        auto const offset = uint64_t { packing.offsets[index] };
        CHECK(offset % bytesOf(lifetimes[index].size) == 0);
        CHECK(offset + bytesOf(lifetimes[index].size) <= packing.bytes);
        if (lifetimes[index].size == SlotSize::Bytes16)
            sixteens = std::max(sixteens, offset + 16);
        else
            eights = std::max(eights, offset + 8);
    }
    // A staircase lifetime whose same-size partner is a staircase one too takes the partner's slot: the
    // partner ended before it starts, and nothing of its size started between.
    auto shared = 0U;
    for (auto const index: std::views::iota(3U, Count))
    {
        auto const partner = lifetimes[index].partner;
        if (lifetimes[partner].size != lifetimes[index].size || index % 3 == 0 || partner % 3 == 0)
            continue;
        CHECK(packing.offsets[index] == packing.offsets[partner]);
        ++shared;
    }
    CHECK(shared > Count / 8);
    // Every 16-byte slot lies below every 8-byte one.
    for (auto const index: std::views::iota(0U, Count))
        if (lifetimes[index].size == SlotSize::Bytes8)
            CHECK(packing.offsets[index] >= sixteens);
    CHECK(packing.bytes == eights);
    // Wherever two lifetimes meet, their bytes are disjoint; checked against the latest ones only, as the
    // lifetimes start in order.
    auto const meet = [&](uint32_t left, uint32_t right) {
        return lifetimes[left].start < lifetimes[right].end && lifetimes[right].start < lifetimes[left].end;
    };
    auto const overlap = [&](uint32_t left, uint32_t right) {
        auto const leftEnd = packing.offsets[left] + bytesOf(lifetimes[left].size);
        auto const rightEnd = packing.offsets[right] + bytesOf(lifetimes[right].size);
        return packing.offsets[left] < rightEnd && packing.offsets[right] < leftEnd;
    };
    auto clashes = 0U;
    for (auto const right: std::views::iota(1U, Count))
        for (auto const left: std::views::iota(right > 64 ? right - 64 : 0U, right))
            if (meet(left, right) && overlap(left, right))
                ++clashes;
    for (auto const left: std::views::iota(0U, Count))
        if (left % 3 == 0)
            for (auto const right: std::views::iota(left + 1, Count))
                if (meet(left, right) && overlap(left, right))
                    ++clashes;
    CHECK(clashes == 0);
    // Deterministic: the same lifetimes pack the same way.
    auto const again = packSpillSlots(lifetimes, memory);
    CHECK(std::ranges::equal(again.offsets, packing.offsets));
    CHECK(std::ranges::equal(again.slots, packing.slots));
    CHECK(again.bytes == packing.bytes);
}

TEST_CASE("SpillSlots.stopsWhenCancelled")
{
    // 200'000 lifetimes: the count by start and the packing past an interval of the poll each, so that a Stop
    // answered to each of its questions in turn stops it there, the packing's included.
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto lifetimes = std::vector<SlotLifetime> {};
    for (auto const index: std::views::iota(0U, 200'000U))
        lifetimes.push_back(
            SlotLifetime { .start = 2 * (200'000 - index), .end = (2 * (200'000 - index)) + 3 });
    auto const finished = FixedInterruption { WalkControl::Continue };
    auto finishing = CancellationPoll { finished };
    REQUIRE(isoline::compiler::registerallocation::packSpillSlots(lifetimes, finishing, memory).has_value());
    for (auto const continues: std::views::iota(uint64_t { 0 }, finished.questions()))
    {
        INFO("stopped at question " << continues + 1);
        auto const interruption = StoppingInterruption { continues };
        auto poll = CancellationPoll { interruption };
        auto const packing = isoline::compiler::registerallocation::packSpillSlots(lifetimes, poll, memory);
        REQUIRE_FALSE(packing.has_value());
        CHECK(packing.error().code == CompileErrorCode::Cancelled);
        CHECK(interruption.questions() == continues + 1);
    }
    CHECK(packSpillSlots(lifetimes, memory).slotCount == 2);
}
