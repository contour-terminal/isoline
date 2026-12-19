// SPDX-License-Identifier: Apache-2.0
#pragma once

// Which instructions a load may be moved across when the selector folds it into its user's memory operand:
// a column of the effect table by the load's FaultMode. A load that cannot fault is P5's rule: it passes what
// writes nothing and moves no memory (Pure and MayTrap). A load that may fault is a trap site of its own, so
// it passes only what cannot trap or write (Pure): moved past a trap, it would fault first and report the
// wrong trap; past a write, it would leave the write undone at its fault.

#include <array>
#include <cstddef>
#include <span>
#include <utility>

#include <isoline/compiler/BoundsMode.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>

namespace isoline::compiler::machine
{

/// The effects a load of one FaultMode may be moved across.
struct FoldRuleRow
{
    FaultMode faultMode = FaultMode::CannotFault;         ///< The load's; equal to the row's index.
    std::span<intermediate::Effect const> foldableAcross; ///< The effects it may pass.
};

namespace detail
{
    inline constexpr auto CannotFaultPasses =
        std::to_array<intermediate::Effect>({ intermediate::Effect::Pure, intermediate::Effect::MayTrap });
    inline constexpr auto MayFaultPasses =
        std::to_array<intermediate::Effect>({ intermediate::Effect::Pure });
} // namespace detail

/// Every FaultMode's rule, at its enumerator's index.
inline constexpr auto FoldRuleTable = std::to_array<FoldRuleRow>({
    { .faultMode = FaultMode::CannotFault, .foldableAcross = detail::CannotFaultPasses },
    { .faultMode = FaultMode::MayFault, .foldableAcross = detail::MayFaultPasses },
});

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: FoldRuleTable)
            if (std::to_underlying(row.faultMode) != index++)
                return false;
        return index == std::size_t { std::to_underlying(FaultMode::MayFault) } + 1;
    }(),
    "FoldRuleTable holds one row per FaultMode, at its enumerator's index");

/// Whether a load of @p load's FaultMode may be moved across an instruction of effect @p intervening.
/// @param intervening The effect of an instruction between the load and its user.
/// @param load The load's FaultMode.
/// @return Whether its row lists the effect.
[[nodiscard]] constexpr bool canFoldLoadAcross(intermediate::Effect intervening, FaultMode load) noexcept
{
    for (auto const effect: FoldRuleTable[std::to_underlying(load)].foldableAcross)
        if (effect == intervening)
            return true;
    return false;
}

} // namespace isoline::compiler::machine
