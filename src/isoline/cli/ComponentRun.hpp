// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/async/Task.hpp>
#include <core/net/StandardStreams.hpp>

#include <cstddef>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include <isoline/api/Engine.hpp>
#include <isoline/cli/GuestDrive.hpp>
#include <isoline/cli/VerbArguments.hpp>
#include <isoline/cli/Verbs.hpp>
#include <isoline/component/api/Component.hpp>
#include <isoline/wasi/WasiContext.hpp>
#include <isoline/wasi/policy/NetworkPolicy.hpp>

// `isoline run` for a wasi:cli/command component (P14a Task 17): the WASI host over the tool's own loop and
// file system, the grants of the command line, the key-directory guard, and the guest's exit status passed
// through. In three steps, so that a debugger can come between them: load, prepare, drive.
namespace isoline::cli
{

/// A component read from a verb's command line and loaded: nothing of the host is touched yet.
struct LoadedComponent
{
    VerbContext context;                    ///< What the verb runs with; borrowed members.
    VerbArguments arguments;                ///< The component's path, the grants and the guest's arguments.
    wasi::Grants grants;                    ///< The grants, not opened yet.
    wasi::policy::NetworkPolicy policy;     ///< The network it may use.
    api::Engine engine;                     ///< The engine of its core modules.
    component::api::ComponentConfig config; ///< Its features and caps.
    component::api::Component component;    ///< The component.
};

/// Loads a component. It refuses `--invoke` (ComponentInput).
/// @param context The environment (its loop and its file system), the features and the limits.
/// @param arguments The component's path, the engine, the grants and the guest's arguments.
/// @param bytes The component's binary.
/// @param debugged How it is debugged; null: it is not.
/// @param given What it is granted, where that is no text of a command line; none: what @p arguments grant.
/// @return The component; or the failure.
[[nodiscard]] std::expected<LoadedComponent, Failure> loadComponent(
    VerbContext const& context,
    VerbArguments arguments,
    std::span<std::byte const> bytes,
    DebugSetup const* debugged = nullptr,
    std::optional<wasi::Grants> given = std::nullopt);

/// A wasi:cli/command component with everything its run is given: the native WASI services over the tool's
/// loop and file system, and its grants, opened.
class PreparedComponent
{
  public:
    /// Opens the key directory (created owner-only where missing, under `--no-cache` too) before any grant,
    /// makes the services, and opens every grant through the key-directory guard. No guest code runs. On the
    /// loop's thread (a checked precondition).
    /// @param given The component.
    /// @param streams The guest's standard streams, made over the tool's loop and none of them a terminal;
    ///        none: the process's own.
    /// @return It, prepared; or NotACommand for a service, KeyUnavailable, or GrantRefused (the grant, the
    ///         key directory and why).
    [[nodiscard]] static core::async::Task<std::expected<PreparedComponent, Failure>> prepare(
        LoadedComponent given, std::optional<core::net::StandardStreams> streams = std::nullopt);

    PreparedComponent(PreparedComponent const&) = delete;
    PreparedComponent(PreparedComponent&&) noexcept;
    PreparedComponent& operator=(PreparedComponent const&) = delete;
    PreparedComponent& operator=(PreparedComponent&&) = delete;
    ~PreparedComponent();

    /// Instantiates the component over the WASI host's linker (ImportsUnprovided, naming the import;
    /// NotACommand without wasi:cli/run), and calls its `run`, driving the store on the loop's thread until
    /// the call resolves. To be called once.
    ///
    /// The guest's outcome is its exit status: `exit(ok)` 0, `exit(err)` 1, `exit-with-code(n)` n, `run`
    /// returning ok 0 and err 1. A trap is Trapped (134), a host failure with no exit asked HostFailure
    /// (125).
    /// @param turns Asked between the guest's turns, told of its store, and where its streams were not done
    /// some seconds after its end; null: nobody. Borrowed: it
    /// outlives the task, as this does.
    /// @return The guest's end; or the failure.
    [[nodiscard]] core::async::Task<GuestOutcome> drive(ITurnHook* turns);

  private:
    struct Host;

    PreparedComponent(std::unique_ptr<LoadedComponent> loaded,
                      std::unique_ptr<Host> host,
                      std::unique_ptr<wasi::WasiContext> wasi) noexcept;

    std::unique_ptr<LoadedComponent> _loaded; ///< The component; its grants went into the context.
    std::unique_ptr<Host> _host;              ///< The services, over the loaded component's environment.
    std::unique_ptr<wasi::WasiContext> _wasi; ///< The guest's grants; the store takes it.
};

/// Runs a wasi:cli/command component: loads it (`--prepare-only` ends here, with Success), prepares and
/// drives it.
/// @param context The files, the streams, the environment (its loop and its file system), the features and
///        the limits.
/// @param arguments The component's path, the engine, the grants and the guest's arguments.
/// @param bytes The component's binary.
/// @return The guest's end; or the failure.
[[nodiscard]] core::async::Task<GuestOutcome> runComponent(VerbContext context,
                                                           VerbArguments arguments,
                                                           std::vector<std::byte> bytes);

} // namespace isoline::cli
