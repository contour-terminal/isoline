// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string>

#include <isoline/json/Value.hpp>

namespace isoline::json
{

/// Writes a value as JSON, on one line and without spaces.
///
/// The result is JSON whatever the value holds, and read() gives the value back, but for what JSON cannot
/// say: an infinity or a NaN is written as `null`, and each byte of a string or name that is not UTF-8 as
/// U+FFFD.
///
/// A real number is written with a fraction or an exponent, and an integer without, so that each is read as
/// what it is. Of a Kind::HugeInteger, the digits of the double that stands for it are written. Positions are
/// not written.
/// @param value The value.
/// @return Its text, in UTF-8.
[[nodiscard]] std::string write(Value const& value);

} // namespace isoline::json
