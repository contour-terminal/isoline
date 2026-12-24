// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <string_view>

#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/Target.hpp>
#include <isoline/symbols/detail/Place.hpp>
#include <isoline/symbols/detail/Type.hpp>

namespace isoline::symbols::detail
{

/// Changes a scalar in the guest: all of it, or nothing.
///
/// A variable in a wider Wasm value, such as a `signed char` in an i32, takes the bits above it along where
/// they repeat its sign or are 0: the compiler relies on them, and would go on with another number.
/// @param types What looks through types.
/// @param guest What to write.
/// @param place Where the value is.
/// @param type Its type.
/// @param count How many bits it has: Type::bits, or those of a bit field.
/// @param text What to write, as for parseScalar().
/// @return Nothing; NotWritable for a value that cannot be read or is kept nowhere, and for a type whose
///         values are no scalars, or OutOfRange.
[[nodiscard]] std::expected<void, SymbolError> writeScalar(Types const& types,
                                                           IGuest& guest,
                                                           Place const& place,
                                                           Type const& type,
                                                           uint32_t count,
                                                           std::string_view text);

} // namespace isoline::symbols::detail
