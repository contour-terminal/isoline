// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <string>
#include <string_view>

#include <isoline/dap/Debuggee.hpp>

namespace isoline::dap::detail
{

/// @p name as a person is shown it: without control characters, and cut to @p most bytes. A module may name a
/// function anything.
[[nodiscard]] std::string shownName(std::string_view name, std::size_t most);

/// The name of @p thread as a person is shown it, in the thread list and before what it logs. It may be a
/// module's export: one that is cut is told apart by its number.
/// @param thread The thread.
/// @param most The most bytes of its own name.
[[nodiscard]] std::string shownThreadName(ThreadEntry const& thread, std::size_t most);

} // namespace isoline::dap::detail
