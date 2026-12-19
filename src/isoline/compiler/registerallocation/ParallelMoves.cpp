// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/registerallocation/ParallelMoves.hpp>

#include <core/Assert.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <ranges>
#include <utility>

namespace isoline::compiler::registerallocation
{

using machine::LocationKind;

namespace
{
    /// No place, no move.
    constexpr auto None = std::numeric_limits<uint32_t>::max();

    /// A key per place, totally ordered: a slot is one place whatever class it holds, a register is one of
    /// its class.
    [[nodiscard]] uint64_t placeOf(Location const& location) noexcept
    {
        auto const registerClass =
            location.kind == LocationKind::Register ? static_cast<uint64_t>(location.registerClass) : 0;
        return (static_cast<uint64_t>(location.kind) << 40U) | (registerClass << 32U) | location.index;
    }

    /// @p place holding the value @p value holds: of its width, and a slot of its class. A register keeps its
    /// own: a Float register carrying a General word across a cycle stays that Float register (#42), its
    /// number one of its own file's.
    [[nodiscard]] Location as(Location place, Location const& value) noexcept
    {
        if (place.kind != LocationKind::Register)
            place.registerClass = value.registerClass;
        place.width = value.width;
        return place;
    }

    /// The places the moves name, numbered densely in key order.
    class Places
    {
      public:
        Places(std::span<Move const> moves, Location scratch, std::pmr::memory_resource& memory):
            _keys { &memory }
        {
            _keys.reserve((moves.size() * 2) + 1);
            for (auto const& move: moves)
            {
                _keys.push_back(placeOf(move.from));
                _keys.push_back(placeOf(move.to));
            }
            _keys.push_back(placeOf(scratch));
            std::ranges::sort(_keys);
            auto const repeats = std::ranges::unique(_keys);
            _keys.erase(repeats.begin(), repeats.end());
        }

        [[nodiscard]] uint32_t of(Location const& location) const noexcept
        {
            auto const found = std::ranges::lower_bound(_keys, placeOf(location));
            return static_cast<uint32_t>(found - _keys.begin());
        }

        [[nodiscard]] uint32_t count() const noexcept { return static_cast<uint32_t>(_keys.size()); }

      private:
        std::pmr::vector<uint64_t> _keys;
    };

