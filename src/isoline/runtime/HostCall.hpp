// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>

#include <isoline/binary/Types.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/ContextSlot.hpp>
#include <isoline/runtime/Instantiate.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/TypedHostFrame.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::runtime
{

/// Runs one host frame, after the FunctionEntry poll its caller took: the one path from an executor
/// into IHostFunction::call(), so that every engine charges, escapes, scopes, checks and polls a host
/// call alike.
///
/// In order, where the store has object types (Store::hasObjectTypes(); without one no GC object exists, and
/// neither is done), it opens a root scope of the call's own (HostRootScope) and hands each GC object among
/// the arguments to the host as a handle in it (D9); it charges the frame's static cost (hostFrameCost()) to
/// the store, escapes every argument (Store::markEscaped(): an exnref handed to a host may be kept past its
/// frame), fills @p results with the default of each result type, calls the host function under a
/// HostCallScope, checks how it ended abruptly (checkHostAbrupt()), gives the charge back, and polls at
/// PollSite::HostReturn whatever the host returned: an interrupt there replaces the outcome, so a host that
/// absorbed a nested Interrupted cannot extend the call, and only there can a collection be paused, which it
/// completes first. Then it meets
/// the host's return as a safepoint (Store::hostReturnSafepoint()), its results still handles, and only past
/// it resolves them and checks them against the result types (checkHostOutcome()). A Thrown it returns is an
/// exception the store holds, which the executor throws on in the Wasm caller; unwinding it is the
/// executor's.
///
/// Precondition (checked): @p function is a host function; @p args and @p results are exactly as wide as
/// its params and results; the host function returns on the execution context it was called on (a switch
/// onto another, ExecutionContextSwitch, ended before it returned).
/// @param store The store it runs in.
/// @param executor What executes the guest code the host may invoke through its HostContext.
/// @param function The host function.
/// @param caller The instance whose code called it; nullopt when the embedder did.
/// @param args Its arguments, of its params' types.
/// @param results Receives its results.
/// @return Nothing, @p results written; or how it ended abruptly: Trap{AllocationLimitExceeded} when its
///         arguments need more handles than StoreLimits::maxHostRoots allows (nothing else done),
///         Trap{CallStackExhausted} when its frame does not fit (nothing else done), the trap of the
///         HostReturn poll or of the safepoint, HostFailure{ResultMismatch} for a result handle that does
///         not resolve, or the checked outcome of the
///         host function.
[[nodiscard]] std::expected<void, Abrupt> callHostFunction(Store& store,
                                                           ICodeExecutor& executor,
                                                           FunctionInstance const& function,
                                                           std::optional<uint32_t> caller,
                                                           std::span<Value const> args,
                                                           std::span<Value> results) noexcept;

/// Runs one typed host function's frame, after the FunctionEntry poll its caller took: callHostFunction()'s
/// order without the values, which the typed callable takes and returns itself (no escape, as it takes no
/// reference; no check of its numbers, as their types are static, but an exception it throws is checked as a
/// generic one's is: checkHostAbrupt()). In a store with object types, as callHostFunction(), in a root scope
/// of its own, which releases what the host took during the call (P20 D9), and with a safepoint at its return
/// (D5).
/// @param store The store it runs in.
/// @param executor What executes the guest code the host may invoke through its HostContext.
/// @param caller The instance whose code called it.
/// @param cost Its frame's static cost (hostFrameCost() of its type).
/// @param body Calls it.
/// @param data What @p body is given.
/// @return Nothing; or how it ended abruptly, as callHostFunction() says.
[[nodiscard]] std::expected<void, Abrupt> callTypedHost(Store& store,
                                                        ICodeExecutor& executor,
                                                        std::optional<uint32_t> caller,
                                                        uint64_t cost,
                                                        TypedHostBody body,
                                                        void* data) noexcept;

/// The type of a function that makes @p access.
/// @param access What it reads or writes.
/// @return () -> (t) for a get, (t) -> () for a set, t being the access's core type.
[[nodiscard]] inline binary::FuncType contextSlotType(ContextSlotAccess access)
{
    auto const carried = access.width == ContextSlotWidth::Bits64 ? binary::I64 : binary::I32;
    if (access.direction == ContextSlotDirection::Get)
        return binary::FuncType { .params = {}, .results = { carried } };
    return binary::FuncType { .params = { carried }, .results = {} };
}

/// Makes the function of `canon context.get` or `canon context.set`: added to a store under its core type (a
/// get is () -> (t), a set (t) -> ()), it is one every engine calls with callContextSlot().
/// @param access What it reads or writes; its slot is below ContextSlotCount (checked).
/// @return The host function, whose IHostFunction::contextSlot() is @p access.
/// @throws std::bad_alloc When the host has no memory for it.
[[nodiscard]] std::shared_ptr<IHostFunction> makeContextSlotFunction(ContextSlotAccess access);

/// Calls a function of FunctionInstance::contextSlot, whoever its caller is: what an executor does in place
/// of the FunctionEntry poll and callHostFunction(). It is no host call: it polls nowhere, so it takes no
/// step and no observer sees it; it charges no frame, so it cannot fail; and it runs no code of the host.
///
/// Precondition (checked): a component thread's code runs (Store::contextSlots() is not null), and @p args
/// and @p results are as wide as the access's core type.
/// @param store The store it runs in, whose current thread's slots it accesses.
/// @param access The access.
/// @param args Its arguments: a set's value; none for a get.
/// @param results Receives its results: a get's value; none for a set.
void callContextSlot(Store& store,
                     ContextSlotAccess access,
                     std::span<Value const> args,
                     std::span<Value> results) noexcept;

} // namespace isoline::runtime
