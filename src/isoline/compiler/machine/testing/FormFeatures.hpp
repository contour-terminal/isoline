// SPDX-License-Identifier: Apache-2.0
#pragma once

// The CPU features an instruction form needs, as a target's selection table tells them: a row that emits the
// form is selected only where the CPU has what the row requires, so the form needs no feature that one of its
// rows does without. The targets' testing/FormFeatures.hpp gather their rows into it.

#include <array>
#include <cstddef>
#include <optional>
#include <utility>

#include <isoline/compiler/machine/TargetDescription.hpp>

namespace isoline::compiler::machine::testing
{

/// Per instruction form, the features every row that emits it requires.
/// @tparam Form The target's Mnemonic.
/// @tparam Count How many forms it has.
template <typename Form, std::size_t Count>
class CommonRequirements
{
  public:
    /// Counts a row that emits @p form and requires @p requirement for it.
    constexpr void add(Form form, CpuFeatures requirement) noexcept
    {
        auto& common = _common[static_cast<std::size_t>(std::to_underlying(form))];
        // What both hold: the first without what it alone holds.
        common = common ? common->without(common->without(requirement)) : requirement;
    }

    /// @return The features every row that emits @p form requires; none where no row emits it.
    [[nodiscard]] constexpr CpuFeatures of(Form form) const noexcept
    {
        return _common[static_cast<std::size_t>(std::to_underlying(form))].value_or(CpuFeatures {});
    }

  private:
    std::array<std::optional<CpuFeatures>, Count> _common {}; ///< By form; empty where no row emits it.
};

} // namespace isoline::compiler::machine::testing
