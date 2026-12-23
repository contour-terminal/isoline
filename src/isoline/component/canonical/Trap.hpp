// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Assert.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <isoline/Inline.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/component/Limits.hpp>

namespace isoline::component::canonical
{

/// Why a component call trapped: the canonical ABI's trap_if conditions, the caps that end a call, and
/// a core trap that reached the component layer.
enum class TrapCode : uint8_t
{
    InvalidChar,         ///< A `char` of 0x110000 or more, or a surrogate.
    InvalidDiscriminant, ///< A variant's, option's, result's or enum's case past its last.
    UnalignedPointer,    ///< A pointer not aligned to what it points at.
    OutOfBounds,         ///< A range of guest memory past the memory's end.
    InvalidEncoding,     ///< A string's bytes not text in their encoding.
    LiveValueBytes,      ///< The store's live value bytes would pass ComponentLimits::maxLiveValueBytes.
    Handles,             ///< The store's handles would pass ComponentLimits::maxHandles.
    ResourceTypes,       ///< The store's resource types would pass ComponentLimits::maxResourceTypes.
    HostOwns,            ///< The owns the host holds would pass ComponentLimits::maxHostOwns.
    HostCallBytes,       ///< One host call's lifted arguments would pass its FunctionTypeSpec::maxCallBytes.
    Interrupted,         ///< The store's interrupter stopped the call: always this code, never Core (R13).
    CannotLeave,         ///< A component instance left while its `may_leave` was cleared.
    CannotEnter,         ///< A component instance entered while it may not be: locked down, or re-entered.
    UnknownHandle,       ///< A handle index no handle of the table has.
    WrongHandleType,     ///< A handle of another resource type than the one expected.
    BorrowOutstanding,   ///< A call returned while a handle it borrowed is still held.
    LendOutstanding,     ///< An own handle removed while it is lent.
    OwnExpected,         ///< A borrow handle lifted where an own is expected.
    WrongResource,       ///< A resource lowered as another resource type than its own.
    /// A borrow lowered into its implementor whose `(rep i64)` representation passes 32 bits: the i32
    /// every borrow flattens to (wasmparser 0.262) cannot hold it.
    RepresentationTooWide,
    UncaughtException, ///< A core exception no handler caught reached the component boundary.
    StoreDeleted,      ///< The component store is gone, or tearing down: what a host destructor's call meets.
    // The async canonical ABI's traps (P12): later tasks append their rows here, before Core.
    BlockSync,          ///< A synchronous task blocked before it returned, or something blocked off a fiber.
    Deadlock,           ///< The event loop has no thread it can run, and nothing outstanding to wait for.
    CallbackCode,       ///< A callback returned a code the ABI does not define.
    TaskResolved,       ///< A task resolved (`task.return`, or cancelled) a second time.
    TaskSynchronous,    ///< A built-in only an async task may call, called by a synchronous one.
    TaskReturnMismatch, ///< `task.return`'s type or options are not the current task's.
    TaskUnresolved,     ///< A task's last thread exited before the task resolved.
    Threads,            ///< The store's threads would pass ComponentLimits::maxThreads.
    FiberStackBytes,    ///< The store's fiber stacks would pass ComponentLimits::maxFiberStackBytes.
    FiberUnavailable,   ///< The host refused a fiber stack's mapping (not deterministic, like running out of
                        ///< memory).
    Unwound, ///< The store unwound a suspended thread at its lockdown or teardown (carried as a pending
             ///< trap).
    WaitableSyncAndAsync, ///< A waitable used synchronously while it is in a waitable set.
    DropSetWithWaiters,   ///< A waitable set dropped while a thread waits on it.
    DropSetWithMembers,   ///< A waitable set dropped while a waitable is in it (definitions.py's
                          ///< WaitableSet.drop).
    TaskNotCancelled,     ///< `task.cancel` called by a task whose cancellation was not delivered.
    StreamOpTooBig,       ///< A stream copy's count past Buffer.MAX_LENGTH.
    /// A copy on a stream or future end that is copying already, or a cancel while a thread waits on it.
    ConcurrentFutureStreamOp,
    ReadFromDroppedStream,    ///< A read from a stream end that was told its writable end dropped.
    WriteToDroppedStream,     ///< A write to a stream end that was told its readable end dropped.
    WriteToDroppedFuture,     ///< A write to a future end that wrote, or was told its readable end dropped.
    ReadFromDoneFuture,       ///< A read from a future end that read its value.
    IntraComponentNonNumeric, ///< A copy within one instance of a payload that is not a number.
    DropBusyStream,           ///< A stream end dropped while it copies.
    DropBusyFuture,           ///< A future end dropped while it copies.
    RemoveBusyStream,         ///< A stream end removed from its table while it copies.
    RemoveBusyFuture,         ///< A future end removed from its table while it copies.
    DropUnwrittenFuture,      ///< A writable future end dropped before it wrote its value.
    LiftDroppedStream,        ///< A stream end lifted after it was told its writable end dropped.
    LiftDoneFuture,           ///< A future end lifted after it read its value.
    LiftInWaitableSet,        ///< A stream or future end lifted while it is in a waitable set.
    LowerWrongEnd, ///< A host's stream or future value that is no idle, unheld end of the type lowered.
    ForwardBusy,   ///< A stream or future end forwarded while it copies.
    ForwardInWaitableSet,        ///< A stream or future end forwarded while it is in a waitable set.
    ForwardAfterWritableDropped, ///< A stream forwarded after it was told its writable end dropped.
    ForwardAfterReadableDropped, ///< A stream forwarded after it was told its readable end dropped.
    CancelWithoutCopy,           ///< A copy cancelled on an end that has none in progress.
    ResumeNotSuspended,    ///< A thread switch or resume named a thread that is not suspended, or itself.
    DropUnresolvedSubtask, ///< `subtask.drop` of a subtask whose resolution was not delivered.
    BackpressureOverflow,  ///< `backpressure.inc` would count to MaxBackpressure.
    BackpressureUnderflow, ///< `backpressure.dec` of a counter at zero.
    SubtaskDelivered,      ///< `subtask.cancel` of a subtask whose resolution was delivered.
    CancelRequested,       ///< `subtask.cancel` of a subtask whose cancellation was requested already.
    UnknownThread,         ///< A thread built-in named an index its instance's thread table does not hold.
    /// The host ran out of memory for a host call's records: an asynchronous call's, or the list of the ends
    /// among a call's arguments (not deterministic, like FiberUnavailable). A trap, unlike the core API's
    /// HostMemoryExhausted refusal: it locks the store down.
    HostCallOutOfMemory,
    /// A host stream's or future's producer or consumer failed (P12 D11): the HostFailure it reported is the
    /// call's, which the API records before the trap reaches the guest's built-in.
    HostEndFailed,
    /// `stream.forward` or `future.forward` of two ends whose peers are both the host's (P12 D11): no host
    /// serves another host, so the data would never move.
    ForwardHostToHost,
    Core, ///< A core trap (Trap::core), its message the core's.
};

/// The last TrapCode enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastTrapCode = TrapCode::Core;

/// The number of TrapCode enumerators, as LastTrapCode counts them.
inline constexpr auto TrapCodeCount = static_cast<std::size_t>(LastTrapCode) + 1;

/// One row of TrapCodeTable: a trap and its message.
struct TrapCodeRow
{
    TrapCode code; ///< The trap; equal to the row's index.
    /// Its message: each `{}` takes the trap's next argument (Trap::arguments), in order.
    std::string_view format;
};

/// Every trap's message, one row per TrapCode enumerator, in enumerator order.
///
/// One wording per trap: the component-model tests' (test/ at the pin) where they assert one, as a
/// prefix the values follow, else Isoline's own; the caps read as their LimitTable rows do. Other
/// suites word some traps differently; the wast runner maps each TrapCode to the texts it accepts
/// (Task 19), as CoreTrapWording does for core traps.
inline constexpr auto TrapCodeTable = std::to_array<TrapCodeRow>({
    { .code = TrapCode::InvalidChar, .format = "invalid `char` bit pattern {}" },
    { .code = TrapCode::InvalidDiscriminant, .format = "invalid variant discriminant {} of {} cases" },
    { .code = TrapCode::UnalignedPointer, .format = "unaligned pointer {} for an alignment of {}" },
    { .code = TrapCode::OutOfBounds, .format = "out of bounds of memory: {}" },
    { .code = TrapCode::InvalidEncoding, .format = "invalid {}" },
    { .code = TrapCode::LiveValueBytes,
      .format = LimitTable[static_cast<std::size_t>(ComponentLimit::LiveValueBytes)].message },
    { .code = TrapCode::Handles,
      .format = LimitTable[static_cast<std::size_t>(ComponentLimit::Handles)].message },
    { .code = TrapCode::ResourceTypes,
      .format = LimitTable[static_cast<std::size_t>(ComponentLimit::ResourceTypes)].message },
    { .code = TrapCode::HostOwns,
      .format = LimitTable[static_cast<std::size_t>(ComponentLimit::HostOwns)].message },
    { .code = TrapCode::HostCallBytes, .format = "host call arguments exceed the limit of {} bytes" },
    { .code = TrapCode::Interrupted, .format = "interrupted" },
    { .code = TrapCode::CannotLeave, .format = "cannot leave component instance" },
    { .code = TrapCode::CannotEnter, .format = "cannot enter component instance" },
    { .code = TrapCode::UnknownHandle, .format = "unknown handle index {}" },
    { .code = TrapCode::WrongHandleType,
      .format = "handle index {} used with the wrong type, expected {} but found {}" },
    { .code = TrapCode::BorrowOutstanding, .format = "borrow handles still remain at the end of the call" },
    { .code = TrapCode::LendOutstanding, .format = "cannot remove owned resource while borrowed" },
    { .code = TrapCode::OwnExpected, .format = "handle index {} is a borrow where an own is expected" },
    { .code = TrapCode::WrongResource, .format = "resource {} lowered as another resource type" },
    { .code = TrapCode::RepresentationTooWide,
      .format = "resource representation {} does not fit a borrow's i32" },
    { .code = TrapCode::UncaughtException, .format = "uncaught exception" },
    { .code = TrapCode::StoreDeleted, .format = "component store is gone" },
    { .code = TrapCode::BlockSync, .format = "cannot block a synchronous task before returning" },
    { .code = TrapCode::Deadlock, .format = "deadlock detected: event loop cannot make further progress" },
    { .code = TrapCode::CallbackCode, .format = "unsupported callback code" },
    { .code = TrapCode::TaskResolved, .format = "task already resolved" },
    { .code = TrapCode::TaskSynchronous, .format = "`{}` called by a synchronous task" },
    { .code = TrapCode::TaskReturnMismatch,
      .format = "invalid `task.return` signature and/or options for current task" },
    { .code = TrapCode::TaskUnresolved, .format = "task exited without resolving" },
    { .code = TrapCode::Threads,
      .format = LimitTable[static_cast<std::size_t>(ComponentLimit::Threads)].message },
    { .code = TrapCode::FiberStackBytes,
      .format = LimitTable[static_cast<std::size_t>(ComponentLimit::FiberStackBytes)].message },
    { .code = TrapCode::FiberUnavailable, .format = "fiber stack unavailable: {}" },
    { .code = TrapCode::Unwound, .format = "thread unwound by its store" },
    // Wasmtime 51's environ/src/trap_encoding.rs.
    { .code = TrapCode::WaitableSyncAndAsync,
      .format = "waitable cannot be used synchronously while added to a waitable set" },
    { .code = TrapCode::DropSetWithWaiters, .format = "cannot drop waitable set with waiters" },
    // definitions.py's trap_if(len(self.elems) > 0), which no spec suite asserts; Wasmtime 51 has no such
    // trap.
    { .code = TrapCode::DropSetWithMembers, .format = "cannot drop waitable set with members" },
    { .code = TrapCode::TaskNotCancelled,
      .format = "`task.cancel` called by task which has not been cancelled" },
    // The streams' and futures' (Task 6): Wasmtime 51's trap_encoding.rs, vm/component/handle_table.rs and
    // concurrent/futures_and_streams.rs.
    { .code = TrapCode::StreamOpTooBig, .format = "stream read/write count too large" },
    { .code = TrapCode::ConcurrentFutureStreamOp,
      .format = "cannot have concurrent operations active on a future/stream" },
    { .code = TrapCode::ReadFromDroppedStream,
      .format = "cannot read from stream after being notified that the writable end dropped" },
    { .code = TrapCode::WriteToDroppedStream,
      .format = "cannot write to stream after being notified that the readable end dropped" },
    { .code = TrapCode::WriteToDroppedFuture,
      .format = "cannot write to future after previous write succeeded or readable end dropped" },
    { .code = TrapCode::ReadFromDoneFuture,
      .format = "cannot read from future after previous read succeeded" },
    { .code = TrapCode::IntraComponentNonNumeric,
      .format = "cannot read from and write to intra-component future/stream with non-numeric payload" },
    { .code = TrapCode::DropBusyStream, .format = "cannot drop busy stream" },
    { .code = TrapCode::DropBusyFuture, .format = "cannot drop busy future" },
    { .code = TrapCode::RemoveBusyStream, .format = "cannot remove busy stream" },
    { .code = TrapCode::RemoveBusyFuture, .format = "cannot remove busy future" },
    { .code = TrapCode::DropUnwrittenFuture,
      .format = "cannot drop future write end without first writing a value" },
    { .code = TrapCode::LiftDroppedStream,
      .format = "cannot lift stream after being notified that the writable end dropped" },
    { .code = TrapCode::LiftDoneFuture, .format = "cannot lift future after previous read succeeded" },
    { .code = TrapCode::LiftInWaitableSet, .format = "cannot lift {} while it's in a waitable set" },
    // Isoline's own: only a host's value reaches it (Wasmtime 51 checks one in host_reader_take() and
    // typecheck_lowered_transmit()).
    { .code = TrapCode::LowerWrongEnd,
      .format = "cannot lower {}: it is gone, held by an instance, or of another type" },
    { .code = TrapCode::ForwardBusy, .format = "cannot forward busy {}" },
    { .code = TrapCode::ForwardInWaitableSet, .format = "cannot forward {} while it's in a waitable set" },
    { .code = TrapCode::ForwardAfterWritableDropped,
      .format = "cannot forward stream after being notified that the writable end dropped" },
    { .code = TrapCode::ForwardAfterReadableDropped,
      .format = "cannot forward stream after being notified that the readable end dropped" },
    { .code = TrapCode::CancelWithoutCopy, .format = "stream or future {} cancelled when no {} is pending" },
    { .code = TrapCode::ResumeNotSuspended, .format = "cannot resume thread which is not suspended" },
    { .code = TrapCode::DropUnresolvedSubtask, .format = "cannot drop a subtask which has not yet resolved" },
    { .code = TrapCode::BackpressureOverflow, .format = "backpressure counter overflow" },
    { .code = TrapCode::BackpressureUnderflow, .format = "backpressure counter underflow" },
    { .code = TrapCode::SubtaskDelivered, .format = "subtask has already delivered its resolution" },
    { .code = TrapCode::CancelRequested, .format = "subtask cancellation was already requested" },
    { .code = TrapCode::UnknownThread, .format = "unknown thread index {}" },
    { .code = TrapCode::HostCallOutOfMemory, .format = "out of host memory for a host call" },
    { .code = TrapCode::HostEndFailed, .format = "a host stream or future end failed" },
    { .code = TrapCode::ForwardHostToHost, .format = "cannot forward a host's {} to a host" },
    { .code = TrapCode::Core, .format = "{}" },
});

/// The number of `{}` in @p format.
/// @param format A TrapCodeTable format.
/// @return How many arguments it takes.
[[nodiscard]] constexpr std::size_t placeholderCount(std::string_view format) noexcept
{
    // Split at each placeholder: one piece more than placeholders, and none for an empty format.
    auto pieces = std::size_t { 0 };
    for ([[maybe_unused]] auto const piece: std::views::split(format, std::string_view { "{}" }))
        ++pieces;
    return pieces == 0 ? 0 : pieces - 1;
}

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: TrapCodeTable)
        {
            if (static_cast<std::size_t>(row.code) != index)
                return false;
            // Every brace is half of a placeholder, so that message() substitutes nothing else.
            auto braces = std::size_t { 0 };
            for (auto const character: row.format)
                braces += character == '{' || character == '}' ? 1 : 0;
            if (braces != 2 * placeholderCount(row.format))
                return false;
            ++index;
        }
        return index == TrapCodeCount;
    }(),
    "TrapCodeTable must hold one row per TrapCode, at the index of its enumerator, with only {} braces");

