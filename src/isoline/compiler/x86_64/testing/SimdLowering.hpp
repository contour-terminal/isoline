// SPDX-License-Identifier: Apache-2.0
#pragma once

// The seam x86-64's executed SIMD tests compile through. It was written while x86-64 lowered SIMD in part
// (P5b Tasks 21 to 23), when CompilerFeatureTable's lowered column did not yet name x86-64 for SIMD: these
// helpers compile, instantiate and select through a target that says it lowers SIMD (machine::ITarget::
// loweredFeatures()). Every operation lowers since Task 23 and SIMD is Compiled since Task 28, so the seam
// now only keeps the SIMD tests in one place, rather than each naming the feature set itself. Test support,
// linked into no shipped binary.

#include <array>
#include <expected>
#include <memory>
#include <utility>

#include <isoline/Features.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/CompilerFeatureTable.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/x86_64/testing/Selection.hpp>
#include <isoline/execution/CompiledModuleCode.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/validate/ValidatedModule.hpp>

namespace isoline::compiler::x86_64::testing
{

/// The features x86-64's SIMD tests compile and select with: moduleFeatures() of x86-64, and SIMD and relaxed
/// SIMD, which x86-64 lowers in part before CompilerFeatureTable's lowered column names them.
/// @return The set.
[[nodiscard]] constexpr FeatureSet simdLowered() noexcept
{
    return moduleFeatures(machine::Architecture::X64).with(Feature::Simd).with(Feature::RelaxedSimd);
}

/// The operations whose every NaN lane x86-64's sequences make the canonical NaN (of either sign) in
/// Production mode too, which the SIMD tests hold them to: min and max (VectorSequences.def), whose canonical
/// operands' NaN Wasm's spec tests ask to be the canonical NaN (nan:canonical).
inline constexpr auto CanonicalNanOperations = std::to_array<intermediate::Operation>({
    intermediate::Operation::F32x4Min,
    intermediate::Operation::F32x4Max,
    intermediate::Operation::F64x2Min,
    intermediate::Operation::F64x2Max,
});

/// How a SIMD test selects at @p features: SelectionOptions of them, selecting what simdLowered() admits.
/// @param features The target's CPU features (a SimdTierTable row's, say).
/// @return The options; the caller sets the rest (the mode, the code index).
[[nodiscard]] inline SelectionOptions simdSelection(machine::CpuFeatures features)
{
    return SelectionOptions { .features = features, .lowered = simdLowered() };
}

/// execution::testing::compileModule() of @p module for @p config, through a target that lowers
/// simdLowered().
/// @param module The module.
/// @param config The compile, for x86-64.
/// @return The module's code; or the compile error.
[[nodiscard]] inline std::expected<std::shared_ptr<execution::CompiledModuleCode const>, CompileError>
compileSimd(validate::ValidatedModule const& module, CompileConfig const& config)
{
    return execution::testing::compileModule(
        module, config, /*handler=*/nullptr, /*memory=*/nullptr, /*rewrite=*/ {}, simdLowered());
}

/// execution::testing::CompiledInstance::create() of @p module for @p config, through a target that lowers
/// simdLowered().
/// @param module The module.
/// @param config The compile, for x86-64.
/// @param options How the instance's store is set up; its lowered features are simdLowered().
/// @return The instance; or the compile error.
[[nodiscard]] inline std::expected<std::unique_ptr<execution::testing::CompiledInstance>, CompileError>
instantiateSimd(std::shared_ptr<validate::ValidatedModule const> module,
                CompileConfig const& config,
                execution::testing::InstanceOptions options = {})
{
    options.lowered = simdLowered();
    return execution::testing::CompiledInstance::create(std::move(module), config, std::move(options));
}

} // namespace isoline::compiler::x86_64::testing
