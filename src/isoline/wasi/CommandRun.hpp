// SPDX-License-Identifier: Apache-2.0
#pragma once
// Running a wasi:cli/command component's `run` (P14a D10, Task 17), as the CLI's `isoline run` and the C
// API's command run share it: the export's name, the drive of its call on the WASI host's loop, and what the
// run ends in.

#include <core/async/Task.hpp>
#include <core/net/EventLoop.hpp>

#include <cstdint>
#include <optional>
#include <string_view>

#include <isoline/component/api/AsyncHost.hpp>
#include <isoline/component/api/CallError.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/wasi/DriveHook.hpp>
#include <isoline/wasi/WasiContext.hpp>
#include <isoline/wasi/WasiServices.hpp>

namespace isoline::wasi
{

/// The export a wasi:cli/command component runs by (D10).
inline constexpr auto CommandRunExport = std::string_view { "wasi:cli/run@0.3.2#run" };

/// The start of the name of the interface a wasi:cli/command component exports.
inline constexpr auto CommandInterface = std::string_view { "wasi:cli/run@" };

/// How driving a call ended (driveCall()).
enum class DriveState : uint8_t
{
    Resolved, ///< The call resolved: returned, cancelled, or failed with its store.
    Failed,   ///< A turn of the store failed (DriveEnd::failure).
    Stuck,    ///< The call runs, and nothing can move it on: the guest waits for nothing.
    Stopped,  ///< The hook ended the guest; the call still runs, and ends with its store.
};

/// How driving a call ended, and the failure of a Failed one.
struct DriveEnd
{
    DriveState state = DriveState::Resolved;                      ///< How.
    std::optional<component::api::ComponentCallError> failure {}; ///< What a turn of the store failed with.
};

/// Turns the store's loop until @p call resolves or @p turns ends the guest, giving the event loop a turn
/// whenever the store awaits the host (its completions arrive there) and every few threads it resumed. A
/// store that awaits the host is polled, at most every millisecond. Runs on the loop's thread: the WASI
/// host's resumptions are the store's there (requireStoreOnLoopThread()).
/// @param loop The WASI host's loop; outlives the task.
/// @param store The store; outlives the task.
/// @param call A call of @p store; outlives the task.
/// @param turns Asked before each turn of the store; null: nobody. Outlives the task.
/// @return How it ended.
[[nodiscard]] core::async::Task<DriveEnd> driveCall(core::net::EventLoop* loop,
                                                    component::api::ComponentStore* store,
                                                    component::api::PendingCall const* call,
                                                    IDriveHook* turns);

/// Records the run export as reached, as the generated export binder would (D11).
/// @param recorder Sees every bound call; none when null.
void recordRunExport(ICallRecorder* recorder);

/// How a command's `run` ended.
enum class CommandEnd : uint8_t
{
    Returned,      ///< `run` returned: the exit status is its result's (`ok` 0, `err` 1).
    ExitRequested, ///< The guest asked to exit (wasi:cli/exit): the exit status is the one it asked for.
    Trapped,       ///< The guest trapped, or was interrupted (CommandOutcome::failure).
    HostFailure,   ///< A host function failed, or the call was refused (CommandOutcome::failure).
    NoResult,      ///< `run` resolved without a result and without asking to exit.
    Stuck,         ///< `run` waits for nothing that can happen.
    Stopped,       ///< The drive's hook ended the guest: it has no exit status of its own.
};

/// What a command's `run` ended in.
struct CommandOutcome
{
    CommandEnd end = CommandEnd::Returned; ///< How.
    uint8_t exitCode = 0;                  ///< The exit status, for Returned and ExitRequested.
    /// The call's failure, for Trapped and HostFailure.
    std::optional<component::api::ComponentCallError> failure {};

    /// Two outcomes are equal when their fields are.
    bool operator==(CommandOutcome const&) const = default;
};

/// The outcome of a `run` that returned the result case @p caseIndex: `ok` 0, `err` (or any other case) 1.
/// @param caseIndex The case of `result` the guest returned.
/// @return Returned, with its exit status.
[[nodiscard]] CommandOutcome returnedCommandOutcome(uint32_t caseIndex) noexcept;

/// The outcome of a `run` whose call failed: the exit the guest asked for, if it did, else Trapped for a trap
/// or an interrupt and HostFailure for anything else.
/// @param error The call's failure.
/// @param exit The exit the guest asked for (WasiContext::exitRequest()), if any.
/// @return The outcome.
[[nodiscard]] CommandOutcome failedCommandOutcome(component::api::ComponentCallError const& error,
                                                  std::optional<ExitRequest> exit);

/// The outcome of a `run` that was driven to @p end: what its call returned, or how it failed.
/// @param end How driving the call ended (driveCall()).
/// @param call The call; its results are taken.
/// @param exit The exit the guest asked for (WasiContext::exitRequest()), if any.
/// @return The outcome.
[[nodiscard]] CommandOutcome commandOutcomeOf(DriveEnd const& end,
                                              component::api::PendingCall& call,
                                              std::optional<ExitRequest> exit);

} // namespace isoline::wasi
