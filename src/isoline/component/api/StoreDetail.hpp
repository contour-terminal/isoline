// SPDX-License-Identifier: Apache-2.0
#pragma once
// What the api's sources share about a store's state (the owns the host holds, how a runtime failure becomes
// a call's error): their own, never installed, and no part of the API.

#include <cstdint>
#include <expected>
#include <span>
#include <vector>

#include <isoline/api/Types.hpp>
#include <isoline/component/api/CallError.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/runtime/CallSides.hpp>
#include <isoline/component/runtime/ComponentStore.hpp>
#include <isoline/component/types/TypeArena.hpp>

namespace isoline::component::api::detail
{

/// The call error a runtime call failed with: a trap (Interrupted for the interrupter, R13) or a host
/// failure.
/// @param error The runtime's error.
/// @return It, as the API reports it.
[[nodiscard]] ComponentCallError fromRuntime(runtime::CallError error);

/// Whether a call or an instantiation of @p state runs, or its lockdown's release: what forbids moving its
/// store, and running its loop (LoopReentered).
/// @param state The store's state.
/// @return Whether one does.
[[nodiscard]] bool isBusyState(StoreState const& state) noexcept;

/// The host holds @p owns now: each is counted in the store's table, within maxHostOwns and the live-bytes
/// budget, or none is.
/// @param state The store's state.
/// @param owns The owns.
/// @return Nothing; or HostOwns or LiveValueBytes, nothing held.
[[nodiscard]] std::expected<void, canonical::Trap> hold(StoreState& state,
                                                        std::span<ResourceValue const> owns);

/// The host holds what a guest export returned it (@p results, whose types hold @p handles): the owns among
/// them in the store's table (R12), and the ends for no handle (P12 D11), to adopt as a host function's
/// arguments; together within maxHostOwns, the owns within the live-bytes budget; else none of either.
/// @param state The store's state.
/// @param results The results.
/// @param handles The handles their types hold.
/// @return Nothing; or HostOwns or LiveValueBytes, nothing held.
[[nodiscard]] std::expected<void, canonical::Trap> holdResults(StoreState& state,
                                                               canonical::Values const& results,
                                                               types::HandleContent handles);

/// The host gives up @p owns: each must be held (as often as it occurs), else nothing is taken.
/// @param state The store's state.
/// @param owns The owns.
/// @return Nothing; or the first own the host does not hold.
[[nodiscard]] std::expected<void, canonical::ValueError> release(StoreState& state,
                                                                 std::span<ResourceValue const> owns);

/// A HostFailure standing for the failure a host callee recorded in StoreState::pendingFailure.
/// @return It.
[[nodiscard]] isoline::api::HostFailure pendingMarker() noexcept;

/// @p error, or the failure a host callee of the call recorded instead (StoreState::pendingFailure). A call
/// that ends as the store unwinds leaves it alone: it is of the call whose failure locked the store down,
/// which takes it once the unwind is done (D13).
/// @param state The store's state.
/// @param error The call's error.
/// @return The error to report.
[[nodiscard]] ComponentCallError pendingOr(StoreState& state, ComponentCallError error);

/// The host holds the owns among the arguments a guest passed its host function (R12). When it cannot, the
/// owns, which left the guest's table, are the store's to destroy as it locks down (D13), and the call fails
/// ResourceExhausted (StoreState::pendingFailure).
/// @param state The store's state.
/// @param args The arguments.
/// @return Nothing; or the marker of the failure recorded (pendingMarker()).
[[nodiscard]] std::expected<void, isoline::api::HostFailure> holdArguments(StoreState& state,
                                                                           canonical::Values const& args);

/// Drops @p end, which no one holds: its peer is told it dropped (P12 Task 7b).
/// @param state The store's state.
/// @param end The end.
void dropEnd(StoreState& state, canonical::EndValue end) noexcept;

/// Drops those of @p unreturned, the ends one call of a host function was passed and its results do not
/// return, that the host did not adopt (the store holds them for no handle): their peers are told they
/// dropped (IHostFunctionPolicy::argumentEndsSettled()).
/// @param state The store's state.
/// @param unreturned The ends.
void dropUnclaimed(StoreState& state, std::span<canonical::EndValue const> unreturned) noexcept;

/// Checks the results a host function built: the owns among them go to the guest, so the host must hold each,
/// and holds it no more (IHostFunctionPolicy::checkResults()).
/// @param state The store's state.
/// @param results The results.
/// @return Nothing; or HostFailure{ArgumentMismatch} for an own the host does not hold.
[[nodiscard]] std::expected<void, isoline::api::HostFailure> releaseResults(StoreState& state,
                                                                            canonical::Values const& results);

/// Whether @p args fit the parameters of @p type in @p side: its arena, one root per parameter, each of the
/// parameter's type, every handle of its resource type.
/// @param state The store's state.
/// @param store The runtime store.
/// @param limits The caps a structural comparison of types runs under.
/// @param side The types the parameters are of.
/// @param type The function's type.
/// @param args The arguments.
/// @return Nothing; or ArgumentMismatch.
[[nodiscard]] std::expected<void, ComponentCallError> checkArguments(StoreState const& state,
                                                                     runtime::ComponentStore& store,
                                                                     ComponentLimits const& limits,
                                                                     runtime::InstanceSide const& side,
                                                                     types::FunctionTypeId type,
                                                                     canonical::Values const& args);

} // namespace isoline::component::api::detail