/// The row of @p code.
/// @param code A trap.
/// @return Its TrapCodeTable row.
[[nodiscard]] constexpr TrapCodeRow const& trapCodeRow(TrapCode code) noexcept
{
    return TrapCodeTable[static_cast<std::size_t>(code)];
}

/// A component trap: why, and the values its message carries.
struct Trap
{
    TrapCode code = TrapCode::Core; ///< Why.
    /// The values its message carries, one per `{}` of its row's format, in order: "5" for
    /// `unknown handle index 5`.
    std::vector<std::string> arguments {};
    /// For Core, the core trap; else empty.
    std::optional<isoline::api::TrapCode> core {};

    /// The trap's text: its row's format, each `{}` replaced by the next argument.
    /// @return It (checked: one argument per placeholder).
    /// @throws std::bad_alloc When the text cannot be stored.
    [[nodiscard]] std::string message() const;

    /// Two traps are equal when every member is.
    bool operator==(Trap const&) const = default;
};

static_assert(std::is_nothrow_move_constructible_v<Trap> && std::is_nothrow_move_assignable_v<Trap>,
              "PendingTrap::raise() moves a Trap in a noexcept function");

/// A trap of @p code whose arguments are @p values, each formatted with `{}`.
/// @param code Why.
/// @param values One per placeholder of its row's format (checked).
/// @return The trap.
/// @throws std::bad_alloc When the arguments cannot be stored.
template <typename... Args>
[[nodiscard]] ISOLINE_COLD Trap trapOf(TrapCode code, Args const&... values)
{
    auto trap = Trap { .code = code, .arguments = { std::format("{}", values)... } };
    Require(trap.arguments.size() == placeholderCount(trapCodeRow(code).format));
    return trap;
}

