// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "FuzzTools.hpp"

// What a fuzz target's source gives the two mains it is linked with: LibFuzzerMain.cpp under libFuzzer (the
// clang-fuzz presets), FuzzReplayMain.cpp in every other build. The mains own the command line, the signals
// and what a finding does to the process; a target says only what it is and what it does with an input.
namespace isoline::fuzz
{

/// What every flag a fuzz-table row passes its target starts with (FuzzRowOptions.hpp): a token so spelled is
/// the row's, never libFuzzer's, which warns about it and passes it on to the children of -fork.
inline constexpr auto FuzzRowFlagPrefix = std::string_view { "-isoline_" };

/// A command line split into a row's flags and the rest.
struct RowFlagSplit
{
    std::vector<std::string_view> rowFlags; ///< The FuzzRowFlagPrefix tokens, in order.
    std::vector<std::string_view> rest;     ///< Every other token, in order.
};

/// Splits @p arguments into a row's flags and the rest, as both mains read them.
/// @param arguments The command line, after the program's name.
/// @return The two.
[[nodiscard]] inline RowFlagSplit splitRowFlags(std::span<std::string_view const> arguments)
{
    auto split = RowFlagSplit {};
    for (auto const argument: arguments)
        (argument.starts_with(FuzzRowFlagPrefix) ? split.rowFlags : split.rest).push_back(argument);
    return split;
}

/// Whether a target reads a fuzz-table row's flags.
enum class RowFlagUse : uint8_t
{
    Refused, ///< It selects nothing: its mains refuse a row flag, so that a mistaken one never runs.
    Read,    ///< Its initialization reads them (the differential targets, the threads target).
};

/// A fuzz target's entry: one per target executable.
struct FuzzerEntry
{
    FuzzTool tool {}; ///< Its FuzzTools row, which names it and holds its usage text.
    RowFlagUse rowFlags = RowFlagUse::Refused; ///< Whether it reads a row's flags.
    /// Reads its configuration (the environment, and the row's flags it is given) once, before the first
    /// input. The main is the composition root, so this is the one place a target reads it.
    /// @param rowFlags The command line's row flags (splitRowFlags()); none unless it reads them.
    /// @return Nothing, or why it cannot run.
    std::expected<void, std::string> (*initialize)(std::span<std::string_view const> rowFlags) = nullptr;
    /// Runs one input.
    /// @return Nothing, or the finding, as the lines to print.
    std::expected<void, std::string> (*run)(std::span<std::byte const> input) = nullptr;
};

/// The entry of the target this executable is: defined by its source.
extern FuzzerEntry const thisFuzzer;

/// The status a fuzz target's replay main exits with at the first finding.
inline constexpr auto ExitFinding = 1;

/// Refuses @p rowFlags for @p entry when it reads none.
/// @param entry The target's entry.
/// @param rowFlags The command line's row flags.
/// @return Nothing, or the first flag refused, as a sentence.
[[nodiscard]] inline std::expected<void, std::string> checkRowFlagUse(
    FuzzerEntry const& entry, std::span<std::string_view const> rowFlags)
{
    if (entry.rowFlags == RowFlagUse::Refused && !rowFlags.empty())
        return std::unexpected { std::string { "Unknown option \"" } + std::string { rowFlags.front() }
                                 + "\": this target reads none of a fuzz-table row's flags." };
    return {};
}

/// The status a fuzz target exits with at initialization when it cannot run on this host (the guard-page
/// target where the host's backend withholds guard-page code): its replay test's SKIP_RETURN_CODE.
inline constexpr auto ExitSkipped = 4;

} // namespace isoline::fuzz
