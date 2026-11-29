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

/// One compiled backend: the architecture it generates code for, its published frame rule, the registers its
/// code pins, and the factory of its target.
struct TargetRow
{
    Architecture architecture = Architecture::X64; ///< The architecture.
    FrameRule frameRule {}; ///< Its backend's bound on a native frame (ITarget::frameRule()).
    /// The registers its generated code pins, which the fault handler reads from a native context.
    RegisterRoles registerRoles {};
    /// The backend's target for @p description, whose architecture is the row's.
    TargetOutcome (*create)(TargetDescription const& description) = nullptr;
};

/// Every compiled backend, in Architecture order: x86-64's (P5); P6 appends arm64's.
/// @return The rows.
[[nodiscard]] std::span<TargetRow const> targetRows() noexcept;

/// The backend of @p architecture.
/// @param architecture The architecture; none for one the compiler does not describe.
/// @return Its row; null where no backend generates code for it.
[[nodiscard]] TargetRow const* targetRowOf(std::optional<Architecture> architecture) noexcept;

/// The target for @p description, from its architecture's row.
/// @param description What to generate code for.
/// @return The target; UnsupportedTarget for an architecture without a row, or the row's own refusal (an ABI
///         its backend has no host convention for).
[[nodiscard]] TargetOutcome createTarget(TargetDescription const& description);

} // namespace isoline::compiler::machine