/// The component trap a core trap is: Interrupted for an interrupt (R13), else Core carrying the core
/// trap's code and its spec message.
/// @param trap A core trap that ended a core call the component layer made.
/// @return The component trap.
/// @throws std::bad_alloc When its message cannot be stored.
[[nodiscard]] Trap fromCore(isoline::api::Trap const& trap);

/// The core trap a component trap crosses core frames as (A4): HostTrap, which P3 reserves for the
/// embedder and every engine hands back unchanged.
/// @return Trap{HostTrap}.
[[nodiscard]] constexpr isoline::api::Trap carrierTrap() noexcept
{
    return isoline::api::Trap { isoline::api::TrapCode::HostTrap };
}

/// The carrier (I3): a trap raised in a lowered function or a built-in is stored here while it crosses
/// core frames as carrierTrap(), and the component call that sees the core call fail with it takes it
/// back. One per component store, which runs one call at a time.
class PendingTrap
{
  public:
    /// Stores @p trap, unless a trap is pending already: the first trap raised ends the call, so a later
    /// one (raised while a host unwinds the first) is dropped.
    /// @param trap The trap.
    void raise(Trap trap) noexcept;

    /// Takes the pending trap.
    /// @return It, once; empty when none is pending.
    [[nodiscard]] std::optional<Trap> take() noexcept;

    /// Whether a trap is pending.
    /// @return true between a raise() and the take() that returns it.
    [[nodiscard]] bool isPending() const noexcept { return _trap.has_value(); }

    /// The pending trap, left where it is.
    /// @return It, valid until take(); null when none is pending.
    [[nodiscard]] Trap const* peek() const noexcept { return _trap ? &*_trap : nullptr; }

  private:
    std::optional<Trap> _trap {};
};

} // namespace isoline::component::canonical
