// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Environment.hpp>

#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/cli/VerbArguments.hpp>
#include <isoline/wasi/Grants.hpp>

// What `run` grants a component (P14a D9): nothing but its arguments, the standard streams, the clocks and
// randomness, unless the command line grants more.
namespace isoline::cli
{

/// What separates a grant's host directory from its guest path: `--dir HOST::GUEST`.
inline constexpr auto GuestPathSeparator = std::string_view { "::" };

/// @param option An option.
/// @return What a guest may do in a directory that @p option grants; none where it grants none.
[[nodiscard]] std::optional<wasi::DirectoryAccess> accessOf(VerbOption option) noexcept;

/// The arguments a component's command line gives its guest: the component's basename, then the trailing
/// ones.
/// @param arguments The verb's command line.
/// @param componentPath The component's path, whose last component is the guest's argument 0.
/// @return The arguments.
[[nodiscard]] std::vector<std::string> guestArgumentsOf(VerbArguments const& arguments,
                                                        std::string_view componentPath);

/// The grants a component's command line gives: its arguments (its basename first, then the trailing
/// arguments), `--dir` and `--read-only-dir` (HOST[::GUEST], GUEST defaulting to HOST as spelled), `--env`
/// (NAME=VALUE, or NAME and the value @p environment has, none where it has none) and `--cwd`.
/// @param arguments The verb's command line.
/// @param environment The process's environment; none: `--env NAME` grants nothing.
/// @param componentPath The component's path, whose last component is the guest's argument 0.
/// @return The grants; or a sentence naming the option and what is wrong with its value.
[[nodiscard]] std::expected<wasi::Grants, std::string> grantsFrom(VerbArguments const& arguments,
                                                                  ::core::Environment const* environment,
                                                                  std::string_view componentPath);

} // namespace isoline::cli
