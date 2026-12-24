// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/LocalWrites.hpp>

#include <core/Utils.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include <isoline/binary/Module.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/dwarf/Ranges.hpp>

namespace isoline::symbols::detail
{

LocalWrites LocalWrites::of(binary::Function const& function, uint32_t codeSectionOffset)
{
    using enum binary::Opcode;
    auto result = LocalWrites {};
    // For each block that is open, which loop it is; nothing for one of another kind.
    auto open = std::vector<std::optional<std::size_t>> {};
    auto copied = std::optional<uint32_t> {}; // The local that the instruction before has read.
    for (auto const& [index, instruction]: core::views::enumerate(function.body))
    {
        auto const address =
            uint64_t { function.instructionOffsets[static_cast<std::size_t>(index)] } - codeSectionOffset;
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
            case TryTable: open.emplace_back(); break;
            case Loop:
                open.emplace_back(result._loops.size());
                // A branch back goes behind the instruction itself.
                result._loops.push_back({ .begin = address + 1, .end = address + 1 });
                break;
            case End:
                // The last one closes the function.
                if (open.empty())
                    break;
                if (auto const loop = open.back(); loop.has_value())
                    result._loops[*loop].end = address;
                open.pop_back();
                break;
            default: break;
        }
    }
    std::ranges::sort(result._writes);
    return result;
}

bool LocalWrites::isOverwritten(uint32_t local, dwarf::AddressRange const& range, uint64_t pc) const
{
    // Whether a write lies in the code from one address up to another.
    auto const isWrittenIn = [&](uint64_t begin, uint64_t end) {
        auto const write = std::ranges::lower_bound(_writes, Write { .local = local, .address = begin });
        return write != _writes.end() && write->local == local && write->address < end;
    };
    if (!isWrittenIn(range.begin, range.end))
        return false;
    return isWrittenIn(range.begin, pc) || std::ranges::any_of(_loops, [&](dwarf::AddressRange const& loop) {
               return range.begin <= loop.begin && loop.contains(pc)
                      && isWrittenIn(loop.begin, std::min(loop.end, range.end));
           });
}

uint64_t LocalWrites::keptBytes() const noexcept
{
    return sizeof(LocalWrites) + (_writes.capacity() * sizeof(Write))
           + (_loops.capacity() * sizeof(dwarf::AddressRange));
}

} // namespace isoline::symbols::detail