    /// The move to break a cycle at, in the cycle of pending move @p first (only cycles are left): one whose
    /// destination and whose reader's destination are both registers, so that the save is a store and the
    /// restore a load, not a move from one slot to another; else, where the cycle goes through a register
    /// (@p scratch), one whose reader's destination is a register, so that the restore is a register move and
    /// the save a load: no store from the carrier, which a Float carrier's would be, and Zen 5 forwards a
    /// store from an XMM register to a later General load slowly (#42: chacha20's rounds loop); else
    /// @p first.
    /// @param readerOf The pending move that reads a move's destination: in a cycle, every one has one.
    template <typename ReaderOf>
    [[nodiscard]] uint32_t moveToBreak(uint32_t first,
                                       std::span<Move const> pending,
                                       Location scratch,
                                       ReaderOf const& readerOf)
    {
        auto const isRegister = [&](uint32_t index) {
            return pending[index].to.kind == LocationKind::Register;
        };
        auto readerInRegister = std::optional<uint32_t> {};
        auto current = first;
        for ([[maybe_unused]] auto const step: std::views::iota(std::size_t { 0 }, pending.size()))
        {
            auto const next = readerOf(current); // one in a cycle: every place left is read once
            if (isRegister(current) && isRegister(next))
                return current;
            if (!readerInRegister && isRegister(next))
                readerInRegister = current;
            if (next == first)
                break;
            current = next;
        }
        return scratch.kind == LocationKind::Register && readerInRegister ? *readerInRegister : first;
    }
} // namespace

std::pmr::vector<Move> sequentializeParallelMoves(std::span<Move const> moves,
                                                  Location scratch,
                                                  std::pmr::memory_resource& memory)
{
    Require(scratch.kind != LocationKind::None);
    auto result = std::pmr::vector<Move> { &memory };
    auto pending = std::pmr::vector<Move> { &memory };
    pending.reserve(moves.size());
    for (auto const& move: moves)
    {
        Require(move.from.kind != LocationKind::None && move.to.kind != LocationKind::None);
        Require(!move.from.samePlace(scratch) && !move.to.samePlace(scratch));
        if (!move.from.samePlace(move.to))
            pending.push_back(move);
    }
    if (pending.empty())
        return result;
    result.reserve(pending.size() + (pending.size() / 2) + 1);

    auto const places = Places { pending, scratch, memory };
    auto const scratchPlace = places.of(scratch);
    auto const count = static_cast<uint32_t>(pending.size());
    auto source = std::pmr::vector<uint32_t>(count, None, &memory); ///< Per move, the place it reads now.
    auto readers = std::pmr::vector<uint32_t>(places.count(), 0, &memory);
    auto writer = std::pmr::vector<uint32_t>(places.count(), None, &memory); ///< Per place, its pending move.
    for (auto const index: std::views::iota(uint32_t { 0 }, count))
    {
        source[index] = places.of(pending[index].from);
        ++readers[source[index]];
        auto const destination = places.of(pending[index].to);
        Require(writer[destination] == None); // every destination is a different place
        writer[destination] = index;
    }
    // Per place, the moves reading it, for the rewrite when a cycle is broken.
    auto readerBegin = std::pmr::vector<uint32_t>(places.count() + 1, 0, &memory);
    for (auto const place: source)
        ++readerBegin[place + 1];
    for (auto const place: std::views::iota(uint32_t { 0 }, places.count()))
        readerBegin[place + 1] += readerBegin[place];
    auto readerList = std::pmr::vector<uint32_t>(count, 0, &memory);
    {
        auto fill = std::pmr::vector<uint32_t>(readerBegin.begin(), readerBegin.end() - 1, &memory);
        for (auto const index: std::views::iota(uint32_t { 0 }, count))
            readerList[fill[source[index]]++] = index;
    }

    auto done = std::pmr::vector<uint8_t>(count, 0, &memory);
    auto ready = std::pmr::vector<uint32_t> { &memory };
    for (auto const index: std::views::iota(uint32_t { 0 }, count) | std::views::reverse)
        if (readers[places.of(pending[index].to)] == 0)
            ready.push_back(index);
    auto left = count;
    auto cursor = uint32_t { 0 }; ///< No move below it is pending.
    auto scratchReaders = uint32_t { 0 };
    while (left != 0)
    {
        if (ready.empty())
        {
            // Only cycles are left (and what hangs off them is drained): in the cycle of the lowest pending
            // move, save one move's destination, and let its reader read the copy. Where one can, the move
            // whose destination and whose reader's destination are both registers: the save is then a store
            // and the restore a load, not a move from one slot to another (a push and a pop of memory
            // operands on x86-64, an rsp change between the frame's slots and a store-to-load hop more).
            Require(scratchReaders == 0);
            while (done[cursor] != 0)
                ++cursor;
            auto const chosen = moveToBreak(cursor, pending, scratch, [&](uint32_t index) {
                auto const place = places.of(pending[index].to);
                auto const readers = std::span { readerList }.subspan(
                    readerBegin[place], readerBegin[place + 1] - readerBegin[place]);
                // No reader reads the scratch yet (scratchReaders is 0): a pending one still reads the place.
                auto const found =
                    std::ranges::find_if(readers, [&](uint32_t reader) { return done[reader] == 0; });
                Require(found != readers.end());
                return *found;
            });
            auto const& broken = pending[chosen];
            auto const saved = places.of(broken.to);
            auto const savedReaders = std::span { readerList }.subspan(
                readerBegin[saved], readerBegin[saved + 1] - readerBegin[saved]);
            // The save keeps the value the place holds now, as its reader reads it: of its class and width,
            // not of the value the broken move brings there. A v128 in v0 that an f64 replaces is saved
            // whole, or its reader's restore reads stale bytes into its high lanes. The place has exactly one
            // pending reader: with nothing ready, every pending move's destination is read by a pending move,
            // and as each place is written once, the pending moves are disjoint cycles.
            auto const pendingReader = std::ranges::find_if(savedReaders, [&](uint32_t candidate) {
                return done[candidate] == 0 && source[candidate] == saved;
            });
            Require(pendingReader != savedReaders.end()); // in a cycle, the place has a pending reader
            auto const held = pending[*pendingReader].from;
            result.push_back(Move { .from = held, .to = as(scratch, held) });
            for (auto const reader: savedReaders)
                if (done[reader] == 0 && source[reader] == saved)
                {
                    source[reader] = scratchPlace;
                    ++scratchReaders;
                }
            readers[saved] = 0;
            ready.push_back(chosen);
        }
        auto const index = ready.back();
        ready.pop_back();
        auto const& move = pending[index];
        auto from = move.from;
        if (source[index] == scratchPlace)
        {
            from = as(scratch, move.from);
            --scratchReaders;
        }
        else
        {
            auto const read = source[index];
            if (--readers[read] == 0 && writer[read] != None && done[writer[read]] == 0)
                ready.push_back(writer[read]);
        }
        result.push_back(Move { .from = from, .to = move.to });
        done[index] = 1;
        --left;
    }
    return result;
}

} // namespace isoline::compiler::registerallocation
