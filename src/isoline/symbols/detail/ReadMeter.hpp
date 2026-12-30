// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <concepts>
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

    /// Counts a part of a question, which has a share of what the question may read.
    /// @param whole The meter of the question, which must outlive this one. What this one reads counts there.
    /// @param share How many bytes the part may read; no more than the question has left.
    ReadMeter(ReadMeter& whole, uint64_t share) noexcept: ReadMeter { *whole._counters, share }
    {
        _whole = &whole;
    }

    /// How many bytes may still be read.
    /// @return Their count; 0 once the budget is spent.
    [[nodiscard]] uint64_t left() const noexcept
    {
        auto const read = total() - _before;
        auto const own = read < _budget ? _budget - read : 0;
        return _whole != nullptr ? std::min(own, _whole->left()) : own;
    }

    /// Reads something that does not count, as what is made once for all questions.
    /// @param read What reads it.
    /// @return What @p read returns.
    [[nodiscard]] auto uncounted(std::invocable auto const& read)
    {
        auto const before = total();
        auto result = read();
        auto const taken = total() - before;
        for (auto* each = this; each != nullptr; each = each->_whole)
            each->_before += taken;
        return result;
    }

  private:
    [[nodiscard]] uint64_t total() const noexcept
    {
        return std::accumulate(_counters->bytes.begin(), _counters->bytes.end(), uint64_t { 0 });
    }

    dwarf::ReadCounters const* _counters;
    uint64_t _budget;
    uint64_t _before;
    ReadMeter* _whole = nullptr; ///< Of the question that this one counts a part of; null for a question.
};

} // namespace isoline::symbols::detail
