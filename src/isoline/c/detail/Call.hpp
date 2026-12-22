// SPDX-License-Identifier: Apache-2.0
//
// Calls into the guest from C (plan P17a, Task 15): the one path wasm_func_call(), isoline_func_call() and
// isoline_caller_invoke() share, and how its failure becomes a trap.
//
// A call is refused before the guest runs (an error), or it runs and returns or ends abruptly (a trap). A
// trap a host function returned comes back by identity (D4): the callback's trap is parked in its store's
// slots and the host function ends with HostFailure{Embedder, code = the slot's token}; the call that sees
// that failure with a live token claims the parked trap and hands its caller that same object.
#pragma once

#include <memory>
#include <span>

#include <isoline/api/CallError.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/c/detail/ReentrancyRows.hpp>
#include <isoline/c/detail/StoreContext.hpp>
#include <isoline/c/detail/Trap.hpp>
#include <isoline/c/isoline.h>

namespace isoline::c::detail
{

/// What a call into the guest came to: refused (an error, owned by the caller), or run, to its end or to a
/// trap (owned by the caller). A call that ran to its end and could not hand over a result is an error too,
/// of code RESULT_UNAVAILABLE.
struct CallOutcome
{
    /// Why it was refused before the guest ran, or (RESULT_UNAVAILABLE) why its results could not be handed
    /// over after it returned; null when it ran and its results were written.
    isoline_error_t* refusal = nullptr;
    TrapPtr trap; ///< How it ended abruptly; null when it returned or was refused.
};

/// Calls @p function, of @p context's store, with @p arguments, writing its results to @p results.
/// @tparam CValue wasm_val_t or isoline_val_t.
/// @param context The store, alive and not deleted; the caller holds it for the whole call (D3).
/// @param arguments One per parameter; their references stay the caller's.
/// @param results One per result; written, each the caller's, only when the call returned.
/// @return The outcome. Throws std::bad_alloc when the host has no memory for a value or the trap.
template <typename CValue>
[[nodiscard]] auto callFunction(StoreContext& context,
                                wasm_func_t const& function,
                                std::span<CValue const> arguments,
                                std::span<CValue> results) -> CallOutcome;

extern template auto callFunction<wasm_val_t>(StoreContext&,
                                              wasm_func_t const&,
                                              std::span<wasm_val_t const>,
                                              std::span<wasm_val_t>) -> CallOutcome;
extern template auto callFunction<isoline_val_t>(StoreContext&,
                                                 wasm_func_t const&,
                                                 std::span<isoline_val_t const>,
                                                 std::span<isoline_val_t>) -> CallOutcome;

/// The trap @p error stands for: the parked trap of a host function, by its token, when one is live (the same
/// object, its message intact); else a trap that says how the call ended.
/// @param context The store the call ran in.
/// @return The trap, owned by the caller. Throws std::bad_alloc when the host has no memory for it.
[[nodiscard]] auto trapOf(StoreContext& context, api::CallError const& error) -> TrapPtr;

/// The trap a wasm_ function, which has no other channel, reports a refusal with: of failure
/// ISOLINE_CALL_FAILURE_ARGUMENT_MISMATCH and @p refusal's message, which it deletes.
/// @return The trap, owned by the caller; null out of host memory.
[[nodiscard]] auto trapOfRefusal(isoline_error_t* refusal) noexcept -> wasm_trap_t*;

/// The error of code CALL that holds @p trap (isoline_error_trap()), for a caller that takes no trap.
/// @return The error, owned by the caller; never null.
[[nodiscard]] auto errorOfTrap(TrapPtr trap) noexcept -> isoline_error_t*;

/// The refusal of an entry of @p entry's family into @p context's store while a call into it is in progress,
/// as ReentrancyRows says.
/// @return REENTRANT_CALL, owned by the caller, when its row refuses it and a call is in progress; null
/// otherwise.
[[nodiscard]] auto refuseReentry(StoreContext const& context, Reentry entry) noexcept -> isoline_error_t*;

/// The type a value is of, as far as its kind says: a number's or the vector's type, or the nullable top of
/// a reference's hierarchy (its view's, for a reference viewed by the other hierarchy).
[[nodiscard]] auto typeOfValue(api::Value const& value) noexcept -> binary::ValueType;

} // namespace isoline::c::detail
