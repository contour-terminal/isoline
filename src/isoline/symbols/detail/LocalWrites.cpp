// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/LocalWrites.hpp>

#include <core/Utils.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <optional>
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
    return result;
}

uint64_t LocalWrites::keptBytes() const noexcept
{
    return sizeof(LocalWrites) + (_writes.capacity() * sizeof(Write)) + (_loops.capacity() * sizeof(Loop));
}

LocalStates::LocalStates(std::shared_ptr<LocalWrites const> writes, uint64_t pc):
    _writes { std::move(writes) }, _pc { pc }
{
    std::ranges::copy_if(_writes->_loops, std::back_inserter(_around), [pc](LocalWrites::Loop const& loop) {
        return loop.begin <= pc && pc < loop.end;
    });
}

LocalState LocalStates::of(uint32_t local, dwarf::AddressRange const& code) const
{
    if (!_writes->_isWhole)
        return LocalState::Unjudged;
    if (isWrittenIn(local, code.begin, _pc))
        return LocalState::Overwritten;
    // Of the loops around the place that began within the code, the outermost holds the others.
    auto const loop = std::ranges::lower_bound(_around, code.begin, {}, &LocalWrites::Loop::begin);
    auto const isWritten =
        loop != _around.end() && isWrittenIn(local, loop->begin, std::min<uint64_t>(loop->end, code.end));
    return isWritten ? LocalState::Overwritten : LocalState::Unchanged;
}

bool LocalStates::isWrittenIn(uint32_t local, uint64_t begin, uint64_t end) const
{
    auto const key = [](LocalWrites::Write const& write) {
        return std::pair { write.local, uint64_t { write.address } };
    };
    auto const write = std::ranges::lower_bound(_writes->_writes, std::pair { local, begin }, {}, key);
    return write != _writes->_writes.end() && write->local == local && write->address < end;
}

} // namespace isoline::symbols::detail
