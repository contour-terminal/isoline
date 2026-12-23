// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <optional>
#include <type_traits>
#include <utility>

#include <isoline/garbagecollection/Collector.hpp>
#include <isoline/garbagecollection/Heap.hpp>
#include <isoline/interpreter/Code.hpp>
#include <isoline/interpreter/DispatchAvailability.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/DebugHook.hpp>
#include <isoline/runtime/PollGate.hpp>
#include <isoline/runtime/SharedLinearMemory.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Waiting.hpp>

// What the dispatch backends and the executor share while lowered code runs: the handler signature,
// the registers an operation works on, the cold state behind them, and the executor's entry points that
// operations reach out of line (calls and returns). Internal to the interpreter: only
// Interpreter.cpp constructs a Context, and only the backends run code with one.

namespace isoline::interpreter
{

struct Context;

/// The frames and slot chunks of one invocation (Interpreter.cpp), which the calls and returns of its
/// code enter and leave.
class Invocation;

/// How running lowered code ended, as a handler or the switch loop returns it to the executor.
enum class Exit : uint8_t
{
    Returned, ///< The invocation's function returned; its results are at Context::results.
    /// It ended abruptly (Context::abrupt): a trap, an exception no frame of the invocation caught
    /// (runtime::Thrown), or a host function it called failed.
    Trapped,
};

/// What an operation's body tells the dispatch: go on to the operation at the new pc, or stop.
///
/// A body's own trap of a fixed code (an out-of-bounds access, a division by zero) is a Flow of its own, from
/// FirstTrapFlow on, that names the code (trapFlow()): the body leaves with a value, making no call and
/// writing nothing, and the dispatch records the trap and commits the countdown once, as it leaves
/// (exitWith()). A handler or loop whose only call was its trap's then makes none on its hot path, and keeps
/// its arguments in their registers without saving any.
enum class Flow : uint8_t
{
    Continue = 0,      ///< Run the operation the pc points at now.
    Returned = 1,      ///< Stop: the invocation's function returned (Exit::Returned).
    Trapped = 2,       ///< Stop: it ended abruptly, recorded already: a trap or an uncaught exception.
    FirstTrapFlow = 8, ///< Stop with the trap of code (this - FirstTrapFlow), not recorded yet.
};

/// The Flow a body leaves with for the trap of @p code, which the dispatch records as it leaves.
/// @param code Why it stops.
/// @return The Flow.
[[nodiscard]] constexpr Flow trapFlow(runtime::TrapCode code) noexcept
{
    return static_cast<Flow>(std::to_underlying(Flow::FirstTrapFlow) + std::to_underlying(code));
}

/// The trap code of @p flow, a trap's Flow (trapFlow()).
/// @param flow The Flow, Flow::FirstTrapFlow or above.
/// @return Its code.
[[nodiscard]] constexpr runtime::TrapCode trapCodeOf(Flow flow) noexcept
{
    return static_cast<runtime::TrapCode>(std::to_underlying(flow) - std::to_underlying(Flow::FirstTrapFlow));
}

static_assert(std::to_underlying(runtime::LastTrapCode) + std::to_underlying(Flow::FirstTrapFlow)
                  <= std::numeric_limits<std::underlying_type_t<Flow>>::max(),
              "every trap code has a Flow");

/// A tail-call handler: runs the operation at @p pc, then tail-calls the next one's.
///
/// Six integer arguments, all in registers on SysV x86-64 and AArch64, so that memory 0's bounds check and
/// the step countdown never touch memory; every colder field lives in the Context. Not noexcept, though no
/// handler throws: a noexcept function's implicit terminate scope is a cleanup, which a guaranteed tail call
/// may not skip over.
using Handler = Exit (*)(
    Word const* pc, Slot* fp, Context* context, std::byte* memory0, uint64_t memory0Size, uint64_t stepsLeft);

/// The registers of running code: a handler's arguments, the switch loop's locals.
///
/// An operation's body takes them by reference, and is inlined into its handler or its case, so they stay
/// in registers. Out-of-line code takes them by value and gives them back by value, so that their address
/// never escapes the loop.
struct State
{
    Word const* pc = nullptr;   ///< The current operation's header word.
    Slot* fp = nullptr;         ///< The current frame's first slot.
    Context* context = nullptr; ///< The cold state.
    std::byte* memory0 =
        nullptr;              ///< Memory 0's bytes in the current frame's instance; null when it has none.
    uint64_t memory0Size = 0; ///< Memory 0's size in bytes.
    uint64_t stepsLeft = 0;   ///< The step countdown (runtime::PollGate): the store's while code runs.
};

/// The cold state of one invocation, behind State::context: what operations reach only on their slow
/// paths, and what the executor reads once execution stops.
struct Context
{
    /// The context of @p invocation on @p store, polling through a gate of its own.
    /// @param store The store; must outlive the context.
    /// @param invocation The invocation's frames; must outlive the context.
    Context(runtime::Store& store, Invocation& invocation) noexcept:
        store { store },
        gate { store },
        invocation { invocation },
        heap { store.heapWindow() },
        barrier { store.collectorBarrier() },
        displays { store.displayIndex() }
    {
    }

