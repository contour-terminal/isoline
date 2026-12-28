// SPDX-License-Identifier: Apache-2.0
#pragma once

// #541's E22: a routine Isoline generates outside a function body (the entry trampoline, the trap exit, an
// entry adapter, a typed entry, a host adapter) as post-allocation steps (machine/ExpansionSteps.hpp), one
// row per kind of the target's RoutineKind enum (its Target.hpp). Its slots are the routine's: its
// signature's parameters and result cells as ForEach sources (ExpansionIteration::Parameters, ResultCells),
// its frame's quantities and the role registers. A target's Routines.def holds its rows (Task L8);
// scripts/check-lowering-data.py's [routine] list names every RoutineKind it has none for.

#include <algorithm>
#include <span>

#include <isoline/compiler/machine/ExpansionSteps.hpp>

namespace isoline::compiler::machine
{

/// The most steps one routine's body has, a ForEach's body counted once: a routine is a whole function (a
/// host adapter's frame, checks, moves, call, polls and exits), where a pseudo's body is one instruction's.
inline constexpr auto MaxRoutineSteps = std::size_t { 192 };

/// One routine: its kind (the target's RoutineKind) and its body.
template <typename Kind>
struct RoutineRow
{
    Kind kind;                            ///< Which routine.
    std::span<ExpansionStep const> steps; ///< Its body.
};

/// @return Whether @p rows are a target's routine rows: each kind at most once, each body well formed
///         (isWellFormedExpansion()) of at most MaxRoutineSteps steps, and measured, where it is, as a walk
///         finds it (isMeasuredAlike()).
template <typename Kind>
[[nodiscard]] constexpr bool isWellFormedRoutineTable(std::span<RoutineRow<Kind> const> rows) noexcept
{
    return std::ranges::all_of(rows, [rows](RoutineRow<Kind> const& row) {
        return std::ranges::count(rows, row.kind, &RoutineRow<Kind>::kind) == 1
               && isWellFormedExpansion(row.steps, MaxRoutineSteps) == ExpansionWellFormedness::Ok
               && isMeasuredAlike(row.steps);
    });
}

} // namespace isoline::compiler::machine
