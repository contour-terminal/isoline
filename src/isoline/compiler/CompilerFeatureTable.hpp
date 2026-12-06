// SPDX-License-Identifier: Apache-2.0
#pragma once

// The compiler's feature table (P5), standard-library only: in isoline_identity, whose identityOf() narrows a
// compiled engine's features to it (P8 D1), as FeatureSupport.hpp's checks refuse by it.

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include <isoline/Features.hpp>

namespace isoline::compiler
{

/// Whether the compiler compiles a feature's modules.
enum class CompilerSupport : uint8_t
{
    Deferred, ///< Not yet: a module that uses it is refused UnsupportedFeature.
    /// Compiled on both targets, but not yet offered (P5b Decision D2): its modules compile, while
    /// compiledFeatures() leaves it out until its row flips, with the features its spec files still need.
    Staged,
    Compiled, ///< Compiled.
};

/// What the compiler supports of one Feature.
struct CompilerFeatureRow
{
    Feature feature;         ///< The feature; equal to the row's index.
    CompilerSupport support; ///< Whether it is compiled.
    std::string_view plan;   ///< The plan that compiles it: "P5", or the roadmap row it is deferred to.
};

/// Every Feature's support by the compiler, in enumerator order. The deferred ones are P5b's
/// ("compiler language completion"); threads is compiled since P21b. The api refuses to construct a compiled
/// engine whose FeatureSet is not within compiledFeatures().
inline constexpr auto CompilerFeatureTable = std::to_array<CompilerFeatureRow>({
    { .feature = Feature::SignExtension, .support = CompilerSupport::Compiled, .plan = "P5" },
    { .feature = Feature::NonTrappingFloatToInt, .support = CompilerSupport::Compiled, .plan = "P5" },
    { .feature = Feature::MultiValue, .support = CompilerSupport::Compiled, .plan = "P5" },
    { .feature = Feature::ReferenceTypes, .support = CompilerSupport::Compiled, .plan = "P5" },
    { .feature = Feature::BulkMemory, .support = CompilerSupport::Compiled, .plan = "P5" },
    { .feature = Feature::Simd, .support = CompilerSupport::Deferred, .plan = "P5b" },
    { .feature = Feature::RelaxedSimd, .support = CompilerSupport::Deferred, .plan = "P5b" },
    { .feature = Feature::TailCall, .support = CompilerSupport::Deferred, .plan = "P5b" },
    { .feature = Feature::ExtendedConst, .support = CompilerSupport::Compiled, .plan = "P5" },
    { .feature = Feature::TypedFunctionReferences, .support = CompilerSupport::Staged, .plan = "P5b" },
    { .feature = Feature::MultiMemory, .support = CompilerSupport::Compiled, .plan = "P5" },
    { .feature = Feature::ExceptionHandling, .support = CompilerSupport::Deferred, .plan = "P5b" },
    { .feature = Feature::Memory64, .support = CompilerSupport::Compiled, .plan = "P5" },
    { .feature = Feature::BranchHinting, .support = CompilerSupport::Compiled, .plan = "P5" },
    { .feature = Feature::Annotations, .support = CompilerSupport::Compiled, .plan = "P5" },
    { .feature = Feature::WideArithmetic, .support = CompilerSupport::Deferred, .plan = "P5b" },
    { .feature = Feature::CompactImports, .support = CompilerSupport::Compiled, .plan = "P5" },
    { .feature = Feature::CustomPageSizes, .support = CompilerSupport::Compiled, .plan = "P5" },
    { .feature = Feature::Threads, .support = CompilerSupport::Compiled, .plan = "P21b" },
});

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: CompilerFeatureTable)
        {
            if (static_cast<std::size_t>(row.feature) != index)
                return false;
            ++index;
        }
        return index == FeatureCount;
    }(),
    "CompilerFeatureTable must hold one row per Feature, at the index of its enumerator");

/// The features the compiler compiles: CompilerFeatureTable's Compiled rows. What an embedder's
/// compiled engine may enable, and what Contour's enabled features must lie within.
/// @return The set.
[[nodiscard]] constexpr FeatureSet compiledFeatures() noexcept
{
    auto compiled = FeatureSet::none();
    for (auto const& row: CompilerFeatureTable)
        if (row.support == CompilerSupport::Compiled)
            compiled = compiled.with(row.feature);
    return compiled;
}

/// The features whose instructions translation lowers: every row but the Deferred ones, as checkOpcode()
/// admits them. What a compile passes translation (TranslationInput::features); checkModule() and the targets
/// refuse what is not compiled yet.
/// @return The set.
[[nodiscard]] constexpr FeatureSet translatedFeatures() noexcept
{
    auto translated = FeatureSet::none();
    for (auto const& row: CompilerFeatureTable)
        if (row.support != CompilerSupport::Deferred)
            translated = translated.with(row.feature);
    return translated;
}

/// The features whose modules the compiler compiles: compiledFeatures() and the Staged rows of
/// CompilerFeatureTable. What checkModule() admits; compiledFeatures() is what an engine may enable.
/// @return The set.
[[nodiscard]] constexpr FeatureSet moduleFeatures() noexcept
{
    auto translated = FeatureSet::none();
    for (auto const& row: CompilerFeatureTable)
        if (row.support != CompilerSupport::Deferred)
            translated = translated.with(row.feature);
    return translated;
}

} // namespace isoline::compiler
