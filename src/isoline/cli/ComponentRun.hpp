// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <optional>
#include <vector>

#include <isoline/cli/VerbArguments.hpp>
#include <isoline/cli/VerbSupport.hpp>
#include <isoline/cli/Verbs.hpp>

// `isoline run` for a wasi:cli/command component (P14a Task 17): the WASI host over the tool's own loop and
// file system, the grants of the command line, the key-directory guard, and the guest's exit status passed
// through.
namespace isoline::cli
{

/// Runs a wasi:cli/command component.
///
/// It refuses `--invoke` (ComponentInput), loads the component (`--prepare-only` ends here, with Success),
/// opens the key directory (created owner-only where missing, under `--no-cache` too) before any grant,
/// makes the native WASI services over the tool's loop and file system, opens every grant through the
/// key-directory guard (GrantRefused: the grant, the key directory and why), instantiates the component over
/// the WASI host's linker (ImportsUnprovided, naming the import; NotACommand without wasi:cli/run), and calls
/// its `run`, driving the store on the loop's thread (a checked precondition) until the call resolves.
///
/// The guest's outcome is its exit status, set in @p status: `exit(ok)` 0, `exit(err)` 1, `exit-with-code(n)`
/// n, `run` returning ok 0 and err 1. A trap is Trapped (134), a host failure with no exit asked HostFailure
/// (125).
/// @param context The files, the streams, the environment (its loop and its file system), the features and
///        the limits.
/// @param arguments The component's path, the engine, the grants and the guest's arguments.
/// @param bytes The component's binary.
/// @param status Set to the guest's exit status where the guest decided it; borrowed, outlives the task.
/// @return Nothing (the status set, or Success for `--prepare-only`); or the failure.
[[nodiscard]] Work runComponent(VerbContext context,
                                VerbArguments arguments,
                                std::vector<std::byte> bytes,
                                std::optional<ExitCode>* status);

} // namespace isoline::cli
