// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <expected>
#include <span>

#include <isoline/binary/Types.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::runtime
{

/// Whether @p values are of @p types in @p store: what the host boundary checks of arguments, host
/// results and exception payloads, so that a value of the wrong kind, a reference outside its type's
/// heap, or an address the store does not hold is refused rather than reaching a precondition.
///
/// A count mismatch is reported first, at the first position the shorter list lacks: values that
/// do not pair up with their types are not compared one by one. Otherwise the first value that is
/// not of its kind, or a reference outside its type's heap or naming what the store does not hold,
/// is reported at its position. A non-null reference is accepted by its hierarchy's top, and by a
/// concrete type below it whose TypeId is its function's; never by the bottom.
/// A reference carries no store identity, so a reference of another store whose address happens to
/// exist in this one is not told apart; it is still within this store, so using it stays safe.
///
/// Precondition: every reference type in @p types is in store form; its heap is not bot (checked).
/// @param store The store the values are for, whose functions and exceptions references name.
/// @param values The values.
/// @param types The types they must be of, in store form (concrete heaps name TypeIds).
/// @return Nothing, or the first mismatch.
[[nodiscard]] std::expected<void, ValueMismatch> checkValues(
    Store const& store, std::span<Value const> values, std::span<binary::ValueType const> types) noexcept;

/// Whether @p reference is of the reference type @p type in @p store, as checkValues() decides it for one
/// value: what ref.test, ref.cast, br_on_cast and br_on_cast_fail ask of a reference to an abstract heap (D2,
/// D11), a null by @p type's nullability, anything else by its view, ViewTable, RankTable and CastTable.
///
/// Precondition: @p type is a reference type in store form; its heap is not bot.
/// @param store The store.
/// @param reference The reference.
/// @param type The reference type.
/// @return Whether it is.
[[nodiscard]] bool isReferenceOf(Store const& store,
                                 Ref const& reference,
                                 binary::ValueType const& type) noexcept;

} // namespace isoline::runtime
