// SPDX-License-Identifier: Apache-2.0
#pragma once

// Which references compiled code keeps for a collection at a safepoint, and what a collection may do to them
// (P20 Decisions D5, D6, D8). A compile without garbage collection roots only exnrefs, which never move (P5b
// Decision D16: every root in its cell, dead ones too, a register copy across a safepoint harmless). A
// compile with it also roots every reference of the any hierarchy and every externref (an externalized
// object, D2), whose objects a collection moves: none stays in a register across a safepoint, and the root
// policy decides whether the dead ones are kept (AbstractStack, the interpreters' root set) or only counted
// (Live).

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include <isoline/Features.hpp>
#include <isoline/compiler/CompilerFeatureTable.hpp>
#include <isoline/meta/EnumRows.hpp>
#include <isoline/runtime/ExecutionMode.hpp>

namespace isoline::compiler
{

/// Which references a stack map keeps at a safepoint where a collection may move objects (D6).
enum class RootPolicy : uint8_t
{
    /// The reference's root set: every traced local and operand of the abstract stack, dead ones included,
    /// as the interpreters report them, so that a deterministic run reaches the heap limit where they do.
    AbstractStack,
    /// Only the references live past the safepoint, as Wasmtime and V8 keep them; a dead one is counted as an
    /// opaque item, so the logical root count stays the reference's. It keeps a subset alive, so it may only
    /// succeed where AbstractStack traps with AllocationLimitExceeded, never the reverse (D6, lane 2).
    Live,
};

/// The last RootPolicy enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastRootPolicy = RootPolicy::Live;

/// What a stack map does with a root that is dead past its safepoint.
enum class DeadRoots : uint8_t
{
    Kept,    ///< Its cell is a slot of the map, read and forwarded as a live one's.
    Counted, ///< It is counted among the map's opaque items, and its cell is not read.
};

/// One RootPolicy, and what it does.
struct RootPolicyRow
{
    RootPolicy policy;     ///< The policy; equal to the row's index.
    std::string_view name; ///< Its name, for diagnostics.
    DeadRoots deadRoots;   ///< What a map does with a dead root under it, where objects may move.
};

/// Every RootPolicy, at its enumerator's index.
inline constexpr auto RootPolicyTable = std::to_array<RootPolicyRow>({
    { .policy = RootPolicy::AbstractStack, .name = "abstract-stack", .deadRoots = DeadRoots::Kept },
    { .policy = RootPolicy::Live, .name = "live", .deadRoots = DeadRoots::Counted },
});

static_assert(meta::firstMisplacedRow<LastRootPolicy>(RootPolicyTable, &RootPolicyRow::policy)
                  == meta::NoMisplacedRow,
              "RootPolicyTable has one row per RootPolicy, at its enumerator's index");

/// One execution mode's root policy (D6).
struct ModeRootPolicyRow
{
    runtime::ExecutionMode mode; ///< The mode; equal to the row's index.
    RootPolicy policy;           ///< The policy a compile in it takes.
};

/// Every execution mode's root policy, at its enumerator's index: Production keeps only the live references,
/// Deterministic the abstract stack, as the interpreters do.
inline constexpr auto ModeRootPolicyTable = std::to_array<ModeRootPolicyRow>({
    { .mode = runtime::ExecutionMode::Production, .policy = RootPolicy::Live },
    { .mode = runtime::ExecutionMode::Deterministic, .policy = RootPolicy::AbstractStack },
});

static_assert(meta::firstMisplacedRow<runtime::LastExecutionMode>(ModeRootPolicyTable,
                                                                  &ModeRootPolicyRow::mode)
                  == meta::NoMisplacedRow,
              "ModeRootPolicyTable has one row per ExecutionMode, at its enumerator's index");

/// The root policy of a compile in @p mode (ModeRootPolicyTable).
[[nodiscard]] constexpr RootPolicy rootPolicyOf(runtime::ExecutionMode mode) noexcept
{
    return ModeRootPolicyTable[static_cast<std::size_t>(mode)].policy;
}

/// What a function's safepoint roots are to the register allocator and the stack maps.
enum class SafepointRoots : uint8_t
{
    /// Exnrefs only, which no collection moves (D8; P5b Decision D16): every root a slot of the map, dead
    /// ones too, and a root may stay in a register across a safepoint. P5b's code, byte for byte.
    Fixed,
    /// References a collection may move, under RootPolicy::AbstractStack: every root a slot of the map, dead
    /// ones too; none in a register across a safepoint where it is live past it, reloaded from its cell.
    MovingEvery,
    /// References a collection may move, under RootPolicy::Live: only the roots live past the safepoint are
    /// slots of its map, the rest opaque items; none in a register across a safepoint.
    MovingLive,
};

/// The last SafepointRoots enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastSafepointRoots = SafepointRoots::MovingLive;

/// Whether a collection may move what a root holds.
enum class RootMotion : uint8_t
{
    Fixed,  ///< Never: a register copy of the root stays valid across a safepoint.
    Moving, ///< It may: past a safepoint, the root's value is its cell's.
};

/// One SafepointRoots, and what the allocator does with it.
struct SafepointRootsRow
{
    SafepointRoots roots;  ///< The kind; equal to the row's index.
    std::string_view name; ///< Its name, for diagnostics.
    RootMotion motion;     ///< Whether a collection may move what the roots hold.
    DeadRoots deadRoots;   ///< What a map does with a root dead past its safepoint.
};

/// Every SafepointRoots, at its enumerator's index.
inline constexpr auto SafepointRootsTable = std::to_array<SafepointRootsRow>({
    { .roots = SafepointRoots::Fixed,
      .name = "fixed",
      .motion = RootMotion::Fixed,
      .deadRoots = DeadRoots::Kept },
    { .roots = SafepointRoots::MovingEvery,
      .name = "moving-every",
      .motion = RootMotion::Moving,
      .deadRoots = DeadRoots::Kept },
    { .roots = SafepointRoots::MovingLive,
      .name = "moving-live",
      .motion = RootMotion::Moving,
      .deadRoots = DeadRoots::Counted },
});

static_assert(meta::firstMisplacedRow<LastSafepointRoots>(SafepointRootsTable, &SafepointRootsRow::roots)
                  == meta::NoMisplacedRow,
              "SafepointRootsTable has one row per SafepointRoots, at its enumerator's index");

/// The row of @p roots.
[[nodiscard]] constexpr SafepointRootsRow const& safepointRootsRow(SafepointRoots roots) noexcept
{
    return SafepointRootsTable[static_cast<std::size_t>(roots)];
}

/// The features a compile of @p features compiles code for: their compiled part (compiledPartOf()), and
/// those of them its target lowers ahead of CompilerFeatureTable (ITarget::loweredFeatures()): a test's
/// target that names a Deferred row's feature, as P20b's executed tests name garbage collection before Task
/// 26 flips its row. A backend's own target lowers its table's rows alone, so for it this is the compiled
/// part.
/// @param features The compile's features (CompileConfig::features).
/// @param lowered The features its target lowers.
/// @return The set.
[[nodiscard]] constexpr FeatureSet compiledFeaturesFor(FeatureSet features, FeatureSet lowered) noexcept
{
    auto compiled = compiledPartOf(CompilerFeatureTable, features);
    for (auto const& row: CompilerFeatureTable)
        if (features.has(row.feature) && lowered.has(row.feature))
            compiled = compiled.with(row.feature);
    return compiled;
}

/// Whether a compile of @p features roots references a collection may move: where the features it compiles
/// code for hold garbage collection (compiledFeaturesFor()), any frame of the store may hold an object, an
/// externalized one in an externref included (D2), whether or not its module uses the feature. A Deferred row
/// compiles no code: a configuration that names garbage collection before the compiler compiles it (P20b Task
/// 26) changes no module's code (Compiler.p5CorpusIsByteIdenticalAtAll).
/// @param features The compile's features (CompileConfig::features).
/// @param lowered The features its target lowers (ITarget::loweredFeatures()).
/// @return Moving where they hold it; Fixed otherwise.
[[nodiscard]] constexpr RootMotion rootMotionFor(FeatureSet features, FeatureSet lowered) noexcept
{
    return compiledFeaturesFor(features, lowered).has(Feature::GarbageCollection) ? RootMotion::Moving
                                                                                  : RootMotion::Fixed;
}

/// What the safepoint roots of a compile of @p features under @p policy are: Fixed without garbage
/// collection, whatever the policy (P5b's exnref roots); the policy's moving kind with it.
/// @param features The compile's features (CompileConfig::features).
/// @param lowered The features its target lowers (ITarget::loweredFeatures()).
/// @param policy The compile's root policy (CompileConfig::rootPolicy).
[[nodiscard]] constexpr SafepointRoots safepointRootsFor(FeatureSet features,
                                                         FeatureSet lowered,
                                                         RootPolicy policy) noexcept
{
    if (rootMotionFor(features, lowered) == RootMotion::Fixed)
        return SafepointRoots::Fixed;
    return RootPolicyTable[static_cast<std::size_t>(policy)].deadRoots == DeadRoots::Kept
               ? SafepointRoots::MovingEvery
               : SafepointRoots::MovingLive;
}

} // namespace isoline::compiler