    runtime::Store& store;  ///< The store the invocation runs on.
    runtime::PollGate gate; ///< Its polls, whose countdown is State::stepsLeft.
    Invocation& invocation; ///< Its frames, which calls and returns go through.

    /// The current frame's instance, through which code shared by every instance reaches its own entities.
    runtime::ModuleInstance const* instance = nullptr;

    /// The current function's code: branch targets are word offsets from it.
    Word const* code = nullptr;

    /// The store's memoryGeneration() when the registers' memory 0 (State::memory0) was last read: while
    /// it is the store's still, they are memory 0's bytes and size.
    uint64_t memoryGeneration = 0;
    /// Where the invocation's function left its results: the first of their slots (Exit::Returned).
    Slot const* results = nullptr;

    /// How execution ended abruptly (Exit::Trapped): a trap, an uncaught exception, or a host function's
    /// failure.
    std::optional<runtime::Abrupt> abrupt;

    /// The store's GC heap as the GC operations reach objects through it: read again after every safepoint
    /// that may move the heap (an allocation, a host call, a throw, a wait; reloadHeap()), as the registers'
    /// memory 0 is after a grow. The frames of an invocation share it, so a callee's allocation leaves it
    /// current for its caller.
    garbagecollection::HeapWindow heap;

    /// The store's write barrier (garbagecollection::CollectorTraits::barrier), fixed with its collector: a
    /// reference store is told to the store only where it is not BarrierKind::None (D4).
    garbagecollection::BarrierKind barrier;

    /// The store's supertype displays by TypeId (D11), which casts to a defined type and call_indirect's
    /// subtype check read: read again with the heap window (reloadHeap()), since a host function may intern
    /// types, which may move the index (never a display).
    runtime::DisplayIndex displays;

    /// The debug stop the invocation's code ran last: debug code alone writes and reads it.
    Word const* lastStop = nullptr;

