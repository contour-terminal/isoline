// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string>
#include <string_view>

#include <isoline/symbols/SymbolSource.hpp>

namespace isoline::symbols::testing
{

/// The part of a function's name that a source writes where it calls it: without what it is in and without
/// the arguments of a template.
[[nodiscard]] std::string simpleName(std::string_view function);

/// The text of a line of a source of the guests, without the blanks around it and without a comment behind
/// it; `<file>` for a line of another source, and `?` for a frame without a position.
[[nodiscard]] std::string lineOf(LogicalFrame const& frame);

} // namespace isoline::symbols::testing
