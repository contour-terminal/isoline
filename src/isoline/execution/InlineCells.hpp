// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <span>
#include <vector>

namespace isoline::execution
{

/// The values one call into or out of generated code marshals: in cells of the caller's own frame when there
/// are few, on the heap past that, so that no narrow call allocates and the calls a host nests never share
/// them (the CallHost stub's arguments and results, an entry's RawValue cells).
template <typename Cell, std::size_t InlineCount = 16>
class InlineCells
{
  public:
    /// @p count cells, each value-initialized.
    /// @throws std::bad_alloc when more than InlineCount cells do not fit the host's memory.
    explicit InlineCells(std::size_t count): _count { count }
    {
        if (count > InlineCount)
            _heapCells.resize(count);
    }

    /// The cells.
    [[nodiscard]] std::span<Cell> cells() noexcept
    {
        return _heapCells.empty() ? std::span<Cell> { _inlineCells }.first(_count)
                                  : std::span<Cell> { _heapCells };
    }

  private:
    std::size_t _count;
    std::array<Cell, InlineCount> _inlineCells {};
    std::vector<Cell> _heapCells;
};

} // namespace isoline::execution
