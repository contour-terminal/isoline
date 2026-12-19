// SPDX-License-Identifier: Apache-2.0
#pragma once

// What a typed host function's thunk returns and is given (docs/design/typed-host-functions.md): apart from
// TypedHostFunction.hpp, so that the execution state, which holds a TypedHostFrame, needs no more than this.

#include <cstdint>
#include <expected>
#include <optional>
#include <type_traits>

#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/RawValue.hpp>

namespace isoline::runtime
{

class HostContext;

/// What a thunk returns, shaped as a runtime stub's result (two 64-bit words), so that generated code calls
/// it as it calls a stub on every host convention.
struct TypedHostResult
{
    /// TypedHostSucceeded, or TypedHostAbrupt: the call ended abruptly, its Abrupt in TypedHostFrame::abrupt.
    uint64_t status = 0;
    /// The one result's bits, zero-extended, where the signature has one that is not a V128; else 0.
    uint64_t value = 0;
};
static_assert(std::is_trivially_copyable_v<TypedHostResult>
              && sizeof(TypedHostResult) == 2 * sizeof(uint64_t));

/// A thunk's status: a leaf's call returned; its HostReturn poll is the caller's to take.
inline constexpr auto TypedHostSucceeded = uint64_t { 0 };
/// A thunk's status: a leaf's call ended abruptly, its Abrupt left in TypedHostFrame::abrupt, pending once
/// the caller took the HostReturn poll (whose own trap replaces it).
inline constexpr auto TypedHostAbrupt = uint64_t { 1 };
/// A thunk's status: a context callable's call ended abruptly, already pending (its polls taken).
inline constexpr auto TypedHostPending = uint64_t { 2 };
/// A thunk's status: a context callable threw an exception that a Wasm frame catches: ExecutionState::resume
/// says where (StubStatus::Resume's).
inline constexpr auto TypedHostResumed = uint64_t { 3 };
/// A thunk's status: a context callable's call returned, its HostReturn poll taken.
inline constexpr auto TypedHostContextReturned = uint64_t { 4 };

/// The low bit of a dispatch row's context (runtime::FunctionDispatch::context) that marks its record a
/// context callable's: the record is aligned past it, and a leaf's row holds the record untagged.
inline constexpr auto TypedHostContextTag = std::uintptr_t { 1 };

/// A typed context callable's call (docs/design/typed-host-functions.md): it calls the callable with the
/// HostContext it is given and keeps its results in @p data.
using TypedHostBody = std::expected<void, Abrupt> (*)(HostContext& context, void* data) noexcept;

/// What a thunk is given besides its callable and its arguments: where what does not fit its result goes, and
/// what a context callable reaches. The execution state holds one, which every typed call of it shares.
struct TypedHostFrame
{
    /// Where the results go when there are several, or one is a V128: one cell each, in order.
    RawValue* results = nullptr;
    /// Where an abrupt end is left (TypedHostAbrupt).
    std::optional<Abrupt>* abrupt = nullptr;
    /// The InstanceContext of the code that calls a context callable, which the adapter writes before its
    /// call (TypedHostKind::Context): its caller, as HostContext::callerInstance() says.
    void const* caller = nullptr;
    /// The executor's frame around a context callable's call, which the thunk calls with the frame, the
    /// frame's static cost, the body that calls the callable, and its data: it settles the budget, runs
    /// runtime::callTypedHost(), and returns TypedHostContextReturned, TypedHostPending or TypedHostResumed.
    TypedHostResult (*runContext)(TypedHostFrame* frame,
                                  uint64_t cost,
                                  TypedHostBody body,
                                  void* data) noexcept = nullptr;
    /// The status of a call whose one result is a V128, which comes back whole in TypedHostResult's two words
    /// (the low 64 bits first): left here where it is not TypedHostSucceeded, which the adapter clears once
    /// it read it.
    uint64_t vectorStatus = TypedHostSucceeded;
};

static_assert(std::is_standard_layout_v<TypedHostFrame> && std::is_trivially_copyable_v<TypedHostFrame>);

} // namespace isoline::runtime
