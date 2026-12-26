// SPDX-License-Identifier: Apache-2.0
#pragma once

// #541's E22: a function's frame as post-allocation steps (machine/ExpansionSteps.hpp), one row per OS ABI
// beside its ConventionRow: the prologue, what the body's entry repeats past it, the epilogue and a tail
// call's leave, each an expansion body over the function's frame quantities (FrameQuantity), its saved
// registers (ExpansionIteration::SavedRegisters) and its facts (HasFrame, Leaf, Probes, LargeFrame, Charged,
// WindowsAbi). Hardening adds steps at named sites (HardeningRow): a landing pad, a signing, a shadow-stack
// save, each present where its facts hold (IntelCet, ArmBti, ArmPac, ArmGcs). A target's FrameRows.def holds
// its rows (Task L3); its interpreter emits them as it emits a pseudo's body.

#include <algorithm>
#include <array>
#include <cstddef>
#include <ranges>
#include <span>
#include <utility>

#include <isoline/compiler/machine/ExpansionSteps.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>

namespace isoline::compiler::machine
{

/// The frame of one OS ABI: its sequences as expansion bodies.
struct FrameRow
{
    OperatingSystemAbi abi;                   ///< The OS ABI; equal to the row's index.
    std::span<ExpansionStep const> prologue;  ///< From the function's first instruction to its body.
    std::span<ExpansionStep const> bodyEntry; ///< What a tail entry repeats of the prologue past its checks.
    std::span<ExpansionStep const> epilogue;  ///< From a return's release of the frame to its ret.
    std::span<ExpansionStep const> tailLeave; ///< A tail call's release of the frame, up to its jump.
};

/// Hardening steps a target adds at one of its sites (its HardeningSite enum, arm64's Hardening.hpp's for
/// one), where its facts hold: a landing pad, a signing or authentication, a shadow-stack save or pop.
template <typename Site>
struct HardeningRow
{
    Site site;                            ///< Where the steps stand.
    ExpansionFacts when;                  ///< The facts that must all hold for them (IntelCet, ArmBti, ...).
    std::span<ExpansionStep const> steps; ///< The steps, in line: no section of their own.
};

/// @return Whether @p steps place nothing out of line: no Defer.
[[nodiscard]] constexpr bool isInLine(std::span<ExpansionStep const> steps) noexcept
{
    return std::ranges::none_of(
        steps, [](ExpansionStep const& step) { return step.kind == ExpansionStepKind::Defer; });
}

/// @return Whether @p rows are a target's frame rows: one per OperatingSystemAbi, at its index, each sequence
/// a
///         well-formed body (isWellFormedExpansion()).
[[nodiscard]] constexpr bool isWellFormedFrameTable(std::span<FrameRow const> rows) noexcept
{
    if (rows.size() != std::size_t { std::to_underlying(LastOperatingSystemAbi) } + 1)
        return false;
    return std::ranges::all_of(std::views::iota(std::size_t { 0 }, rows.size()), [rows](std::size_t index) {
        auto const& row = rows[index];
        return std::to_underlying(row.abi) == index
               && std::ranges::all_of(
                   std::to_array({ row.prologue, row.bodyEntry, row.epilogue, row.tailLeave }),
                   [](std::span<ExpansionStep const> steps) {
                       return isWellFormedExpansion(steps) == ExpansionWellFormedness::Ok;
                   });
    });
}

/// @return Whether @p rows are a target's hardening rows: each a well-formed body in line (isInLine()) under
///         some fact, so that a target without the hardening adds nothing.
template <typename Site>
[[nodiscard]] constexpr bool isWellFormedHardeningTable(std::span<HardeningRow<Site> const> rows) noexcept
{
    return std::ranges::all_of(rows, [](HardeningRow<Site> const& row) {
        return !row.when.empty() && isInLine(row.steps)
               && isWellFormedExpansion(row.steps) == ExpansionWellFormedness::Ok;
    });
}

} // namespace isoline::compiler::machine
