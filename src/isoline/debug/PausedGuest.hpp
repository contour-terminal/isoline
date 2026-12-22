// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>

namespace isoline::api
{
class Module;
} // namespace isoline::api

namespace isoline::runtime
{
class IDebuggedInvocation;
} // namespace isoline::runtime

namespace isoline::debug
{

namespace detail
{
    class BreakpointTable;
} // namespace detail

/// Why the guest is paused. Of several reasons at one instruction, the first of Breakpoint, Entry, Step and
/// Pause is given, and there is one stop; the next is given only where the handler answers by
/// ResumeKind::Proceed.
enum class StopReason : uint8_t
{
    Breakpoint, ///< A breakpoint is set at the instruction.
    Step,       ///< The step the last stop asked for ended.
    Pause,      ///< Debugger::requestPause() asked for it.
    Entry,      ///< The first instruction of an outermost call (DebuggerOptions::entry).
    Trap,       ///< The instruction trapped (DebuggerOptions::traps). Not reported yet.
    Throw,      ///< The instruction throws an exception (DebuggerOptions::throws). Not reported yet.
};

/// What a frame of the call stack runs.
enum class FrameKind : uint8_t
{
    Wasm, ///< A function of the guest.
    Host, ///< A host function that called the guest again.
};

/// One frame of a paused guest.
struct FrameInfo
{
    FrameKind kind = FrameKind::Wasm; ///< What it runs. Of a host frame nothing else is known.
    /// The instance whose function it runs, by a number that tells the instances of a store apart.
    /// PausedGuest::moduleOf() gives its module.
    uint32_t instance = 0;
    /// The instruction it stands at, in its instance's module: in the newest frame the one the guest stopped
    /// before, in every other the call it is in. Below a frame that tail-called, it is the call that frame
    /// was entered by.
    CodeLocation location {};

    /// Equal when all are.
    bool operator==(FrameInfo const&) const = default;
};

/// The guest while it is paused, as a debugger's client sees it.
///
/// It is valid only until the IDebugHandler::onStop() it was given to returns, and used only on that thread
/// or while that thread waits.
class PausedGuest
{
  public:
    PausedGuest(PausedGuest const&) = delete;
    PausedGuest(PausedGuest&&) = delete;
    PausedGuest& operator=(PausedGuest const&) = delete;
    PausedGuest& operator=(PausedGuest&&) = delete;
    ~PausedGuest() = default;

    /// Why it is paused.
    /// @return The reason.
    [[nodiscard]] StopReason reason() const noexcept { return _reason; }

    /// The breakpoint it stopped at.
    /// @return For StopReason::Breakpoint, the one set first of those at the instruction, and the next of
    /// them
    ///         each time the handler answers by ResumeKind::Proceed; none for any other reason.
    [[nodiscard]] std::optional<BreakpointId> breakpoint() const noexcept { return _breakpoint; }

    /// The call stack, over every call into the guest in progress: a host function that called the guest
    /// again is one host frame between its caller's frames and its callee's. The frame of a function that
    /// tail-called is gone, also where it tail-called the host function. It is put together at the first
    /// call, so a client that does not ask pays nothing for a deep stack; running out of memory terminates.
    /// @return The frames, the newest first and never empty, valid as long as this is.
    [[nodiscard]] std::span<FrameInfo const> frames() const noexcept;

    /// The module a frame's instance is of. Copies of a module share their code, so a client finds which of
    /// its modules it is by comparing api::Module::code().
    /// @param frame One of frames().
    /// @return The module, valid as long as the store lives, and longer as a copy; null for a host frame.
    [[nodiscard]] api::Module const* moduleOf(FrameInfo const& frame) const noexcept;

  private:
    friend class Debugger;

    /// A stopped guest.
    /// @param reason Why.
    /// @param breakpoint The breakpoint, for StopReason::Breakpoint.
    /// @param invocations The invocations in progress, the stopped one first; must outlive this.
    /// @param table What names their positions; must outlive this.
    PausedGuest(StopReason reason,
                std::optional<BreakpointId> breakpoint,
                std::span<runtime::IDebuggedInvocation const* const> invocations,
                detail::BreakpointTable const& table) noexcept:
        _reason { reason }, _breakpoint { breakpoint }, _invocations { invocations }, _table { &table }
    {
    }

    StopReason _reason;
    std::optional<BreakpointId> _breakpoint;
    std::span<runtime::IDebuggedInvocation const* const> _invocations;
    detail::BreakpointTable const* _table;
    mutable std::vector<FrameInfo> _frames; ///< frames(), once asked for; empty before.
};

} // namespace isoline::debug
