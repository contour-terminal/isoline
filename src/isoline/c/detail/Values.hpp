// SPDX-License-Identifier: Apache-2.0
//
// Values across the C API (plan P17a, Task 14): a wasm_val_t or an isoline_val_t and the api::Value it
// stands for, in both directions, for a value of a known type. Each kind of value is a row of
// ValueConversionRows; a reference of any kind goes through the store's references (detail/Refs.hpp).
//
// - A C value's kind must be its type's (detail::toCKind()); a value of another kind is VALUE_MISMATCH.
// - A NULL reference is the null of the type's hierarchy.
// - A reference of another store, or one no value holds (a trap, a module, an instance, an extern that is no
//   function), is VALUE_MISMATCH; a reference of a deleted store is another store's.
// - An isoline_val_t whose reserved bytes are not zero is INVALID_ARGUMENT.
// - A v128 crosses in an isoline_val_t only: a wasm_val_t has no member to hold one (UNSUPPORTED_VALUE).
// - A GC object crossing to C is rooted for as long as its C reference lives (HeldReference).
#pragma once

#include <expected>

#include <isoline/api/Types.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/c/detail/StoreContext.hpp>
#include <isoline/c/isoline.h>

namespace isoline::c::detail
{

/// The api::Value @p value stands for, of the type @p type, in @p context's store.
/// @param context The store, alive.
/// @param value The C value; its reference, if it holds one, stays the caller's.
/// @param type Its type.
/// @return The value; or the error it is refused with, owned by the caller.
[[nodiscard]] auto toValue(StoreContext& context, wasm_val_t const& value, binary::ValueType const& type)
    -> std::expected<api::Value, isoline_error_t*>;

/// The api::Value @p value stands for, as toValue() of a wasm_val_t, a v128 included.
[[nodiscard]] auto toValue(StoreContext& context, isoline_val_t const& value, binary::ValueType const& type)
    -> std::expected<api::Value, isoline_error_t*>;

/// The C value of @p value, of the type @p type, in @p context's store.
/// @tparam CValue wasm_val_t or isoline_val_t.
/// @param context The store, alive.
/// @param value A value of @p type, as the store hands it out (a GC object as a handle).
/// @param type Its type.
/// @return The C value, whose reference, if it holds one, the caller owns; or the error it is refused with,
///         owned by the caller. Throws std::bad_alloc when the host has no memory for its reference.
template <typename CValue>
[[nodiscard]] auto toCValue(StoreContext& context, api::Value const& value, binary::ValueType const& type)
    -> std::expected<CValue, isoline_error_t*>;

extern template auto toCValue<wasm_val_t>(StoreContext&, api::Value const&, binary::ValueType const&)
    -> std::expected<wasm_val_t, isoline_error_t*>;
extern template auto toCValue<isoline_val_t>(StoreContext&, api::Value const&, binary::ValueType const&)
    -> std::expected<isoline_val_t, isoline_error_t*>;

/// The runtime reference @p reference stands for in @p context's store, as a value of the type @p type.
/// @param context The store, alive.
/// @param reference A C reference, or null for the null of @p type's hierarchy.
/// @param type A reference type.
/// @return The reference; VALUE_MISMATCH, owned by the caller, for one of another store or one no value
/// holds.
[[nodiscard]] auto toRef(StoreContext const& context,
                         wasm_ref_t const* reference,
                         binary::ValueType const& type) -> std::expected<runtime::Ref, isoline_error_t*>;

/// The C reference of @p reference, of @p context's store.
/// @param context The store, alive.
/// @param reference A reference as the store hands it out (a GC object as a handle).
/// @return The C reference, owned by the caller; null for a null reference; or the error it is refused with,
///         owned by the caller. Throws std::bad_alloc when the host has no memory for it.
[[nodiscard]] auto toCRef(StoreContext& context, runtime::Ref const& reference)
    -> std::expected<wasm_ref_t*, isoline_error_t*>;

} // namespace isoline::c::detail
