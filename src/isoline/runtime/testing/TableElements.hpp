// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <ranges>

#include <isoline/runtime/RefSlot.hpp>
#include <isoline/runtime/Store.hpp>

namespace isoline::runtime::testing
{

/// The references the slots of @p table hold: a view of TableInstance::slots(). It is no member of
/// TableInstance: importing module isoline, MSVC refuses a class whose member names a transform_view of a
/// span.
/// @param table The table; it must outlive the view.
/// @return A random-access view of each slot's Ref, valid until the next growTable() of the table.
[[nodiscard]] inline auto elementsOf(TableInstance const& table) noexcept
{
    return table.slots() | std::views::transform(&RefSlot::ref);
}

} // namespace isoline::runtime::testing
