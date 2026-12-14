// SPDX-License-Identifier: Apache-2.0
#pragma once
// What the core functions of the async half's built-ins share (P12): the host function that runs a
// built-in's operation and writes its one result, the decoding of their core arguments, and the checks every
// one of them makes first. AsyncBuiltins.cpp and StreamBuiltins.cpp make their core functions of it.

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <span>

#include <isoline/api/Types.hpp>
#include <isoline/component/canonical/Layout.hpp>
#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/runtime/Builtins.hpp>
#include <isoline/component/runtime/CallSides.hpp>

namespace isoline::component::runtime
{

class ComponentStore;
class Thread;

/// What a built-in's core function runs: its core arguments in, its one result (an i32's or an i64's bits)
/// out if it has one.
using AsyncOperation =
    std::function<std::expected<std::optional<uint64_t>, CallError>(std::span<isoline::api::Value const>)>;

/// The core i32 type.
inline constexpr auto CoreI32 = isoline::api::ValueType { .kind = isoline::api::ValueKind::I32 };

/// The core type of a pointer of @p pointer.
/// @param pointer The memory's pointer type.
/// @return i64 for a 64-bit memory, else i32.
[[nodiscard]] isoline::api::ValueType pointerValueType(canonical::PointerType pointer) noexcept;

/// The core type of a built-in taking @p params i32s and returning @p results.
/// @param params Its parameters.
/// @param results Its results.
/// @return The type.
/// @throws std::bad_alloc When it cannot be allocated.
[[nodiscard]] isoline::api::FuncType i32Type(std::size_t params, std::size_t results);

/// A built-in's core function of type @p type running @p operation: a trap it fails with crosses the core
/// frames as carrierTrap(), kept in the binding host's IBuiltinHost::pendingTrap(); its one result, if the
/// type has one, is written as an i32's or an i64's bits.
/// @param binding The built-in's binding.
/// @param type Its core type, of at most one result.
/// @param operation What it runs.
/// @return The function.
/// @throws std::bad_alloc When it cannot be allocated.
[[nodiscard]] BuiltinFunction asyncBuiltin(BuiltinBinding const& binding,
                                           isoline::api::FuncType type,
                                           AsyncOperation operation);

/// The bits of an i32 or an i64 core argument.
/// @param value The argument (checked: an i32 or an i64).
/// @return Its bits, zero-extended.
[[nodiscard]] uint64_t bitsOf(isoline::api::Value const& value) noexcept;

/// A handle or thread index a built-in took as its i32 argument.
/// @param value The argument (checked: it fits 32 bits).
/// @return The index.
[[nodiscard]] uint32_t indexArgument(isoline::api::Value const& value) noexcept;

/// The store a built-in reaching past IBuiltinHost is bound to.
/// @param binding Its binding (checked: it has a store).
/// @return The store.
[[nodiscard]] ComponentStore& storeOf(BuiltinBinding const& binding) noexcept;

/// Nothing, as an operation without a result returns it.
/// @param outcome The operation's outcome.
/// @return No result, or its trap.
[[nodiscard]] std::expected<std::optional<uint64_t>, CallError> noResult(std::expected<void, Trap> outcome);

/// An operation's one result, or its error.
/// @param outcome The operation's outcome.
/// @return Its value as a core result's bits, or its error.
template <typename T, typename E>
[[nodiscard]] std::expected<std::optional<uint64_t>, CallError> oneResult(std::expected<T, E> outcome)
{
    if (!outcome)
        return std::unexpected { CallError { std::move(outcome.error()) } };
    return std::optional<uint64_t> { static_cast<uint64_t>(*outcome) };
}

/// definitions.py's trap_if(not inst.may_leave), what every built-in checks first.
/// @param host The store.
/// @param instance The instance whose core code called the built-in.
/// @return Nothing; or CannotLeave while the instance may not leave.
/// @throws std::bad_alloc When the trap's message cannot be stored.
[[nodiscard]] std::expected<void, Trap> checkMayLeave(IBuiltinHost& host, uint32_t instance);

/// The current thread: what a built-in reading or blocking its thread needs. All guest code has one, a start
/// function and a destructor too, but a direct call's on the host's stack, whose instance has no such
/// built-in (directPlanOf()).
/// @param host The store (checked: it has a current thread).
/// @return It.
[[nodiscard]] Thread& currentThreadOf(IBuiltinHost& host) noexcept;

/// The abrupt end of a built-in's core call that failed with @p error: a trap crosses the core frames as the
/// carrier, which the call that sees it fail takes back (A4); a host failure stays one.
/// @param host The store, whose pending trap keeps a trap.
/// @param error The failure.
/// @return The abrupt end.
[[nodiscard]] isoline::api::Abrupt abruptOf(IBuiltinHost& host, CallError error);

} // namespace isoline::component::runtime
