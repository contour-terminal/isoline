// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <expected>
#include <span>
#include <string>

#include "FuzzTools.hpp"

// What a fuzz target's source gives the two mains it is linked with: LibFuzzerMain.cpp under libFuzzer (the
// clang-fuzz presets), FuzzReplayMain.cpp in every other build. The mains own the command line, the signals
// and what a finding does to the process; a target says only what it is and what it does with an input.
namespace isoline::fuzz
{

/// A fuzz target's entry: one per target executable.
struct FuzzerEntry
{
    FuzzTool tool; ///< Its FuzzTools row, which names it and holds its usage text.
    /// Reads its configuration (the environment) once, before the first input. The main is the composition
    /// root, so this is the one place a target reads it.
    /// @return Nothing, or why it cannot run.
    std::expected<void, std::string> (*initialize)();
    /// Runs one input.
    /// @return Nothing, or the finding, as the lines to print.
    std::expected<void, std::string> (*run)(std::span<std::byte const> input);
};

/// The entry of the target this executable is: defined by its source.
extern FuzzerEntry const thisFuzzer;

/// The status a fuzz target's replay main exits with at the first finding.
inline constexpr auto ExitFinding = 1;

/// The status a fuzz target exits with at initialization when it cannot run on this host (the guard-page
/// target where the host's backend withholds guard-page code): its replay test's SKIP_RETURN_CODE.
inline constexpr auto ExitSkipped = 4;

} // namespace isoline::fuzz
