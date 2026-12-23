// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string_view>

namespace isoline::json::detail
{

/// The double nearest to a JSON number, ties to even, whatever the process's locale, in the default
/// rounding mode. May set `errno`, as std::strtod() does.
/// @param number The number, whose syntax its reader has checked.
/// @return The double; an infinity where the number is beyond a double's range.
[[nodiscard]] double nearestDouble(std::string_view number) noexcept;

} // namespace isoline::json::detail
