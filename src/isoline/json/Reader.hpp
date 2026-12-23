// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <expected>
#include <string_view>

#include <isoline/json/Limits.hpp>
#include <isoline/json/ReadError.hpp>
#include <isoline/json/Value.hpp>

namespace isoline::json
{

/// Reads one JSON text (RFC 8259), strictly: no comments, no trailing commas, no byte order mark, valid UTF-8
/// only, and no two members of one name in an object.
///
/// A number written without a fraction and an exponent becomes an integer: a Kind::Integer where int64_t
/// holds it, else a Kind::UnsignedInteger where uint64_t does, else a Kind::HugeInteger, the nearest double,
/// of which Value::isExact() is false. Any other number becomes the nearest double (Kind::Real), so `1` and
/// `1.0` are different values. A number beyond a double's range is an error.
///
/// Every value and every member's name keeps the place where it began (Value::position(),
/// Member::namePosition).
/// The nearest double is that of the default rounding mode. Reading a number may set `errno`.
///
/// `read(text)->asObject()` points into a result that is gone at the end of the statement: keep the result.
/// @param text The text, which nothing in the result refers to.
/// @param limits What reading it may cost.
/// @return The value, or the first thing wrong with the text and where it is. A name used twice is noticed
/// where
///         its object ends, so anything else wrong before that is reported first.
[[nodiscard]] std::expected<Value, ReadError> read(std::string_view text, Limits const& limits = {});

} // namespace isoline::json
