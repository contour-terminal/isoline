// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/Trap.hpp>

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

/// Why the guest is paused. Of several reasons at one instruction, the first of Breakpoint, Throw, Entry,
/// Step and Pause is given, and there is one stop; the next is given only where the handler answers by
/// ResumeKind::Proceed. So what the client asked for at the instruction itself comes before what is true of
/// it only because the guest came there. A Trap is a stop of its own, after the instruction began.
enum class StopReason : uint8_t
{
    Breakpoint, ///< A breakpoint is set at the instruction.
    Step,       ///< The step the last stop asked for ended.
    Pause,      ///< Debugger::requestPause() asked for it.
    Entry,      ///< The first instruction of an outermost call (DebuggerOptions::entry).
    /// The guest trapped (DebuggerOptions::traps), and its frames still stand: PausedGuest::trap() says how,
    /// and the newest frame is at the instruction that trapped, or that called the host function that did.
    /// What the instruction did before it trapped is done.
    ///
    /// Whatever the handler answers, the trap ends the call into the guest it arose in. The answer says how
    /// the guest goes on after it, where a host function made that call and does not pass the trap on: a step
    /// stops in the nearest guest frame that goes on, or, stepping in, in what that host function calls next,
    /// and ResumeKind::Continue ends a step in progress, which Proceed keeps. ResumeKind::Terminate ends the
    /// outermost call with Trap{Interrupted}, also where a host function goes on or the trap was that call's
    /// own.
    ///
    /// A trap is reported once, in the guest call it arose in, and not again as the host functions between
    /// pass it on. One that arises after the guest that called such a function went on is another. But
    /// where such a function does not pass it on and ends in another trap, of its own or of an interrupt or
    /// limit met as it returns, that one is taken for the first and not reported: the call may end with
    /// another trap than the last reported. Nor is a trap reported that refuses a call before its first
    /// frame, for want of steps or stack or by an interrupt: there is no guest to show.
    /// ResumeKind::Terminate's is not reported; an interrupt's and an exhausted limit's are, in which case
    /// what the handler calls in the guest may trap at once.
    ///
    /// Where the function that trapped was tail-calling, its frame is gone, and the newest left stands at the
    /// call it was made by; likewise where an interrupt ends the guest as an exception unwinds its frames.
    Trap,
    /// The guest is before a throw or a throw_ref that throws an exception (DebuggerOptions::throws), and
    /// nothing is unwound yet: PausedGuest::thrown() says what. It goes on as from a breakpoint. A throw_ref
    /// of null traps instead, and an exception a host function throws is not reported.
    Throw,
};

/// What a frame of the call stack runs.
enum class FrameKind : uint8_t
{
    Wasm, ///< A function of the guest.
    Host, ///< A host function that called the guest again.
};

/// An instruction that throws an exception.
enum class ThrowInstruction : uint8_t
{
    Throw,    ///< throw, which makes a new one.
    ThrowRef, ///< throw_ref, which throws one that was caught on, as the clean-up of a try block does.
};

/// What a guest at a StopReason::Throw is about to throw.
struct ThrownException
{
    ThrowInstruction instruction = ThrowInstruction::Throw; ///< What throws it.
    /// The exception's tag, which compares with api::Tag::address() of a tag of the debugger's store,
    /// whichever module imports or exports it.
    runtime::TagAddr tag = 0;

    /// Equal when both are.
    bool operator==(ThrownException const&) const = default;
};

/// One frame of a paused guest.
struct FrameInfo
{
    FrameKind kind = FrameKind::Wasm; ///< What it runs. Of a host frame nothing else is known.
    /// The instance whose function it runs, by a number that tells the instances of a store apart.
    /// PausedGuest::moduleOf() gives its module.
    uint32_t instance = 0;
    /// The instruction it stands at, in its instance's module: in the newest frame the one the guest stopped
    /// before, or that trapped (StopReason::Trap), in every other the call it is in. Below a frame that
    /// tail-called, it is the call that frame was entered by.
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
    [[nodiscard]] StopReason reason() const noexcept { return _cause.reason; }

    /// The breakpoint it stopped at.
    /// @return For StopReason::Breakpoint, the one set first of those at the instruction, and the next of
    /// them
    ///         each time the handler answers by ResumeKind::Proceed; none for any other reason.
    [[nodiscard]] std::optional<BreakpointId> breakpoint() const noexcept { return _cause.breakpoint; }

    /// How it trapped.
    /// @return For StopReason::Trap, the trap; none for any other reason.
    [[nodiscard]] std::optional<runtime::Trap> trap() const noexcept { return _cause.trap; }

    /// What it is about to throw.
    /// @return For StopReason::Throw, the exception; none for any other reason.
    [[nodiscard]] std::optional<ThrownException> thrown() const noexcept { return _cause.thrown; }

    /// The call stack, over every call into the guest in progress: a host function that called the guest
    /// again is one host frame between its caller's frames and its callee's. The frame of a function that
    /// tail-called is gone, also where it tail-called the host function. It is put together at the first
    /// call, so a client that does not ask pays nothing for a deep stack; running out of memory terminates.
    ///
    /// The newest is a function of the guest, except at a StopReason::Trap whose call into the guest has no
    /// frame left, its last having made the tail call that trapped: the list then begins with the host frame
    /// below it, or is empty where the embedder made that call.
    /// @return The frames, the newest first, valid as long as this is.
    [[nodiscard]] std::span<FrameInfo const> frames() const noexcept;

    /// The module a frame's instance is of. Copies of a module share their code, so a client finds which of
    /// its modules it is by comparing api::Module::code().
    /// @param frame One of frames().
    /// @return The module, valid as long as the store lives, and longer as a copy; null for a host frame.
    [[nodiscard]] api::Module const* moduleOf(FrameInfo const& frame) const noexcept;

  private:
    friend class Debugger;

    /// Why it is paused, and what is known of that reason.
    struct Cause
    {
        StopReason reason = StopReason::Breakpoint;
        std::optional<BreakpointId> breakpoint {}; ///< breakpoint().
        std::optional<runtime::Trap> trap {};      ///< trap().
        std::optional<ThrownException> thrown {};  ///< thrown().
    };

    /// A stopped guest.
    /// @param cause Why.
    /// @param invocations The invocations in progress, the stopped one first; must outlive this.
    /// @param table What names their positions; must outlive this.
    PausedGuest(Cause const& cause,
                std::span<runtime::IDebuggedInvocation const* const> invocations,
                detail::BreakpointTable const& table) noexcept:
        _cause { cause }, _invocations { invocations }, _table { &table }
    {
    }

    Cause _cause;
    std::span<runtime::IDebuggedInvocation const* const> _invocations;
    detail::BreakpointTable const* _table;
    mutable std::vector<FrameInfo> _frames; ///< frames(), once asked for; empty before.
};

} // namespace isoline::debug
