// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/fs/Descriptor.hpp>

#include <chrono>
#include <cstdint>

namespace isoline::cache::detail
{

/// The one conversion of the injected clock's time into the times the cache sets on its files.
/// @param when A wall-clock time.
/// @return It as a file time, the nanoseconds below its second kept.
[[nodiscard]] inline core::fs::FileTime fileTimeOf(std::chrono::system_clock::time_point when) noexcept
{
    auto const sinceEpoch = when.time_since_epoch();
    auto const seconds = std::chrono::floor<std::chrono::seconds>(sinceEpoch);
    return core::fs::FileTime {
        .seconds = seconds.count(),
        .nanoseconds = static_cast<std::uint32_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(sinceEpoch - seconds).count()),
    };
}

} // namespace isoline::cache::detail
