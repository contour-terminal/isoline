// SPDX-License-Identifier: Apache-2.0
#pragma once

// The structure checks of decoded compiled code (spec D5): what a MAC-valid object's code claims about
// itself, checked against itself, the module it was compiled from and the target it is loaded for, so that
// loading it reads and registers nothing outside it. They make the loader memory-safe on a MAC-valid object;
// they do not and cannot vouch for the instructions. Each check is a row of structureRules(), run in order;
// adding one is adding a row.

#include <expected>
#include <span>
#include <string_view>

#include <isoline/compiler/CompiledCode.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/object/PayloadError.hpp>
#include <isoline/validate/ValidatedModule.hpp>

namespace isoline::object
{

/// What a structure rule checks: decoded code, its module and the target it is loaded for.
struct StructureSubject
{
    compiler::CompiledCode const& code;                 ///< The decoded code: untrusted.
    validate::ValidatedModule const& module;            ///< The module it claims to be compiled from.
    compiler::machine::TargetDescription const& target; ///< The target it is loaded for.
};

/// One structure rule: its name, for diagnostics and tests, and its check.
struct StructureRule
{
    std::string_view name; ///< Its name, unique among the rules.
    /// Its check: nothing, or the first defect it finds. It may rely on every rule before it having passed.
    std::expected<void, PayloadError> (*check)(StructureSubject const& subject) = nullptr;
};

/// The structure rules, in the order checkStructure() runs them: each may rely on those before it.
/// @return The rules.
[[nodiscard]] std::span<StructureRule const> structureRules() noexcept;

/// Checks @p code against itself, @p module and @p target: every rule of structureRules(), in order.
/// @param code Decoded code: untrusted.
/// @param module The module it claims to be compiled from.
/// @param target The target it is loaded for.
/// @return Nothing; or the defect the first failing rule finds.
[[nodiscard]] std::expected<void, PayloadError> checkStructure(
    compiler::CompiledCode const& code,
    validate::ValidatedModule const& module,
    compiler::machine::TargetDescription const& target);

} // namespace isoline::object
