// SPDX-License-Identifier: Apache-2.0
#pragma once
// The canonical built-ins of the component model's async half (P12): `task.return` (Task 4), the rest as
// Task 5 adds them.

#include <expected>
#include <span>

#include <isoline/api/Types.hpp>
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

} // namespace isoline::component::runtime
