// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <numeric>

#include <isoline/dwarf/Sections.hpp>

namespace isoline::symbols::detail
{

/// Bounds what the answer to one question may read of the debug information.
class ReadMeter
{
  public:
    /// Counts from here on.
    /// @param counters What counts the bytes read: dwarf::DebugInfo::counters(), which must outlive it.
    /// @param budget How many may be read.
    ReadMeter(dwarf::ReadCounters const& counters, uint64_t budget) noexcept:
        _counters { &counters }, _budget { budget }, _before { total() }
    {
    }

    /// How many bytes may still be read.
    /// @return Their count; 0 once the budget is spent.
    [[nodiscard]] uint64_t left() const noexcept
    {
        auto const read = total() - _before;
        return read < _budget ? _budget - read : 0;
    }

  private:
    [[nodiscard]] uint64_t total() const noexcept
    {
        return std::accumulate(_counters->bytes.begin(), _counters->bytes.end(), uint64_t { 0 });
    }

    dwarf::ReadCounters const* _counters;
    uint64_t _budget;
    uint64_t _before;
};

} // namespace isoline::symbols::detail
