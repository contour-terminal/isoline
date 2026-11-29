// SPDX-License-Identifier: Apache-2.0
#include <isoline/cache/CacheStorage.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/cache/detail/StorageSupport.hpp>

namespace isoline::cache
{

std::string StorageError::describe() const
{
    auto text = path.empty() ? std::string { "cache storage" } : path;
    text += ": ";
    text += reasonOf(code);
    if (cause)
    {
        text += " (";
        text += core::fs::toString(cause->code);
        if (!cause->context.empty())
        {
            text += ", ";
            text += cause->context;
        }
        text += ')';
    }
    return text;
}

namespace detail
{

    core::fs::FileTime fileTimeOf(std::chrono::system_clock::time_point when) noexcept
    {
        auto const sinceEpoch = when.time_since_epoch();
        auto const seconds = std::chrono::floor<std::chrono::seconds>(sinceEpoch);
        return core::fs::FileTime {
            .seconds = seconds.count(),
            .nanoseconds = static_cast<std::uint32_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(sinceEpoch - seconds).count()),
        };
    }

    namespace
    {
        /// Orders entries by age, then by key: the heap's top is the youngest it holds.
        [[nodiscard]] bool isOlder(StoredEntry const& first, StoredEntry const& second) noexcept
        {
            return std::tie(first.lastUsed, first.key) < std::tie(second.lastUsed, second.key);
        }
    } // namespace

    OldestEntries::OldestEntries(std::uint32_t wanted): _wanted { wanted }
    {
    }

    void OldestEntries::offer(StoredEntry entry)
    {
        if (_wanted == 0)
            return;
        if (_heap.size() < _wanted)
        {
            _heap.push_back(entry);
            std::ranges::push_heap(_heap, isOlder);
            return;
        }
        if (!isOlder(entry, _heap.front()))
            return;
        std::ranges::pop_heap(_heap, isOlder);
        _heap.back() = entry;
        std::ranges::push_heap(_heap, isOlder);
    }

    std::vector<StoredEntry> OldestEntries::takeOldestFirst()
    {
        std::ranges::sort_heap(_heap, isOlder);
        return std::exchange(_heap, {});
    }

} // namespace detail

} // namespace isoline::cache
