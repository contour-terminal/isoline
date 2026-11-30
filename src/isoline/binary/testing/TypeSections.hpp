// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <ranges>
#include <span>
#include <vector>

#include <isoline/binary/Types.hpp>

namespace isoline::binary::testing
{

/// @p functions as a type section: each a final function type with no supertype, as every type is
/// without GC.
/// @param functions The function types, in section order.
/// @return The types.
[[nodiscard]] inline std::vector<SubType> typeSectionOf(std::span<FuncType const> functions)
{
    auto types = std::vector<SubType> {};
    types.reserve(functions.size());
    for (auto const& function: functions)
        types.push_back(SubType { .composite = function });
    return types;
}

/// A type section that owns its types and recursion groups, read as a TypeSection.
struct OwnedTypeSection
{
    std::vector<SubType> types;         ///< The types, in order.
    std::vector<RecursionGroup> groups; ///< The recursion groups that partition them.

    /// The section as canonicalization and matching read it, valid while this one lives.
    operator TypeSection() const noexcept { return TypeSection { .types = types, .groups = groups }; }
};

/// @p functions as a type section (typeSectionOf()), each type alone in its recursion group.
/// @param functions The function types, in section order.
/// @return The section.
[[nodiscard]] inline OwnedTypeSection functionSectionOf(std::span<FuncType const> functions)
{
    auto section = OwnedTypeSection { .types = typeSectionOf(functions), .groups = {} };
    section.groups.reserve(functions.size());
    for (auto const index: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(functions.size())))
        section.groups.push_back(RecursionGroup { .first = index, .count = 1 });
    return section;
}

} // namespace isoline::binary::testing
