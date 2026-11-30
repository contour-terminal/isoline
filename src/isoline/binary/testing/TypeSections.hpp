// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <span>
#include <vector>

#include <isoline/binary/Types.hpp>

namespace isoline::binary::testing
{

/// @p functions as a type section: each a final function type with no supertype, alone in its
/// recursion group, as every type is without GC.
/// @param functions The function types, in section order.
/// @return The type section.
[[nodiscard]] inline std::vector<SubType> typeSectionOf(std::span<FuncType const> functions)
{
    auto types = std::vector<SubType> {};
    types.reserve(functions.size());
    for (auto const& function: functions)
        types.push_back(SubType { .composite = function });
    return types;
}

} // namespace isoline::binary::testing