    /// The invocation as a debugger sees it, in a store that has one; null otherwise.
    runtime::IDebuggedInvocation* debugged = nullptr;
};

/// Reads the store's heap window and its display index into @p context again (Context::heap,
/// Context::displays): what every safepoint that may move the heap, or intern types, does before guest code
/// reads an object or a display (Review Focus 2, 10).
/// @param context The invocation.
inline void reloadHeap(Context& context) noexcept
{
    context.heap = context.store.heapWindow();
    context.displays = context.store.displayIndex();
}

/// The first byte of the object at @p offset, through @p heap: valid until the next safepoint. In a debug
/// build the offset is checked against the window's bound (D12); it comes from the runtime, never from a
/// guest.
/// @param heap The heap window, current (reloadHeap()).
/// @param offset A struct's or an array's Ref::address.
/// @return The object's first byte.
[[nodiscard]] inline std::byte* objectIn(garbagecollection::HeapWindow const& heap,
                                         garbagecollection::HeapOffset offset) noexcept
{
    assert(uint64_t { offset - heap.start } < heap.bound);
    return heap.base + (offset - heap.start);
}

/// What an allocating GC operation asks allocateObject() for: an object of one type, every field or element
/// its default, which the operation then writes from its operands' slots.
struct ObjectRequest
{
    runtime::TypeId type = 0; ///< The struct or array type, as the store names it.
    /// The array's element count; 0 and unread for a struct.
    uint32_t length = 0;
};

/// One call, as its operation names it (CallTable).
struct CallSite
{
    CalleeKind callee = CalleeKind::Internal; ///< What names the callee.
    CallMode mode = CallMode::Call;           ///< Whether the callee replaces the caller's frame.
    uint32_t words = 0;        ///< The operation's code words: where the caller goes on after the call.
    uint32_t argumentSlot = 0; ///< The slot of the first argument, where the callee's frame begins.
    uint32_t operandSlot = 0;  ///< Table: the slot of the table index; Reference: of the reference.
    uint64_t index = 0;        ///< Internal: the code index; Import: the function index; Table and
                               ///< Reference: the type index the callee must have, as the module names it.
    uint64_t table = 0;        ///< Table: the table's index in the module.
};

/// Runs @p step, an out-of-line step (callFunction() and its siblings below, runOutOfLine<Id>()), on a copy
/// of the registers @p state, and takes the copy's registers back. A step updates the registers it is given
/// in place and returns only the flow, which comes back in a register where a whole step's registers would
/// come back through memory; the copy is what has its address taken, never the dispatch loop's own registers,
/// which a taken address would keep in memory across every call the loop makes.
/// @param state The registers; left as the step leaves them.
/// @param step The step.
/// @param arguments What the step takes after the registers.
/// @return The step's flow.
template <typename Step, typename... Arguments>
[[nodiscard]] inline Flow runStep(State& state, Step step, Arguments const&... arguments) noexcept
{
    auto registers = state;
    auto const flow = step(registers, arguments...);
    state = registers;
    return flow;
}

/// Calls the function @p site names, out of line, from the frame the registers @p state are of: the
/// executor resolves the callee (a table element or a reference is checked, and traps, before anything
/// else), then enters it through its one frame-entry routine, or runs a host function through
/// runtime::callHostFunction(). A Wasm callee's frame begins at the arguments; a tail call's replaces the
/// caller's.
/// @param state The registers, pc at the call operation; left at the callee's first operation, or at the
///        operation after the call once a host function returned.
/// @param site The call.
/// @return Flow::Continue, or how execution stops.
[[nodiscard]] Flow callFunction(State& state, CallSite const& site) noexcept;

/// Returns from the current frame, out of line: its results, at @p resultSlot, go to where its caller
/// passed the arguments, and the caller goes on after its call; the invocation's own function stops
/// execution instead (Flow::Returned, Context::results).
/// @param state The registers of the returning frame; left at the caller's.
/// @param resultSlot The first slot of its results.
/// @return Flow::Continue, or how execution stops.
[[nodiscard]] Flow returnFromFunction(State& state, uint32_t resultSlot) noexcept;

/// Runs memory.grow of memory @p memory of the current frame's instance, out of line: grows it through the
/// store (runtime::Store::growMemory()) by the pages in slot @p deltaSlot, writes the old size in pages, or
/// -1 of the memory's address type where the grow was refused, to slot @p resultSlot, and reads memory 0 into
/// the registers again where any memory grew. The pc stays at the operation.
/// @param state The registers; memory 0 read again where a memory grew.
/// @param resultSlot The slot of the result.
/// @param deltaSlot The slot of the pages to add.
/// @param memory The memory's index in the module.
/// @return Flow::Continue: it always goes on.
[[nodiscard]] Flow growMemory(State& state,
                              uint32_t resultSlot,
                              uint32_t deltaSlot,
                              uint32_t memory) noexcept;

/// A memory.atomic.wait its operation has checked and polled: what the store waits on.
struct AtomicWaitRequest
{
    runtime::SharedLinearMemory const* memory = nullptr; ///< The shared memory waited on.
    /// The effective address, checked against @ref checkedLength but not masked: waitOnStore() masks it
    /// itself, right where the store's wait reads it (runtime::maskedAtomicAddress()), so that the mask
    /// feeds the wait's address directly and check-spectre-select sees it do so, rather than through a field.
    uint64_t effective = 0;
    uint64_t checkedLength = 0;         ///< The memory's length as the address's check read it.
    runtime::ExpectedValue expected {}; ///< The value expected, and how wide.
    int64_t timeoutNanoseconds = 0;     ///< The timeout; negative waits forever.
};

/// Runs a checked and polled wait (@p request) through the store, out of line, from the current frame, whose
/// wait operation is at the pc: its frame stands at the wait's site meanwhile, so that a sweep another fiber
/// of the store runs while the wait suspends this one reads it there, as across a host call; the countdown is
/// the store's again meanwhile; and memory 0 is read into the registers again where a memory grew meanwhile.
/// Writes the wait's result code to slot @p resultSlot; the pc stays at the operation.
/// @param state The registers.
/// @param resultSlot The slot of the result.
/// @param request The wait.
/// @return Flow::Continue, or how execution stops: the wait's trap.
[[nodiscard]] Flow waitOnStore(State& state, uint32_t resultSlot, AtomicWaitRequest const& request) noexcept;

/// Runs throw, out of line: allocates an exception of tag @p tag of the current frame's instance, its payload
/// the tag's params' values from slot @p payloadSlot on, through runtime::Store::addException() with the
/// countdown committed before and reloaded after (a full arena sweeps, which polls), then unwinds it from the
/// operation (throwReference()). Traps with what the allocation traps with: ExceptionLimitExceeded, or a
/// sweep's poll's.
/// @param state The registers, pc at the throw; left at the operation a catch goes on at.
/// @param payloadSlot The first slot of the payload.
/// @param tag The tag's index in the module.
/// @return Flow::Continue, or how execution stops.
[[nodiscard]] Flow throwException(State& state, uint32_t payloadSlot, uint32_t tag) noexcept;

/// Runs throw_ref, out of line: traps with NullExceptionReference where the exnref in slot @p referenceSlot
/// is null; else unwinds its exception from the operation, frame by frame, until a catch clause takes it, as
/// the reference interpreter does: counting the labels, clauses and frames it passes and polling at
/// runtime::PollSite::Unwind at every runtime::UnwindPollItems of them; an exception no frame of the
/// invocation catches ends it, as runtime::Thrown.
/// @param state The registers, pc at the throw_ref; left at the operation a catch goes on at.
/// @param referenceSlot The first slot of the exnref.
/// @return Flow::Continue, or how execution stops.
[[nodiscard]] Flow throwReference(State& state, uint32_t referenceSlot) noexcept;

/// Allocates the object @p request names, out of line, from the current frame, whose allocating operation is
/// at the pc and is a site: the frame stands at it while the store allocates (runtime::Store::
/// allocateDefaultStruct(), runtime::Store::allocateArray()), so a collection the allocation runs reads, and
/// rewrites in place, the frame's locals and the operands its site names, the operation's own included. The
/// countdown is committed before and reloaded after (the allocation polls), and the heap window is read again
/// (reloadHeap()). The pc stays at the operation.
/// @param state The registers.
/// @param request The object: a struct type's, or an array type's and its length.
/// @return The new object; or its trap: AllocationLimitExceeded, or a poll's.
[[nodiscard]] std::expected<runtime::Ref, runtime::Trap> allocateObject(
    State& state, ObjectRequest const& request) noexcept;

/// Hands a debug stop to the store's debugger, out of line: the frame stands at the stop's site meanwhile,
/// the countdown is the store's, and the floating-point defaults are established again after, as across a
/// host call. A collection paused meanwhile is completed, polling, and memory 0 and the heap window are read
/// again, as the debugger may have changed either. The pc stays at the operation. Precondition: the store has
/// a debugger, and the invocation is one it was told of (Context::debugged).
/// @param state The registers.
/// @return Flow::Continue, or how execution stops: Trap{Interrupted} where the debugger ends the invocation,
///         or where a paused collection paused again.
[[nodiscard]] Flow debugStop(State& state) noexcept;

/// Drops data segment @p segment of the current frame's instance, as data.drop does, out of line: the
/// instance is the store's to change, which the registers reach only as const.
/// @param context The invocation.
/// @param segment The segment's index in the module.
void dropDataSegment(Context& context, uint32_t segment) noexcept;

/// Drops element segment @p segment of the current frame's instance, as elem.drop does, out of line.
/// @param context The invocation.
/// @param segment The segment's index in the module.
void dropElementSegment(Context& context, uint32_t segment) noexcept;

/// Stops execution with @p trap, out of line: commits the countdown to the store, as every way out of
/// running code does, and records the trap.
/// @param context The invocation.
/// @param stepsLeft The countdown.
/// @param trap Why it stops.
/// @return Flow::Trapped.
[[nodiscard]] Flow leaveTrapped(Context& context, uint64_t stepsLeft, runtime::Trap trap) noexcept;

/// Records the trap of @p flow, a trap's Flow (trapFlow()), and commits the countdown, as leaveTrapped()
/// does: what exitWith() returns for one, called in tail position, so that the dispatch it leaves keeps no
/// frame for it.
/// @param context The invocation.
/// @param stepsLeft The countdown.
/// @param flow The trap's Flow.
/// @return Exit::Trapped.
[[nodiscard]] Exit leaveTrapFlow(Context& context, uint64_t stepsLeft, Flow flow) noexcept;

/// The Exit a body's stopping Flow ends execution with, leaving the trap a trap's Flow names first
/// (leaveTrapFlow()): what every dispatch returns once a body stops.
/// Precondition: @p flow is not Flow::Continue.
/// @param context The invocation.
/// @param stepsLeft The countdown, as the body that stopped left it.
/// @param flow How the body stopped.
/// @return The Exit.
[[nodiscard]] inline Exit exitWith(Context& context, uint64_t stepsLeft, Flow flow) noexcept
{
    if (flow >= Flow::FirstTrapFlow) [[unlikely]]
        return leaveTrapFlow(context, stepsLeft, flow);
    return flow == Flow::Returned ? Exit::Returned : Exit::Trapped;
}

/// Stops execution with @p abrupt, out of line: commits the countdown to the store, as every way out of
/// running code does, and records how it ended.
/// @param context The invocation.
/// @param stepsLeft The countdown.
/// @param abrupt How it ends: a trap, or a host function's failure.
/// @return Flow::Trapped.
[[nodiscard]] Flow leaveAbruptly(Context& context, uint64_t stepsLeft, runtime::Abrupt abrupt) noexcept;

/// Stops execution as the invocation's function returns, out of line: commits the countdown to the store
/// and records where its results are.
/// @param context The invocation.
/// @param stepsLeft The countdown.
/// @param results The first slot of its results.
/// @return Flow::Returned.
[[nodiscard]] Flow leaveReturning(Context& context, uint64_t stepsLeft, Slot const* results) noexcept;

} // namespace isoline::interpreter
