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

/// One compiled backend: the architecture it generates code for, its published frame rule, whether the
/// engine offers it, the registers its code pins, and the factory of its target.
struct TargetRow
{
    Architecture architecture = Architecture::X64; ///< The architecture.
    EngineOffer engine = EngineOffer::Withheld;    ///< Whether the compiled engine uses it.
    FrameRule frameRule {}; ///< Its backend's bound on a native frame (ITarget::frameRule()).
    /// The registers its generated code pins, which the fault handler reads from a native context.
    RegisterRoles registerRoles {};
    /// The backend's target for @p description, whose architecture is the row's.
    TargetOutcome (*create)(TargetDescription const& description) = nullptr;
};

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

/// The target for @p description, from its architecture's row.
/// @param description What to generate code for.
/// @return The target; or the row's own refusal (an ABI its backend has no host convention for). Every
///         Architecture has a row (Require).
[[nodiscard]] TargetOutcome createTarget(TargetDescription const& description);

} // namespace isoline::compiler::machine
