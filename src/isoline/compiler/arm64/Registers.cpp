// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/arm64/Registers.hpp>

#include <core/Assert.hpp>

#include <algorithm>

#include <isoline/meta/Check.hpp>

namespace isoline::compiler::arm64
{

machine::ConventionRow const& conventionRow(machine::Convention convention) noexcept
{
    auto const found = std::ranges::find(ConventionRows, convention, &machine::ConventionRow::convention);
    ISOLINE_INVARIANT(found != ConventionRows.end());
    return *found;
}

} // namespace isoline::compiler::arm64
