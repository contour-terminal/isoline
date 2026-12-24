// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <expected>
#include <string_view>
#include <vector>

#include <isoline/symbols/FormatterRules.hpp>
#include <isoline/symbols/detail/Rules.hpp>

namespace isoline::symbols::detail
{

/// Reads a file of rules, as FormatterRules describes it.
/// @param json The text.
/// @return The rules in their order, or the first thing that is wrong.
[[nodiscard]] std::expected<std::vector<Rule>, RuleError> readRules(std::string_view json);

} // namespace isoline::symbols::detail
