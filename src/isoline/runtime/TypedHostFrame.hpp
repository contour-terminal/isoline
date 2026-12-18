// SPDX-License-Identifier: Apache-2.0
#pragma once

// What a typed host function's thunk returns and is given (docs/design/typed-host-functions.md): apart from
// TypedHostFunction.hpp, so that the execution state, which holds a TypedHostFrame, needs no more than this.

#include <cstdint>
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

/// A thunk's status: the call returned.
inline constexpr auto TypedHostSucceeded = uint64_t { 0 };
/// A thunk's status: the call ended abruptly, its Abrupt left in TypedHostFrame::abrupt.
inline constexpr auto TypedHostAbrupt = uint64_t { 1 };

/// What a thunk is given besides its callable and its arguments: where what does not fit its result goes, and
/// what a context callable reaches. The execution state holds one, which every typed call of it shares.
struct TypedHostFrame
{
    /// Where the results go when there are several, or one is a V128: one cell each, in order.
    RawValue* results = nullptr;
    /// Where an abrupt end is left (TypedHostAbrupt).
    std::optional<Abrupt>* abrupt = nullptr;
    /// What a context callable is given (TypedHostKind::Context); null for a leaf's call.
    HostContext* context = nullptr;
};

static_assert(std::is_standard_layout_v<TypedHostFrame> && std::is_trivially_copyable_v<TypedHostFrame>);

} // namespace isoline::runtime
