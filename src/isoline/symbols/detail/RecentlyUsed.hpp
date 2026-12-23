// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

namespace isoline::symbols::detail
{

/// Keeps the values that were asked for last, so that what is decoded once need not be decoded again at once:
/// a few of them, and no more bytes than it is allowed.
/// @tparam Most The most values it keeps.
template <typename T, std::size_t Most = 16>
class RecentlyUsed
{
  public:
    /// The most values it keeps.
    static constexpr auto Capacity = Most;

    /// Looks a value up, which then counts as used last.
    /// @param key What it was kept under.
    /// @return The value, which lives as long as the pointer; null if it is not kept.
    [[nodiscard]] std::shared_ptr<T const> find(uint32_t key)
    {
        auto const row = std::ranges::find(_rows, key, &Row::key);
        if (row == _rows.end())
            return nullptr;
        // The last one is the one used last.
        std::ranges::rotate(row, row + 1, _rows.end());
        return _rows.back().value;
    }

    /// Keeps a value, and lets go of those that were not used for longest.
    /// @param key What to keep it under, which nothing is.
    /// @param value The value, not null.
    /// @param bytes How much memory it takes.
    /// @param allowance What all values may take together; one that takes more by itself is not kept.
    void keep(uint32_t key, std::shared_ptr<T const> value, uint64_t bytes, uint64_t allowance)
    {
        if (bytes > allowance)
            return;
        trim(allowance - bytes);
        if (_rows.size() == Capacity)
            removeOldest();
        _rows.push_back(Row { .key = key, .bytes = bytes, .value = std::move(value) });
        _keptBytes += bytes;
    }

    /// Lets go of values until the rest takes no more than @p allowance.
    void trim(uint64_t allowance)
    {
        while (_keptBytes > allowance)
            removeOldest();
    }

    /// How many values are kept.
    [[nodiscard]] std::size_t size() const noexcept { return _rows.size(); }

    /// How much memory the values take, as keep() was told.
    [[nodiscard]] uint64_t keptBytes() const noexcept { return _keptBytes; }

  private:
    struct Row
    {
        uint32_t key = 0;
        uint64_t bytes = 0;
        std::shared_ptr<T const> value;
    };

    void removeOldest()
    {
        _keptBytes -= _rows.front().bytes;
        _rows.erase(_rows.begin());
    }

    std::vector<Row> _rows; ///< The one used last behind all others.
    uint64_t _keptBytes = 0;
};

} // namespace isoline::symbols::detail
