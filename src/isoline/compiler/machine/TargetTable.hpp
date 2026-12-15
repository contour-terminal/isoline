// SPDX-License-Identifier: Apache-2.0
#pragma once

// The compiled backends, one row per architecture (P5 Task 16, amended for P6: F8): what decides whether a
// host runs compiled code, and what constructs the target for a description. Adding a backend is adding a
// row (P6 appends Arm64's); an architecture without a row has no backend, which the api reports as
// EngineUnavailable{NoBackendForHost}. The rows' factories name the backends, so the table lives in
// TargetTable.cpp and this header names none of them.

#include <expected>
#include <memory>
#include <optional>
#include <span>

#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/machine/FrameRule.hpp>
#include <isoline/compiler/machine/RegisterRoles.hpp>
#include <isoline/compiler/machine/Target.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>

namespace isoline::compiler::machine
{

/// What a backend's factory makes of a description: its target, or why it cannot serve the description.
using TargetOutcome = std::expected<std::unique_ptr<ITarget const>, CompileError>;

/// Whether the compiled engine offers a backend: a backend whose operations are not all selected yet
/// compiles, and its own suites execute its code, but an engine on its host reports no backend.
enum class EngineOffer : uint8_t
{
    Withheld, ///< Not offered yet: a backend still selecting its last operations.
    Offered,  ///< The compiled engine uses it on its host.
};

/// Whether a backend generates guard-page code (BoundsMode::GuardPages): a backend without its guard-page
/// sequences yet refuses such a compile (CompileErrorCode::UnsupportedTarget), and the suites that need
/// guard-page code skip on its host (offersGuardPages()).
enum class GuardPageOffer : uint8_t
{
    Withheld, ///< Not offered yet: the backend has no guard-page sequences.
    Offered,  ///< The backend compiles guard-page code.
};

/// One compiled backend: the architecture it generates code for, its published frame rule, whether the
/// engine offers it, whether it generates guard-page code, the registers its code pins, and the factory of
/// its target.
/// Whether a backend's functions have tail entries (ModuleLabels::tailEntries), where a direct return_call of
/// the module enters with its caller's frame release pending.
enum class TailEntries : uint8_t
{
    None,          ///< None: every direct tail call releases its frame and enters at the entry.
    EveryFunction, ///< Each function binds one, which every direct tail call of the module enters at.
};

struct TargetRow
{
    Architecture architecture = Architecture::X64;        ///< The architecture.
    EngineOffer engine = EngineOffer::Withheld;           ///< Whether the compiled engine uses it.
    GuardPageOffer guardPages = GuardPageOffer::Withheld; ///< Whether it generates guard-page code.
    FrameRule frameRule {}; ///< Its backend's bound on a native frame (ITarget::frameRule()).
    /// The registers its generated code pins, which the fault handler reads from a native context.
    RegisterRoles registerRoles {};
    /// The allocatable general registers a loop keeps free of hoisted constants: what selection's
    /// temporaries (addresses, bounds checks, an atomic's expansion) take beyond the values the optimizer
    /// sees (loopRegisterBudgetOf()).
    uint8_t loopRegisterMargin = 0;
    TailEntries tailEntries = TailEntries::None; ///< Whether its functions have tail entries.
    /// The backend's target for @p description, whose architecture is the row's.
    TargetOutcome (*create)(TargetDescription const& description) = nullptr;
};

/// The general-register values a loop may keep live at once once its constants are hoisted
/// (optimization::PassContext::loopRegisterBudget): @p target's allocatable general registers less
/// @p row's loopRegisterMargin.
/// @param target The target.
/// @param row Its architecture's row.
/// @return The budget; 0 (hoist nothing) when the margin takes every register.
[[nodiscard]] uint32_t loopRegisterBudgetOf(ITarget const& target, TargetRow const& row) noexcept;

/// Every compiled backend, in Architecture order: x86-64's (P5) and arm64's (P6), both offered.
/// @return The rows.
[[nodiscard]] std::span<TargetRow const> targetRows() noexcept;

/// The row of @p architecture among @p rows.
/// @param rows The rows: targetRows(), or a table a test makes (a row withheld, an architecture left out).
/// @param architecture The architecture; none for one the compiler does not describe.
/// @return Its row; null where none of @p rows is its.
[[nodiscard]] TargetRow const* targetRowOf(std::span<TargetRow const> rows,
                                           std::optional<Architecture> architecture) noexcept;

/// The backend of @p architecture: targetRowOf() among targetRows().
/// @param architecture The architecture; none for one the compiler does not describe.
/// @return Its row; null where no backend generates code for it.
[[nodiscard]] TargetRow const* targetRowOf(std::optional<Architecture> architecture) noexcept;

/// The backend of @p architecture, which every build has (Require): targetRowOf()'s row, for a caller whose
/// architecture is one this build describes (a target it was handed, never a payload's claim).
/// @param architecture The architecture.
/// @return Its row.
[[nodiscard]] TargetRow const& targetRowFor(Architecture architecture) noexcept;

/// The row of @p rows the compiled engine runs on @p architecture: targetRowOf()'s, where it is Offered.
/// @param rows The rows: targetRows(), or a table a test makes.
/// @param architecture The architecture; none for one the compiler does not describe.
/// @return Its row; null where none of @p rows is its, or its row is Withheld.
[[nodiscard]] TargetRow const* offeredTargetRowOf(std::span<TargetRow const> rows,
                                                  std::optional<Architecture> architecture) noexcept;

/// The backend the compiled engine runs on @p architecture: offeredTargetRowOf() among targetRows().
/// @param architecture The architecture; none for one the compiler does not describe.
/// @return Its row; null where no backend is offered for it.
[[nodiscard]] TargetRow const* offeredTargetRowOf(std::optional<Architecture> architecture) noexcept;

/// Whether the row of @p architecture among @p rows generates guard-page code: the one question both the
/// compiler (refusing such a compile) and the suites that need guard-page code (skipping) ask.
/// @param rows The rows: targetRows(), or a table a test makes.
/// @param architecture The architecture; none for one the compiler does not describe.
/// @return Whether it has a row and the row offers guard-page code.
[[nodiscard]] bool offersGuardPages(std::span<TargetRow const> rows,
                                    std::optional<Architecture> architecture) noexcept;

/// Whether the backend of @p architecture generates guard-page code: offersGuardPages() among targetRows().
/// @param architecture The architecture; none for one the compiler does not describe.
/// @return Whether it has a backend and the backend offers guard-page code.
[[nodiscard]] bool offersGuardPages(std::optional<Architecture> architecture) noexcept;

/// The target for @p description, from its architecture's row.
/// @param description What to generate code for.
/// @return The target; or the row's own refusal (an ABI its backend has no host convention for). Every
///         Architecture has a row (Require).
[[nodiscard]] TargetOutcome createTarget(TargetDescription const& description);

} // namespace isoline::compiler::machine
