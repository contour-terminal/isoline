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

} // namespace isoline::component::runtime
