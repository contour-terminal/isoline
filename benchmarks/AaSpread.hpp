// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <chrono>
#include <cmath>
#include <format>
#include <string>

/// The A/A spread isoline_cache_benchmark reports per operation row: how far a second pass's median lies from
/// the first's, which says how much of a difference between two rows is noise.
namespace isoline::benchmarks
{

/// Formats the spread of pass B's median from pass A's, relative to A's, as the report prints it.
/// @param a Pass A's median.
/// @param b Pass B's median.
/// @return `|b - a| / a` in per cent, with one decimal and its unit, right-aligned in seven columns
///         (`  0.3 %`); or `n/a`, aligned the same, where that is no number: where A's median is zero (an
///         operation shorter than the clock's tick), so that the report never prints `inf %` or `nan %`.
[[nodiscard]] inline std::string formatAaSpread(std::chrono::duration<double, std::milli> a,
                                                std::chrono::duration<double, std::milli> b)
{
    auto const spread = 100.0 * std::abs(b.count() - a.count()) / a.count();
    if (!std::isfinite(spread))
        return std::format("{:>7}", "n/a");
    return std::format("{:>5.1f} %", spread);
}

} // namespace isoline::benchmarks
