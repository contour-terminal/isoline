// SPDX-License-Identifier: Apache-2.0
#pragma once

// The compiler's feature table (P5), standard-library only: in isoline_identity, whose identityOf() narrows a
// compiled engine's features to it (P8 D1), as FeatureSupport.hpp's checks refuse by it.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include <isoline/Features.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>

namespace isoline::compiler
{

/// Whether the compiler compiles a feature's modules.
enum class CompilerSupport : uint8_t
{
    Deferred, ///< Not yet: a module that uses it is refused UnsupportedFeature.
    /// Translated into the intermediate representation, but not yet lowered by every target (P5b Task 5's
    /// ruling): translate() admits it, checkModule() refuses a module that uses it (UnsupportedFeature, as
    /// for Deferred), compiledFeatures() and moduleFeatures() exclude it, and a refusal of it is
    /// classified as a deferred one (refusesModules()). Its operations' selection rows refuse
    /// UnsupportedFeature until the targets lower them.
    Intermediate,
    /// Compiled on the targets its row's lowered column names, but not yet offered (P5b Decision D2): its
    /// modules compile for those targets and are refused UnsupportedFeature for the others, as for
    /// Intermediate, while compiledFeatures() leaves it out until its row flips, with the features its spec
    /// files still need. A feature's x86-64 and arm64 lowerings land apart by staging it for one target
    /// first.
    Staged,
    Compiled, ///< Compiled.
};

/// What the compiler supports of one Feature.
struct CompilerFeatureRow
{
    Feature feature;         ///< The feature; equal to the row's index.
    CompilerSupport support; ///< Whether it is compiled.
    /// The targets whose lowering of it is complete, whose modules of it checkModule() admits: none for a
    /// Deferred or Intermediate row, at least one for a Staged row, every one for a Compiled row (D2).
    machine::ArchitectureSet lowered;
    std::string_view plan; ///< The plan compiling it: "P5", "P5b", or the roadmap row deferred to.
};

/// No target: what a Deferred or Intermediate row's lowered column holds.
inline constexpr auto NoTarget = machine::ArchitectureSet {};

/// Every target: what a Compiled row's lowered column holds, and a Staged row's once both lowerings landed.
inline constexpr auto EveryTarget = machine::ArchitectureSet::every();

/// Every Feature's support by the compiler, in enumerator order. The deferred ones were P5b's
/// ("compiler language completion"), every one compiled since its sub-phase's gate; threads is compiled since
/// P21b, garbage collection since P20b (Task 26). The api refuses to construct a compiled engine whose
/// FeatureSet is not within compiledFeatures().
inline constexpr auto CompilerFeatureTable = std::to_array<CompilerFeatureRow>({
    { .feature = Feature::SignExtension,
      .support = CompilerSupport::Compiled,
      .lowered = EveryTarget,
      .plan = "P5" },
    { .feature = Feature::NonTrappingFloatToInt,
      .support = CompilerSupport::Compiled,
      .lowered = EveryTarget,
      .plan = "P5" },
    { .feature = Feature::MultiValue,
      .support = CompilerSupport::Compiled,
      .lowered = EveryTarget,
      .plan = "P5" },
    { .feature = Feature::ReferenceTypes,
      .support = CompilerSupport::Compiled,
      .lowered = EveryTarget,
      .plan = "P5" },
    { .feature = Feature::BulkMemory,
      .support = CompilerSupport::Compiled,
      .lowered = EveryTarget,
      .plan = "P5" },
    // Compiled on both targets since P5b Tasks 25 and 26 (arm64) and 21, 22 and 23 (x86-64), offered since
    // Task 28, the P5b-c gate (D2).
    { .feature = Feature::Simd, .support = CompilerSupport::Compiled, .lowered = EveryTarget, .plan = "P5b" },
    { .feature = Feature::RelaxedSimd,
      .support = CompilerSupport::Compiled,
      .lowered = EveryTarget,
      .plan = "P5b" },
    // P5b-a's rows, lowered by both targets (P5b Tasks 3, 4, 6 and 7), flipped together by its gate (Task 9).
    { .feature = Feature::TailCall,
      .support = CompilerSupport::Compiled,
      .lowered = EveryTarget,
      .plan = "P5b" },
    { .feature = Feature::ExtendedConst,
      .support = CompilerSupport::Compiled,
      .lowered = EveryTarget,
      .plan = "P5" },
    { .feature = Feature::TypedFunctionReferences,
      .support = CompilerSupport::Compiled,
      .lowered = EveryTarget,
      .plan = "P5b" },
    { .feature = Feature::MultiMemory,
      .support = CompilerSupport::Compiled,
      .lowered = EveryTarget,
      .plan = "P5" },
    // Compiled on both targets since P5b Tasks 14 and 15, offered since Task 17, the P5b-b gate (D2).
    { .feature = Feature::ExceptionHandling,
      .support = CompilerSupport::Compiled,
      .lowered = EveryTarget,
      .plan = "P5b" },
    { .feature = Feature::Memory64,
      .support = CompilerSupport::Compiled,
      .lowered = EveryTarget,
      .plan = "P5" },
    { .feature = Feature::BranchHinting,
      .support = CompilerSupport::Compiled,
      .lowered = EveryTarget,
      .plan = "P5" },
    { .feature = Feature::Annotations,
      .support = CompilerSupport::Compiled,
      .lowered = EveryTarget,
      .plan = "P5" },
    { .feature = Feature::WideArithmetic,
      .support = CompilerSupport::Compiled,
      .lowered = EveryTarget,
      .plan = "P5b" },
    { .feature = Feature::CompactImports,
      .support = CompilerSupport::Compiled,
      .lowered = EveryTarget,
      .plan = "P5" },
    { .feature = Feature::CustomPageSizes,
      .support = CompilerSupport::Compiled,
      .lowered = EveryTarget,
      .plan = "P5" },
    { .feature = Feature::Threads,
      .support = CompilerSupport::Compiled,
      .lowered = EveryTarget,
      .plan = "P21b" },
    { .feature = Feature::GarbageCollection,
      .support = CompilerSupport::Compiled,
      .lowered = EveryTarget,
      .plan = "P20b" },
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

/// Whether @p row's lowered column agrees with its support: no target for a Deferred or Intermediate row, at
/// least one for a Staged row, every one for a Compiled row (D2: a row flips only once both targets compile
/// it).
/// @param row The row.
/// @return Whether it does.
[[nodiscard]] constexpr bool lowersAsSupported(CompilerFeatureRow const& row) noexcept
{
    switch (row.support)
    {
        case CompilerSupport::Deferred:
        case CompilerSupport::Intermediate: return row.lowered.empty();
        case CompilerSupport::Staged: return !row.lowered.empty();
        case CompilerSupport::Compiled: break; // folded into the tail, which no other case reaches
    }
    return row.lowered == EveryTarget;
}

static_assert(std::ranges::all_of(CompilerFeatureTable, lowersAsSupported),
              "a CompilerFeatureTable row's lowered column must agree with its support");

/// Whether a refusal of a feature of @p support names one the compiler does not compile on any target yet:
/// Deferred and Intermediate, every support before Staged. What the differential runner's and the fuzzer's
/// classification of an UnsupportedFeature asks, rather than a bug. A Staged row is refused besides on the
/// targets its lowered column leaves out (refusesModules(Feature, machine::Architecture)).
/// @param support The support.
/// @return Whether it does.
[[nodiscard]] constexpr bool refusesModules(CompilerSupport support) noexcept
{
    return support < CompilerSupport::Staged;
}

/// The features @p rows compile: their Compiled rows, whatever the lowered column of the others says.
/// @param rows The rows of a feature table.
/// @return The set.
[[nodiscard]] constexpr FeatureSet compiledFeaturesOf(std::span<CompilerFeatureRow const> rows) noexcept
{
    auto compiled = FeatureSet::none();
    for (auto const& row: rows)
        if (row.support == CompilerSupport::Compiled)
            compiled = compiled.with(row.feature);
    return compiled;
}

/// @p chosen without the features @p rows do not compile: every feature of a row short of Compiled.
/// @param rows The rows of a feature table.
/// @param chosen The features asked for.
/// @return Those of @p chosen within compiledFeaturesOf(@p rows), or not in @p rows at all.
[[nodiscard]] constexpr FeatureSet compiledPartOf(std::span<CompilerFeatureRow const> rows,
                                                  FeatureSet chosen) noexcept
{
    for (auto const& row: rows)
        if (row.support != CompilerSupport::Compiled)
            chosen = chosen.without(row.feature);
    return chosen;
}

/// The features the compiler compiles: CompilerFeatureTable's Compiled rows, one constexpr set on every host
/// (D2), which no Staged row joins on any target. What an embedder's compiled engine may enable, and what
/// Contour's enabled features must lie within.
/// @return The set.
[[nodiscard]] constexpr FeatureSet compiledFeatures() noexcept
{
    return compiledFeaturesOf(CompilerFeatureTable);
}

/// The features a compiled engine's configuration may name by @p rows: its Compiled rows' and its Deferred
/// rows'. A Deferred row compiles no code on any target, so a configuration may name it and a module that
/// uses it is refused by use (checkModule(), UnsupportedFeature): a configuration of a standard that holds a
/// deferred proposal (as WebAssembly 3.0 held garbage collection until P20b compiled it) still makes a
/// compiled engine, whose identity names its compiled part alone (compiledPartOf()). An Intermediate or
/// Staged row's feature is not admitted: the compiler translates or compiles some of its code (P5b ruling
/// 2026-12-09).
/// @param rows The rows of a feature table.
/// @return The set.
[[nodiscard]] constexpr FeatureSet admittedFeaturesOf(std::span<CompilerFeatureRow const> rows) noexcept
{
    auto admitted = FeatureSet::none();
    for (auto const& row: rows)
        if (row.support == CompilerSupport::Compiled || row.support == CompilerSupport::Deferred)
            admitted = admitted.with(row.feature);
    return admitted;
}

/// The features a compiled engine's configuration may name: admittedFeaturesOf() CompilerFeatureTable.
/// @return The set.
[[nodiscard]] constexpr FeatureSet admittedFeatures() noexcept
{
    return admittedFeaturesOf(CompilerFeatureTable);
}

/// The features whose instructions translation lowers by @p rows: every row but the Deferred ones.
/// translatedFeatures() is this of CompilerFeatureTable; a test passes a table of its own.
/// @param rows The rows of a feature table.
/// @return The set.
[[nodiscard]] constexpr FeatureSet translatedFeaturesOf(std::span<CompilerFeatureRow const> rows) noexcept
{
    auto translated = FeatureSet::none();
    for (auto const& row: rows)
        if (row.support != CompilerSupport::Deferred)
            translated = translated.with(row.feature);
    return translated;
}

/// The features whose instructions translation lowers: every row but the Deferred ones, as checkOpcode()
/// admits them, on every target alike (translation is target-independent). What a compile passes translation
/// (TranslationInput::features); checkModule() refuses up front what its target does not lower yet.
/// @return The set.
[[nodiscard]] constexpr FeatureSet translatedFeatures() noexcept
{
    return translatedFeaturesOf(CompilerFeatureTable);
}

/// translatedFeatures() and @p compiled: what a compile translates, the features its target lowers ahead of
/// CompilerFeatureTable among them (compiledFeaturesFor(), a test's target).
/// @param compiled The features the compile compiles code for.
/// @return The set.
[[nodiscard]] constexpr FeatureSet translatedFeaturesWith(FeatureSet compiled) noexcept
{
    auto translated = translatedFeatures();
    for (auto const& row: CompilerFeatureTable)
        if (compiled.has(row.feature))
            translated = translated.with(row.feature);
    return translated;
}

/// The features whose modules @p rows compile for @p target: the rows whose lowered column names it.
/// @param rows The rows of a feature table.
/// @param target The architecture compiled for.
/// @return The set.
[[nodiscard]] constexpr FeatureSet moduleFeaturesOf(std::span<CompilerFeatureRow const> rows,
                                                    machine::Architecture target) noexcept
{
    auto admitted = FeatureSet::none();
    for (auto const& row: rows)
        if (row.lowered.contains(target))
            admitted = admitted.with(row.feature);
    return admitted;
}

/// The features whose modules the compiler compiles for @p target: what checkModule() admits for it, the
/// Compiled rows and the Staged ones that target lowers. The Intermediate rows are not among them:
/// translate() admits their instructions, but checkModule() refuses their modules. compiledFeatures() is what
/// an engine may enable.
/// @param target The architecture compiled for.
/// @return The set.
[[nodiscard]] constexpr FeatureSet moduleFeatures(machine::Architecture target) noexcept
{
    return moduleFeaturesOf(CompilerFeatureTable, target);
}

/// The features whose modules @p rows compile for some target: the rows whose lowered column names one.
/// moduleFeatures() is this of CompilerFeatureTable; a test passes a table of its own.
/// @param rows The rows of a feature table.
/// @return The set.
[[nodiscard]] constexpr FeatureSet moduleFeaturesOf(std::span<CompilerFeatureRow const> rows) noexcept
{
    auto admitted = FeatureSet::none();
    for (auto const& row: rows)
        if (!row.lowered.empty())
            admitted = admitted.with(row.feature);
    return admitted;
}

/// The features whose modules the compiler compiles for some target: CompilerFeatureTable's Compiled and
/// Staged rows, the union of every target's moduleFeatures(). What the target-independent parts ask (the
/// compile-weight rows, the translation and optimization samples).
/// @return The set.
[[nodiscard]] constexpr FeatureSet moduleFeatures() noexcept
{
    return moduleFeaturesOf(CompilerFeatureTable);
}

/// Whether checkModule() refuses, for @p target, a module that uses @p feature: whether @p target does not
/// lower it (moduleFeatures()).
/// @param feature The feature.
/// @param target The architecture compiled for.
/// @return Whether it does.
[[nodiscard]] constexpr bool refusesModules(Feature feature, machine::Architecture target) noexcept
{
    return !moduleFeatures(target).has(feature);
}

/// The features @p rows' plans compile: the rows whose plan is P5 or P5b, whatever their support, and the
/// rows another plan already compiles; a row of a later plan not compiled yet is left out.
/// @param rows The rows of a feature table.
/// @return The set.
[[nodiscard]] constexpr FeatureSet plannedFeaturesOf(std::span<CompilerFeatureRow const> rows) noexcept
{
    auto planned = FeatureSet::none();
    for (auto const& row: rows)
        if (row.plan == "P5" || row.plan == "P5b" || row.plan == "P20b"
            || row.support == CompilerSupport::Compiled)
            planned = planned.with(row.feature);
    return planned;
}

/// The features the compiler's plans compile: plannedFeaturesOf() CompilerFeatureTable, its rows whose plan
/// is P5 or P5b, whatever their support today (the end of P5b compiles every one of them), and the rows
/// another plan already compiles (threads, P21b's). What a Compiler may be configured with (Compiler's
/// precondition): a module that uses one not compiled yet is still refused by use (checkModule()), and an
/// engine's features are narrowed to compiledFeatures() before any Compiler is made, so the bound only keeps
/// out a feature a later plan adds, while a configuration naming every planned feature compiles today's
/// modules to today's bytes (Compiler.p5CorpusIsByteIdenticalAtAll). Today that is every Feature: garbage
/// collection, P20b's, is planned and refused by use until then.
/// @return The set.
[[nodiscard]] constexpr FeatureSet plannedFeatures() noexcept
{
    return plannedFeaturesOf(CompilerFeatureTable);
}

} // namespace isoline::compiler
