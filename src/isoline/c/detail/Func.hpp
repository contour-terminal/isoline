// SPDX-License-Identifier: Apache-2.0
//
// What wasm.h's and func.h's function constructors share: a host function defined over a callback.
#pragma once

#include <expected>
#include <memory>
#include <optional>

#include <isoline/c/detail/Callback.hpp>
#include <isoline/c/detail/CallbackHostFunction.hpp>
#include <isoline/c/detail/Handles.hpp>
#include <isoline/c/isoline.h>

namespace isoline::c::detail
{

/// Defines a host function of @p store, of @p type, whose body is @p body.
/// @param body The callback; none for a NULL callback, which is refused.
/// @param finalizer Finalizes the callback's environment: with the store, or at once when nothing is defined.
/// @return The function, owned by the caller; INVALID_ARGUMENT for NULL or a type naming a concrete heap,
///         REENTRANT_CALL while the store runs a call, STORE_DELETED, LIMIT_EXCEEDED, owned by the caller.
///         Throws std::bad_alloc when the host has no memory for it, @p finalizer then having run.
[[nodiscard]] auto defineCallback(wasm_store_t* store,
                                  wasm_functype_t const* type,
                                  std::optional<CallbackHostFunction::Body> body,
                                  Finalizer finalizer)
    -> std::expected<std::unique_ptr<wasm_func_t>, isoline_error_t*>;

/// The one immortal trap: what a function that would return a trap returns when the host has no memory for
/// one, of failure ISOLINE_CALL_FAILURE_HOST_FAILURE and a message saying so. It is made before main() runs,
/// so handing it out needs no memory, and it is never deleted nor written: every delete a caller's object
/// may reach goes through deleteObject() (wasm_trap_delete(), wasm_ref_delete(), a value's reference, and
/// the C layer's own TrapPtr, which a callback's returned trap or an error holding it is), and it keeps no
/// host info.
/// @return The trap; never null.
[[nodiscard]] auto hostMemoryExhaustedTrap() noexcept -> wasm_trap_t*;

} // namespace isoline::c::detail
