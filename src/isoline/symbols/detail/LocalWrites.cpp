// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/LocalWrites.hpp>

#include <core/Utils.hpp>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <ranges>
#include <utility>
#include <vector>

#include <isoline/binary/Module.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/dwarf/Ranges.hpp>

namespace isoline::symbols::detail
{

LocalWrites LocalWrites::of(binary::Function const& function, uint32_t codeSectionOffset, uint64_t mostBytes)
{
    using enum binary::Opcode;
    /// A block that is open.
    struct Opened
    {
        std::optional<uint32_t> loop {}; ///< Where its code begins, if it is a loop.
        std::size_t writes = 0;          ///< How many writes came before it.
    };
    auto result = LocalWrites {};
    auto open = std::vector<Opened> {};
    auto copied = std::optional<uint32_t> {}; // The local that the instruction before has read.
    for (auto const& [index, instruction]: core::views::enumerate(function.body))
    {
        auto const address = function.instructionOffsets[static_cast<std::size_t>(index)] - codeSectionOffset;
        auto const before = std::exchange(copied, std::nullopt);
        switch (instruction.opcode)
        {
            case LocalGet: copied = instruction.a; break;
            case LocalSet:
            case LocalTee:
                if (before != instruction.a)
                    result._writes.push_back({ .local = instruction.a, .address = address });
                break;
            case Block:
            case If:
            case TryTable: open.push_back({ .writes = result._writes.size() }); break;
            // A branch back goes behind the instruction itself.
            case Loop: open.push_back({ .loop = address + 1, .writes = result._writes.size() }); break;
            case End:
                // The last one closes the function.
                if (open.empty())
                    break;
                if (auto const& block = open.back();
                    block.loop.has_value() && block.writes != result._writes.size())
                    result._loops.push_back({ .begin = *block.loop, .end = address });
                open.pop_back();
                break;
            default: break;
        }
        if (result.keptBytes() + (open.capacity() * sizeof(Opened)) > mostBytes)
        {
            result = LocalWrites {};
            result._isWhole = false;
            return result;
        }
    }
    std::ranges::sort(result._writes);
    std::ranges::sort(result._loops, {}, &Loop::begin);
    // Each of them against the one before, and those around that.
    for (auto const index: std::views::iota(std::size_t { 0 }, result._loops.size()) | std::views::drop(1))
    {
        auto& loop = result._loops[index];
        auto around = static_cast<uint32_t>(index - 1);
        while (result._loops[around].end < loop.begin && result._loops[around].around != around)
            around = result._loops[around].around;
        loop.around = result._loops[around].end < loop.begin ? static_cast<uint32_t>(index) : around;
    }
    return result;
}

uint64_t LocalWrites::keptBytes() const noexcept
{
    return sizeof(LocalWrites) + (_writes.capacity() * sizeof(Write)) + (_loops.capacity() * sizeof(Loop));
}

LocalStates::LocalStates(std::shared_ptr<LocalWrites const> writes, uint64_t pc):
    _writes { std::move(writes) }, _pc { pc }
{
    auto const& loops = _writes->_loops;
    auto const behind = std::ranges::upper_bound(loops, pc, {}, &LocalWrites::Loop::begin);
    if (behind == loops.begin())
        return;
    // The last one that began before the place, and all that are around it; some have ended before.
    auto index = static_cast<std::size_t>(std::distance(loops.begin(), behind)) - 1;
    while (true)
    {
        auto const& loop = loops[index];
        if (pc < loop.end)
            _around.push_back(loop);
        if (loop.around == index)
            return;
        index = loop.around;
    }
}

LocalState LocalStates::of(uint32_t local, LocalClaim const& claim) const
{
    if (!_writes->_isWhole)
        return LocalState::Unjudged;
    auto const& code = claim.code;
    if (isWrittenIn(local, code.begin, _pc))
    {
        return isForAWrite(local, claim) ? LocalState::Overwritten : LocalState::MaybeOverwritten;
    }
    // Of the loops around the place that began within the code, the outermost holds the others.
    auto const outside = std::ranges::lower_bound(
        _around, code.begin, std::ranges::greater_equal {}, &LocalWrites::Loop::begin);
    if (outside == _around.begin())
        return LocalState::Unchanged;
    auto const& loop = *std::prev(outside);
    return isWrittenIn(local, loop.begin, std::min<uint64_t>(loop.end, code.end))
               ? LocalState::MaybeOverwritten
               : LocalState::Unchanged;
}

bool LocalStates::isForAWrite(uint32_t local, LocalClaim const& claim) const
{
    constexpr auto MostWrites = 64;
    // An instruction is its opcode and the local's number, seven bits in a byte.
    auto const size = uint64_t { 1 } + ((std::max(std::bit_width(local), 1) + 6) / 7);
    auto const isBefore = [&](LocalWrites::Write const& write) {
        return write.local == local && write.address < _pc;
    };
    return std::ranges::any_of(
        std::ranges::subrange(firstWrite(local, claim.code.begin), _writes->_writes.end())
            | std::views::take(MostWrites) | std::views::take_while(isBefore),
        [&](LocalWrites::Write const& write) {
            return std::ranges::binary_search(claim.entries, write.address + size);
        });
}

std::vector<LocalWrites::Write>::const_iterator LocalStates::firstWrite(uint32_t local, uint64_t begin) const
{
    auto const key = [](LocalWrites::Write const& write) {
        return std::pair { write.local, uint64_t { write.address } };
    };
    return std::ranges::lower_bound(_writes->_writes, std::pair { local, begin }, {}, key);
}

bool LocalStates::isWrittenIn(uint32_t local, uint64_t begin, uint64_t end) const
{
    auto const write = firstWrite(local, begin);
    return write != _writes->_writes.end() && write->local == local && write->address < end;
}

} // namespace isoline::symbols::detail
