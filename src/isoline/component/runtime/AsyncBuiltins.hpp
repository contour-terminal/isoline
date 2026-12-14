// SPDX-License-Identifier: Apache-2.0
#pragma once
// The canonical built-ins of the component model's async half (P12): `task.return` (Task 4); the task,
// subtask, waitable, backpressure, context and thread built-ins (Task 5).

#include <cstdint>
#include <expected>
#include <optional>
#include <span>

#include <isoline/api/Types.hpp>
#include <isoline/component/canonical/LiftLower.hpp>
#include <isoline/component/runtime/Builtins.hpp>
#include <isoline/component/runtime/CallSides.hpp>

namespace isoline::component::runtime
{

class ComponentStore;

/// `canon task.return` (definitions.py's canon_task_return, 2291-2302): checks the current task of the
/// binding's host, then hands the result to the host to deliver (IBuiltinHost::returnFromTask()).
/// @param binding The built-in's binding.
/// @param flatArgs The core arguments: the result's flattening.
/// @return Nothing; or CannotLeave while the defining instance's `may_leave` is cleared, TaskSynchronous
///         when the current task was lifted without `async` or runs on its caller's stack, or when there is
///         none, TaskReturnMismatch unless the result type, the string encoding and the memory, if it names
///         one, are the task's (Wasmtime 51's rule); or the delivery's error.
/// @throws std::bad_alloc When the host cannot allocate.
[[nodiscard]] std::expected<void, CallError> taskReturn(BuiltinBinding const& binding,
                                                        std::span<isoline::api::Value const> flatArgs);

/// A store's IBuiltinHost::returnFromTask(): lifts @p task's result from @p flatArgs (MaxFlatParams) with
/// @p binding's options and hands it to the task's caller (returnToCaller()).
/// @param store The store.
/// @param task The current task, which taskReturn() checked: it has a function.
/// @param binding The built-in's binding.
/// @param flatArgs The core arguments.
/// @return Nothing; or a lift's trap, TaskResolved, BorrowOutstanding, CannotEnter, or the caller's failure.
/// @throws std::bad_alloc When the host cannot allocate.
[[nodiscard]] std::expected<void, CallError> deliverTaskReturn(ComponentStore& store,
                                                               Task& task,
                                                               BuiltinBinding const& binding,
                                                               std::span<isoline::api::Value const> flatArgs);

/// `canon backpressure.inc` (definitions.py's canon_backpressure_inc, 2271-2276): one more reason for
/// @p instance to refuse new tasks.
/// @param host The store.
/// @param instance The instance whose core code called it.
/// @return Nothing; or BackpressureOverflow when the counter would reach MaxBackpressure, unchanged.
/// @throws std::bad_alloc When the trap's message cannot be stored.
[[nodiscard]] std::expected<void, Trap> backpressureInc(IBuiltinHost& host, uint32_t instance);

/// `canon backpressure.dec` (definitions.py's canon_backpressure_dec, 2278-2283): one reason fewer; the tasks
/// waiting to enter then run on a later tick.
/// @param host The store.
/// @param instance The instance whose core code called it.
/// @return Nothing; or BackpressureUnderflow at zero, unchanged.
/// @throws std::bad_alloc When the trap's message cannot be stored.
[[nodiscard]] std::expected<void, Trap> backpressureDec(IBuiltinHost& host, uint32_t instance);

/// `canon task.cancel` (definitions.py's canon_task_cancel, 2304-2311): the current task, whose cancellation
/// was delivered, resolves without results (Task::cancel()).
/// @param host The store.
/// @param instance The instance whose core code called it.
/// @return Nothing; or CannotLeave, TaskSynchronous for a task not lifted `async` (or none), or
///         Task::cancel()'s failure.
/// @throws std::bad_alloc When a trap's message cannot be stored.
[[nodiscard]] std::expected<void, CallError> taskCancel(IBuiltinHost& host, uint32_t instance);

/// `canon context.get` (definitions.py's canon_context_get, 2255-2262): the current thread's context slot.
/// @param host The store.
/// @param slot The slot, 0 or 1 (checked: validation admits no other).
/// @return Its value; or BlockSync off a thread, where no context lives (a start function).
/// @throws std::bad_alloc When the trap's message cannot be stored.
[[nodiscard]] std::expected<uint64_t, Trap> contextGet(IBuiltinHost& host, uint32_t slot);

/// `canon context.set` (definitions.py's canon_context_set, 2264-2269): sets the current thread's context
/// slot.
/// @param host The store.
/// @param slot The slot, 0 or 1 (checked).
/// @param value Its new value.
/// @return Nothing; or BlockSync off a thread.
/// @throws std::bad_alloc When the trap's message cannot be stored.
[[nodiscard]] std::expected<void, Trap> contextSet(IBuiltinHost& host, uint32_t slot, uint64_t value);

/// What `subtask.cancel` answers when the subtask did not resolve yet (definitions.py's BLOCKED).
inline constexpr auto SubtaskBlocked = uint32_t { 0xFFFF'FFFF };

/// `canon subtask.cancel` (definitions.py's canon_subtask_cancel, 2370-2391): requests the cancellation of
/// the subtask at @p index (requestCancellation()) and, without `async`, waits for its resolution.
/// @param store The store.
/// @param instance The instance whose core code called it.
/// @param async Whether it returns SubtaskBlocked rather than wait.
/// @param index The subtask's handle index.
/// @return The subtask's state, its resolution delivered; SubtaskBlocked when it is still unresolved; or
///         CannotLeave, UnknownHandle, WrongHandleType, SubtaskDelivered, CancelRequested,
///         WaitableSyncAndAsync while it is in a waitable set, BlockSync for a wait off a thread, or the
///         failure of a thread the cancellation ran.
/// @throws std::bad_alloc When a trap's message cannot be stored.
[[nodiscard]] std::expected<uint32_t, CallError> subtaskCancel(ComponentStore& store,
                                                               uint32_t instance,
                                                               canonical::AsyncOption async,
                                                               uint32_t index);

/// `canon subtask.drop` (definitions.py's canon_subtask_drop, 2395-2401): removes a subtask whose resolution
/// was delivered, and destroys it.
/// @param store The store.
/// @param instance The instance whose core code called it.
/// @param index The subtask's handle index.
/// @return Nothing; or CannotLeave, UnknownHandle, WrongHandleType, or DropUnresolvedSubtask.
/// @throws std::bad_alloc When a trap's message cannot be stored.
[[nodiscard]] std::expected<void, Trap> subtaskDrop(ComponentStore& store, uint32_t instance, uint32_t index);

/// `canon waitable-set.new` (definitions.py's canon_waitable_set_new, 2313-2317).
/// @param store The store.
/// @param instance The instance whose core code called it.
/// @return The new set's handle index; or CannotLeave, LiveValueBytes or Handles.
/// @throws std::bad_alloc When the set cannot be allocated.
[[nodiscard]] std::expected<uint32_t, Trap> waitableSetNew(ComponentStore& store, uint32_t instance);

/// `canon waitable-set.wait` (definitions.py's canon_waitable_set_wait and unpack_event, 2321-2335): the
/// current thread waits until a member of the set has an event, not cancellable (WaitableSet::wait()), and
/// writes the event's index and payload at @p pointer as two little-endian u32.
/// @param store The store.
/// @param binding The built-in's binding: its instance and its memory.
/// @param set The set's handle index.
/// @param pointer Where the event goes in the binding's memory.
/// @return The event's code; or CannotLeave, UnknownHandle, WrongHandleType, BlockSync off a thread, Unwound,
///         or UnalignedPointer or OutOfBounds as `store` traps.
/// @throws std::bad_alloc When a trap's message cannot be stored.
[[nodiscard]] std::expected<uint32_t, Trap> waitableSetWait(ComponentStore& store,
                                                            BuiltinBinding const& binding,
                                                            uint32_t set,
                                                            uint64_t pointer);

/// `canon waitable-set.poll` (definitions.py's canon_waitable_set_poll, 2339-2345): waitableSetWait()
/// without waiting: the event NONE (0, 0) when no member has one.
/// @param store The store.
/// @param binding The built-in's binding.
/// @param set The set's handle index.
/// @param pointer Where the event goes.
/// @return The event's code; or the traps of waitableSetWait() but BlockSync and Unwound.
/// @throws std::bad_alloc When a trap's message cannot be stored.
[[nodiscard]] std::expected<uint32_t, Trap> waitableSetPoll(ComponentStore& store,
                                                            BuiltinBinding const& binding,
                                                            uint32_t set,
                                                            uint64_t pointer);

/// `canon waitable-set.drop` (definitions.py's canon_waitable_set_drop, 2349-2355): removes and destroys a
/// set with neither members nor waiters.
/// @param store The store.
/// @param instance The instance whose core code called it.
/// @param set The set's handle index.
/// @return Nothing; or CannotLeave, UnknownHandle, WrongHandleType, DropSetWithMembers or
///         DropSetWithWaiters, the set kept.
/// @throws std::bad_alloc When a trap's message cannot be stored.
[[nodiscard]] std::expected<void, Trap> waitableSetDrop(ComponentStore& store,
                                                        uint32_t instance,
                                                        uint32_t set);

/// `canon waitable.join` (definitions.py's canon_waitable_join, 2359-2370): moves a waitable to a set, or out
/// of any with set 0.
/// @param host The store.
/// @param instance The instance whose core code called it.
/// @param waitable The waitable's handle index.
/// @param set The set's handle index, or 0.
/// @return Nothing; or CannotLeave, UnknownHandle, WrongHandleType, or WaitableSyncAndAsync while a thread
///         waits on the waitable synchronously (Wasmtime 51's words for it, which the suite asserts).
/// @throws std::bad_alloc When a trap's message cannot be stored, or the waitable's first join cannot
///         allocate its node.
[[nodiscard]] std::expected<void, Trap> waitableJoin(IBuiltinHost& host,
                                                     uint32_t instance,
                                                     uint32_t waitable,
                                                     uint32_t set);

/// `canon thread.index` (definitions.py's canon_thread_index, 2547-2552).
/// @param host The store.
/// @param instance The instance whose core code called it.
/// @return The current thread's index in its instance's thread table; or CannotLeave, or BlockSync off a
///         thread.
/// @throws std::bad_alloc When the trap's message cannot be stored.
[[nodiscard]] std::expected<uint32_t, Trap> threadIndex(IBuiltinHost& host, uint32_t instance);

/// `canon thread.new-indirect` (definitions.py's canon_thread_new_indirect, 2561-2575): a new thread of the
/// current task, suspended and registered in the instance's thread table, that calls the function at
/// @p element of the binding's table with @p closure, then leaves the table.
/// @param store The store.
/// @param binding The built-in's binding: its instance, table and start type (checked: both given).
/// @param element The function's index in the table.
/// @param closure Its argument: an i32's bits, or an i64's.
/// @return The thread's index; or CannotLeave, BlockSync without a task to belong to (a start function),
///         the core traps of call_indirect (UndefinedElement, UninitializedElement,
///         IndirectCallTypeMismatch), Threads, FiberStackBytes or FiberUnavailable.
/// @throws std::bad_alloc When the thread cannot be stored.
[[nodiscard]] std::expected<uint32_t, Trap> threadNewIndirect(ComponentStore& store,
                                                              BuiltinBinding const& binding,
                                                              uint64_t element,
                                                              uint64_t closure);

/// `canon thread.resume-later` (definitions.py's canon_thread_resume_later, 2579-2586): a later tick resumes
/// the suspended thread at @p thread.
/// @param host The store.
/// @param instance The instance whose core code called it.
/// @param thread The thread's index.
/// @return Nothing; or CannotLeave, UnknownThread, or ResumeNotSuspended.
/// @throws std::bad_alloc When the trap's message cannot be stored.
[[nodiscard]] std::expected<void, Trap> threadResumeLater(IBuiltinHost& host,
                                                          uint32_t instance,
                                                          uint32_t thread);

/// The six thread switches (definitions.py's canon_thread_suspend through canon_thread_yield_then_promote,
/// 2590-2641): whether the current thread suspends or yields, and what runs in its place.
enum class Switch : uint8_t
{
    Suspend,            ///< Suspends until an explicit resume.
    Yield,              ///< Lets every other ready thread run first.
    SuspendThenResume,  ///< Suspends, and runs the other thread, which must be suspended.
    YieldThenResume,    ///< Yields, and runs the other thread, which must be suspended.
    SuspendThenPromote, ///< Suspends, and runs the other thread if it is ready.
    YieldThenPromote,   ///< Yields, and runs the other thread if it is ready.
};

/// A thread switch of the current thread, which blocks not cancellable.
/// @param host The store.
/// @param instance The instance whose core code called it.
/// @param kind The switch.
/// @param other The other thread's index: given exactly for the four switches that name one (checked).
/// @return 0; or CannotLeave, BlockSync off a thread or on a seatless one (a call on its caller's stack,
///         which may not block), UnknownThread, ResumeNotSuspended (the other thread is not suspended, or a
///         promotion names the current one), or Unwound.
/// @throws std::bad_alloc When the trap's message cannot be stored.
[[nodiscard]] std::expected<uint32_t, Trap> threadSwitch(IBuiltinHost& host,
                                                         uint32_t instance,
                                                         Switch kind,
                                                         std::optional<uint32_t> other);

} // namespace isoline::component::runtime
