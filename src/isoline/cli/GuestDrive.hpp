// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>

#include <isoline/cli/Verbs.hpp>

// What driving a guest has in common for a core module (ModuleRun.hpp) and a component (ComponentRun.hpp):
// how it ends, and who is asked between its turns.
namespace isoline::cli
{

/// Whether a guest goes on after a turn.
enum class Turn : uint8_t
{
    GoOn, ///< It does.
    End,  ///< It is ended: its store is released without another turn.
};

/// Asked wherever a drive runs no guest code: before the guest's first instruction, its start functions
/// included, before its call, and between two turns of a component's store. A store that waits for the host
/// is asked about every millisecond.
class ITurnHook
{
  public:
    ITurnHook() = default;
    ITurnHook(ITurnHook const&) = delete;
    ITurnHook(ITurnHook&&) = delete;
    ITurnHook& operator=(ITurnHook const&) = delete;
    ITurnHook& operator=(ITurnHook&&) = delete;
    virtual ~ITurnHook() = default;

    /// Called on the thread that drives the guest, outside of any call into it. It may block: the loop has no
    /// turn meanwhile.
    /// @return Whether the guest goes on.
    [[nodiscard]] virtual Turn betweenTurns() = 0;
};

/// Asks @p hook.
/// @param hook The hook; null, as `run` drives a guest: it goes on.
/// @return Whether the guest goes on.
[[nodiscard]] inline Turn askBetweenTurns(ITurnHook* hook)
{
    return hook == nullptr ? Turn::GoOn : hook->betweenTurns();
}

/// How a guest that did not fail came to its end.
enum class GuestEndKind : uint8_t
{
    Finished, ///< By itself: GuestEnd::status is its own.
    Stopped,  ///< Its hook answered Turn::End.
};

/// The end of a guest that did not fail.
struct GuestEnd
{
    GuestEndKind kind = GuestEndKind::Finished; ///< How it ended.
    ExitCode status = ExitCode::Success;        ///< What it exits with; a core module's is Success.
};

/// What driving a guest gives: its end, or why it failed.
using GuestOutcome = std::expected<GuestEnd, Failure>;

} // namespace isoline::cli
