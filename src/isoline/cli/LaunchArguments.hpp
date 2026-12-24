// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/cli/VerbArguments.hpp>
#include <isoline/cli/Verbs.hpp>
#include <isoline/interpreter/Dispatch.hpp>
#include <isoline/json/Value.hpp>
#include <isoline/symbols/DwarfSymbols.hpp>

// What an editor's `launch` request asks of `isoline debug`, read as a command line of `isoline run`: a key
// of the launch is the long name of one of run's options in camel case, so that an option of run is a launch
// key without another row, and its value is checked by run's own rules.
namespace isoline::cli
{

/// The options of `run` that a launch does not take, as a debugger runs its guest on the interpreter,
/// uncached, and to its end.
inline constexpr auto OptionsNoLaunchTakes = std::to_array<VerbOption>({ VerbOption::Engine,
                                                                         VerbOption::Bounds,
                                                                         VerbOption::CpuFeatures,
                                                                         VerbOption::NoCache,
                                                                         VerbOption::CacheDirectory,
                                                                         VerbOption::CacheMaxBytes,
                                                                         VerbOption::PrepareOnly });

static_assert(std::ranges::all_of(OptionsNoLaunchTakes,
                                  [](VerbOption option) {
                                      return std::ranges::contains(RunOptions, option);
                                  }),
              "OptionsNoLaunchTakes must name options of `run`: a launch takes all the others");

/// The key an option of `run` has in a launch: its long name in camel case, but for `--cwd`, which every
/// editor means a directory of the host by: that is `guestCwd`.
/// @param option The option.
/// @return The key.
[[nodiscard]] std::string launchKeyOf(VerbOption option);

/// A launch, read and checked; no file was opened.
struct LaunchPlan
{
    /// `run`'s command line for the program, on the interpreter, without what follows the program.
    VerbArguments command {};
    std::vector<std::string> arguments {};       ///< `args`: a component's arguments.
    std::vector<std::string> invokeArguments {}; ///< `invokeArgs`: those of a core module's export.
    std::optional<std::string> input {};     ///< `stdin`: the file the guest reads; none: it is at its end.
    std::optional<std::string> output {};    ///< `stdout`: the file it writes; none: `output` events.
    std::optional<std::string> error {};     ///< `stderr`, likewise.
    std::vector<std::string> formatters {};  ///< `formatters`: files of rules for showing values.
    std::vector<std::string> symbolFiles {}; ///< `symbolFiles`: files with debug information.
    std::vector<symbols::PathPrefix> sourceMap {};    ///< `sourceMap`.
    std::optional<interpreter::Dispatch> dispatch {}; ///< `dispatch`.
    std::optional<uint64_t> maxSteps {};              ///< `maxSteps`.
    std::optional<uint64_t> maxCompileBytes {};       ///< `maxCompileBytes`.
    std::vector<std::string> usedKeys {};             ///< The launch's keys that were read.
};

/// Reads a launch request's arguments. A relative path in them is one from the launch's `cwd`, a directory of
/// the host; without that key it stays as it is, from the server's own.
/// @param arguments The arguments.
/// @return The plan; or a sentence saying what is wrong, which names the key or the option of `run`.
[[nodiscard]] std::expected<LaunchPlan, std::string> launchPlanFrom(json::Value const& arguments);

} // namespace isoline::cli
