// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Environment.hpp>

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
#include <isoline/wasi/Grants.hpp>

// What an editor's `launch` request asks of `isoline debug`, read as a command line of `isoline run`: a key
// of the launch is the long name of one of run's options in camel case, so that an option of run is a launch
// key without another row, and its value is checked by run's own rules.
namespace isoline::cli
{

/// The options of `run` that a launch does not take, as a debugger runs its guest on the interpreter,
/// uncached, and to its end. `--mode` is among them as the interpreter computes alike in both modes.
inline constexpr auto OptionsNoLaunchTakes = std::to_array<VerbOption>({ VerbOption::Engine,
                                                                         VerbOption::Bounds,
                                                                         VerbOption::Mode,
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

/// What the debugger does with the files that a key of a launch names.
enum class FileUse : uint8_t
{
    None,    ///< It names no file.
    Read,    ///< They are read, so nothing of the launch may write to them.
    Written, ///< They are written.
};

/// A launch, read and checked; no file was opened.
struct LaunchPlan
{
    /// `run`'s command line for the program, on the interpreter, without what follows the program.
    VerbArguments command {};
    /// What a component is granted: `args`, `env`, `dir`, `readOnlyDir` and `guestCwd`. Never a text of
    /// `run`'s, which would be taken apart again: a path may have in it what separates two there.
    wasi::Grants grants {};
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
    std::vector<std::string> readFiles {};            ///< Every file it names to be read.
    std::vector<std::string> writtenFiles {};         ///< Every file it names to be written.
    std::vector<std::string> usedKeys {};             ///< The launch's keys that were read.
};

/// The two kinds of a program.
enum class ProgramKind : uint8_t
{
    Module,    ///< A core module.
    Component, ///< A component.
};

/// What the documentation says of one key of a launch.
struct LaunchKeyDescription
{
    std::string key;          ///< The key.
    std::string_view type;    ///< What its value is.
    std::string fallback;     ///< What holds without it.
    std::string_view does;    ///< What it means.
    std::string_view example; ///< A value of it, as launch.json writes it.
};

/// @return A description of every key of a launch that a person writes, those the session reads included.
[[nodiscard]] std::vector<LaunchKeyDescription> describeLaunchKeys();

/// @return Every key a launch may have but those the session reads itself.
[[nodiscard]] std::vector<std::string> launchKeys();

/// @param use A use of files.
/// @return The keys whose files are used so.
[[nodiscard]] std::vector<std::string> launchKeysWith(FileUse use);

/// The keys of a launch that say nothing to a program of its kind.
/// @param plan The launch. @param kind What the program turned out to be.
/// @return They, in no order that counts.
[[nodiscard]] std::vector<std::string> keysWithoutEffect(LaunchPlan const& plan, ProgramKind kind);

/// Reads a launch request's arguments. A relative path in them is one from the launch's `cwd`, a directory of
/// the host; without that key it stays as it is, from the server's own.
/// @param arguments The arguments.
/// @param environment The server's environment, for a variable whose value is null; none: there is none.
/// @return The plan; or a sentence saying what is wrong, which names the key or the option of `run`.
[[nodiscard]] std::expected<LaunchPlan, std::string> launchPlanFrom(json::Value const& arguments,
                                                                    ::core::Environment const* environment);

} // namespace isoline::cli
