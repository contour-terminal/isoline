// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <atomic>
#include <cstdint>
#include <optional>

#include <isoline/runtime/Abrupt.hpp>

// The one interface between an engine that runs debug code (runtime::DebugCode::Emitted) and a debugger. The
// engine knows nothing of breakpoints or steps, and the debugger nothing of slots or lowered code.

namespace isoline::runtime
{

struct ModuleInstance;

/// What a debug stop reads, per module instance. Null in ModuleInstance::debug without a debugger.
struct InstanceDebugState
{
    /// Non-zero: every stop goes to the hook. Never null: read, relaxed, at every stop, while other threads
    /// may write it.
    std::atomic<uint32_t> const* attention = nullptr;
    /// One bit per instruction ordinal of the module (binary::firstInstructionOrdinals()): a stop whose bit
    /// is set goes to the hook. Never null: read at every stop.
    uint64_t const* breakpoints = nullptr;
};

/// Where a frame stands.
struct DebugPosition
{
    uint32_t instance = 0;    ///< The module instance's address.
    uint32_t codeIndex = 0;   ///< The function, by code index.
    uint32_t instruction = 0; ///< The instruction, by index in binary::Function::body.

    /// Equal when all three are.
    [[nodiscard]] bool operator==(DebugPosition const&) const = default;
};

/// One invocation of debug code, as its engine shows it. Frames count from the newest, 0.
class IDebuggedInvocation
{
  public:
    virtual ~IDebuggedInvocation() = default;

    /// How many frames of the guest it has. None is left of an invocation whose last one tail-called a host
    /// function that is still running: it has no position, and a debugger that lists the invocations in
    /// progress passes over it.
    /// @return The count; 0 only for an invocation in progress below the one that stopped, as
    ///         IDebugHook::left() is told of one, or as IDebugHook::onTrap() is told of one whose last frame
    ///         made a tail call that trapped.
    [[nodiscard]] virtual uint32_t frameCount() const noexcept = 0;

    /// Where frame @p frame stands: the newest at the instruction it stopped before, or that trapped, any
    /// other at its call. Where the frame that trapped is gone, by a tail call or as an exception unwound it,
    /// the newest left stands at its call of that one, too.
    /// Valid only while IDebugHook::onStop() or onTrap() runs, for the invocation it is told of or for one in
    /// progress below it, which waits for the host function that invoked the guest again: its newest frame
    /// stands at its call of that function, or of the function whose frame a tail call of the host function
    /// replaced.
    /// @param frame The frame, below frameCount() (checked).
    /// @return Its position.
    [[nodiscard]] virtual DebugPosition position(uint32_t frame) const = 0;

    /// What the instruction the newest frame stopped before throws. Valid only while IDebugHook::onStop()
    /// runs, for the invocation that stopped.
    /// @return The tag of the exception; nothing where it throws none: before any instruction but throw and
    ///         throw_ref, and before a throw_ref of null, which traps.
    [[nodiscard]] virtual std::optional<TagAddr> thrownTag() const = 0;
};

/// How a stopped guest goes on.
enum class DebugVerdict : uint8_t
{
    Continue,  ///< It runs on, from the instruction it stopped before.
    Terminate, ///< The invocation ends with Trap{Interrupted}; the store stays usable.
};

/// What an engine tells a store's debugger (StoreServices::debugHook), on the thread that runs the guest.
class IDebugHook
{
  public:
    virtual ~IDebugHook() = default;

    /// What the stops of @p instance's code read. Called once per instance, before any of its code runs, in
    /// instantiation's noexcept phase, where running out of memory terminates.
    /// @param instance The instance, whose code is debug code.
    /// @param address Its address, which DebugPosition::instance names it by.
    /// @return Its state, which outlives the store; null for an instance that never stops.
    [[nodiscard]] virtual InstanceDebugState const* stateOf(ModuleInstance const& instance,
                                                            uint32_t address) = 0;

    /// @p invocation begins: its first frame is entered, and none of its code ran.
    /// @param invocation The invocation, the same object until left().
    virtual void entered(IDebuggedInvocation& invocation) noexcept = 0;

    /// @p invocation ended, however it did; the frames a trap left behind still stand. Invocations need not
    /// end in the reverse order of entered(): those of several fibers do not nest.
    /// @param invocation The invocation, which is gone after the call.
    /// @return Continue for it to end as it did; Terminate for it to end with Trap{Interrupted} instead,
    ///         whatever it returned, trapped with or threw.
    [[nodiscard]] virtual DebugVerdict left(IDebuggedInvocation& invocation) noexcept = 0;

    /// @p invocation stopped before an instruction, asked for by attention or by its breakpoint bit.
    /// @param invocation The invocation.
    /// @param depth The guest's frames, over every invocation in progress.
    /// @return How it goes on.
    [[nodiscard]] virtual DebugVerdict onStop(IDebuggedInvocation& invocation, uint32_t depth) noexcept = 0;

    /// @p invocation trapped, and ends once this returns: left() is told next. The frames the trap left
    /// behind still stand, but the newest's operands are neither to be read nor roots of a collection, since
    /// the instruction may have used them. A trap of a nested invocation that the host function between
    /// passes on is told of each invocation it ends. A host function's failure is no trap, nor is an
    /// exception.
    ///
    /// A collection may be paused, where its poll is what trapped: who reads the heap completes it first
    /// (Store::completePausedCollection(), garbagecollection::PollMode::None).
    /// @param invocation The invocation.
    /// @param trap The trap.
    virtual void onTrap(IDebuggedInvocation& invocation, Trap const& trap) noexcept = 0;
};

} // namespace isoline::runtime
