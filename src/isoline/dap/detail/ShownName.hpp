// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <string>
#include <string_view>

namespace isoline::dap::detail
{

/// @p name as a person is shown it: without control characters, and cut to @p most bytes. A module may name a
/// function anything.
[[nodiscard]] std::string shownName(std::string_view name, std::size_t most);

} // namespace isoline::dap::detail
