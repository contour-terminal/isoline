// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string_view>

namespace isoline::symbols::detail
{

/// The rules for the C++ library of the pinned wasi-sdk: the text of BuiltInRules.json, which
/// FormatterRules::builtIn() reads.
/// @return The text, which lives as long as the program.
[[nodiscard]] std::string_view builtInRulesText() noexcept;

} // namespace isoline::symbols::detail
