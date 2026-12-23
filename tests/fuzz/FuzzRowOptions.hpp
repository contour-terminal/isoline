// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "FuzzTargets.hpp"
#include "FuzzerEntry.hpp"
#include "ModuleGenerator.hpp"
#include <DifferentialRunner.hpp>
#include <Observation.hpp>
#include <isoline/meta/EnumRows.hpp>

// The run configuration a row of the fuzz-target table (tests/fuzz/targets.txt, P15a D1) passes the
// differential target through libFuzzer's command line: the engines it compares, the lane, and what its
// modules are generated from. libFuzzer warns about a flag it does not know and goes on, and passes it to the
// children of -fork, so the target reads them in its initialization; its replay main takes them too, so a
// finding replays as its row ran it.
namespace isoline::fuzz
{

/// An engine a row may name in its participants column: one row of ParticipantNames each.
enum class ParticipantName : uint8_t
{
    Reference,        ///< The reference interpreter: the expected side.
    Interpreter,      ///< The interpreter under every available dispatch.
    CompiledExplicit, ///< The compiled engine in the lane's mode, every access checked explicitly.
    CompiledGuard,    ///< The compiled engine on guard pages, on each published layout (spec §7).
    CompiledTyped,    ///< CompiledExplicit, its exports called by their typed entries.
    /// The interpreter's debug code under every available dispatch, its state before every instruction
    /// compared with the reference's (differential::debugCodeParticipants()).
    DebugCode,
};

/// The last ParticipantName enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastParticipantName = ParticipantName::DebugCode;

/// What a participant needs of the build and the host it runs on.
enum class ParticipantNeed : uint8_t
{
    Nothing,       ///< It runs in every build, on every host.
    CompiledCode,  ///< A host that runs compiled code (differential::hasCompiledEngine()).
    GuardPageCode, ///< That, a host whose backend runs guard-page code, no sanitizer, and the guard-page
                   ///< target.
};

/// Whether a participant's engine runs GC bodies (P20): a row of feature set gc names only those that do.
enum class GarbageCollectionSupport : uint8_t
{
    Defers, ///< It does not take part in GC lanes yet: its engine refuses a GC body, or its row's runs
            ///< differ.
    Runs,   ///< Its engine runs every GC instruction.
};

/// One participant name: how a row spells it, what it needs, and the participants it runs as.
struct ParticipantNameRow
{
    ParticipantName name;      ///< The name, at its enumerator's index.
    std::string_view spelling; ///< How targets.txt and -isoline_participants= spell it.
    ParticipantNeed need;      ///< What it needs to run.
    /// The participant it runs only beside, which joins it when a row does not name it: a guard-page
    /// participant is compared bit for bit with its exact peer (Participant::exactPeer). None for most.
    std::optional<ParticipantName> peer;
    /// Its participants in a lane.
    std::vector<differential::Participant> (*make)(differential::Lane);
    /// Whether it runs GC bodies, which a row of feature set gc needs of every participant: the reference's
    /// and the fast interpreter's (P20 Task 17) do, and the compiled engine's explicit, guard-page and typed
    /// ones (P20b Task 27).
    GarbageCollectionSupport garbageCollection = GarbageCollectionSupport::Defers;
};

/// The reference interpreter, alone.
/// @param lane The lane (the reference runs alike in each).
/// @return The participant.
[[nodiscard]] std::vector<differential::Participant> referenceParticipants(differential::Lane lane);

/// The interpreter under each available dispatch.
/// @param lane The lane (the interpreters lower Production as they lower Deterministic).
/// @return The participants.
[[nodiscard]] std::vector<differential::Participant> interpreterParticipants(differential::Lane lane);

/// The compiled engine in @p lane's mode with the host CPU's features, every access checked explicitly.
/// Precondition: the host runs compiled code.
/// @param lane The lane.
/// @return The participant.
[[nodiscard]] std::vector<differential::Participant> compiledExplicitParticipants(differential::Lane lane);

/// The compiled engine on guard pages in @p lane's mode, on each published layout. Precondition: the host
/// runs guard-page code, and the process holds the harness's fault handler (DifferentialFuzzer.cpp's
/// guard-page build).
/// @param lane The lane.
/// @return The participants.
[[nodiscard]] std::vector<differential::Participant> compiledGuardParticipants(differential::Lane lane);

/// The compiled engine in @p lane's mode with the host CPU's features, its exports called by their typed
/// entries (differential::typedParticipant()). Precondition: the host runs compiled code.
/// @param lane The lane.
/// @return The participant.
[[nodiscard]] std::vector<differential::Participant> compiledTypedParticipants(differential::Lane lane);

/// Every participant name, at its enumerator's index. Adding one is adding a row and its function.
inline constexpr auto ParticipantNames = std::to_array<ParticipantNameRow>({
    { .name = ParticipantName::Reference,
      .spelling = "reference",
      .need = ParticipantNeed::Nothing,
      .peer = std::nullopt,
      .make = &referenceParticipants,
      .garbageCollection = GarbageCollectionSupport::Runs },
    { .name = ParticipantName::Interpreter,
      .spelling = "interpreter",
      .need = ParticipantNeed::Nothing,
      .peer = std::nullopt,
      .make = &interpreterParticipants,
      .garbageCollection = GarbageCollectionSupport::Runs },
    { .name = ParticipantName::CompiledExplicit,
      .spelling = "compiled-explicit",
      .need = ParticipantNeed::CompiledCode,
      .peer = std::nullopt,
      .make = &compiledExplicitParticipants,
      .garbageCollection = GarbageCollectionSupport::Runs },
    { .name = ParticipantName::CompiledGuard,
      .spelling = "compiled-guard",
      .need = ParticipantNeed::GuardPageCode,
      .peer = ParticipantName::CompiledExplicit,
      .make = &compiledGuardParticipants,
      .garbageCollection = GarbageCollectionSupport::Runs },
    { .name = ParticipantName::CompiledTyped,
      .spelling = "compiled-typed",
      .need = ParticipantNeed::CompiledCode,
      .peer = std::nullopt,
      .make = &compiledTypedParticipants,
      .garbageCollection = GarbageCollectionSupport::Runs },
    { .name = ParticipantName::DebugCode,
      .spelling = "debug-code",
      .need = ParticipantNeed::Nothing,
      .peer = std::nullopt,
      .make = &differential::debugCodeParticipants,
      .garbageCollection = GarbageCollectionSupport::Runs },
});

static_assert(meta::firstMisplacedRow<LastParticipantName>(ParticipantNames, &ParticipantNameRow::name)
                  == meta::NoMisplacedRow,
              "ParticipantNames has one row per ParticipantName, at its enumerator's index");

/// The row of @p name.
/// @param name The participant name.
/// @return Its ParticipantNames row.
[[nodiscard]] constexpr ParticipantNameRow const& participantNameRow(ParticipantName name) noexcept
{
    return ParticipantNames[static_cast<std::size_t>(name)];
}

/// What a row's modules are generated from: one row of FeatureSets each. Full, each lane's own, is the
/// default.
enum class FeatureSetName : uint8_t
{
    Full, ///< Each lane's own generator modes (DifferentialLanes): every feature in lane 1's harness mode.
    MContour, ///< The compiled engine's features alone (GeneratorMode::Compiled), which every engine runs.
    /// GC modules (GeneratorMode::GarbageCollection, P20 Task 14): only for participants that run GC
    /// (ParticipantNameRow::garbageCollection), named; `every` is refused.
    GarbageCollection,
};

/// The last FeatureSetName enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastFeatureSetName = FeatureSetName::GarbageCollection;

/// The generator modes of FeatureSetName::MContour: the compiled engine's (CompiledGeneratorFeatures, within
/// compiler::compiledFeatures()), so that no run is Inconclusive for a feature the compiled engine defers.
inline constexpr auto MContourGeneratorModes = std::to_array<GeneratorMode>({ GeneratorMode::Compiled });

/// The generator modes of FeatureSetName::GarbageCollection.
inline constexpr auto GarbageCollectionGeneratorModes =
    std::to_array<GeneratorMode>({ GeneratorMode::GarbageCollection });

/// One feature set: how a row spells it, the generator modes its modules come in, and whether they hold GC.
struct FeatureSetRow
{
    FeatureSetName name;       ///< The name, at its enumerator's index.
    std::string_view spelling; ///< How targets.txt and -isoline_features= spell it.
    /// The generator modes, one picked per input by its seed; none for each lane's own.
    std::span<GeneratorMode const> modes;
    /// Runs when its modules hold GC bodies: every participant must run them.
    GarbageCollectionSupport garbageCollection = GarbageCollectionSupport::Defers;
};

/// Every feature set, at its enumerator's index.
inline constexpr auto FeatureSets = std::to_array<FeatureSetRow>({
    { .name = FeatureSetName::Full, .spelling = "full", .modes = {} },
    { .name = FeatureSetName::MContour, .spelling = "m-contour", .modes = MContourGeneratorModes },
    { .name = FeatureSetName::GarbageCollection,
      .spelling = "gc",
      .modes = GarbageCollectionGeneratorModes,
      .garbageCollection = GarbageCollectionSupport::Runs },
});

static_assert(meta::firstMisplacedRow<LastFeatureSetName>(FeatureSets, &FeatureSetRow::name)
                  == meta::NoMisplacedRow,
              "FeatureSets has one row per FeatureSetName, at its enumerator's index");

/// The row of @p name.
/// @param name The feature set.
/// @return Its FeatureSets row.
[[nodiscard]] constexpr FeatureSetRow const& featureSetRow(FeatureSetName name) noexcept
{
    return FeatureSets[static_cast<std::size_t>(name)];
}

/// A flag a row passes its target: one row of FuzzRowFlags each.
enum class FuzzRowFlag : uint8_t
{
    Participants, ///< `-isoline_participants=`: `every`, or the reference and the engines compared with it.
    Lane,         ///< `-isoline_lane=`: deterministic or production; every active lane when not given.
    Features,     ///< `-isoline_features=`: full, m-contour or gc; full when not given.
    /// `-isoline_collector=`: copying, or stress for the stress lane (differential::underStressCollector()):
    /// the reference as it is, then every participant under the stress collector.
    Collector,
};

/// The last FuzzRowFlag enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastFuzzRowFlag = FuzzRowFlag::Collector;

/// One flag: its spelling, up to its `=`.
struct FuzzRowFlagRow
{
    FuzzRowFlag flag;          ///< The flag, at its enumerator's index.
    std::string_view spelling; ///< `-isoline_<name>`.
};

/// Every flag, at its enumerator's index.
inline constexpr auto FuzzRowFlags = std::to_array<FuzzRowFlagRow>({
    { .flag = FuzzRowFlag::Participants, .spelling = "-isoline_participants" },
    { .flag = FuzzRowFlag::Lane, .spelling = "-isoline_lane" },
    { .flag = FuzzRowFlag::Features, .spelling = "-isoline_features" },
    { .flag = FuzzRowFlag::Collector, .spelling = "-isoline_collector" },
});

static_assert(meta::firstMisplacedRow<LastFuzzRowFlag>(FuzzRowFlags, &FuzzRowFlagRow::flag)
                  == meta::NoMisplacedRow,
              "FuzzRowFlags has one row per FuzzRowFlag, at its enumerator's index");

/// The run configuration a row passes through libFuzzer's argv.
struct FuzzRowOptions
{
    /// The participants it names, the reference first; none for every engine of the target (`every`).
    std::vector<ParticipantName> participants;
    LaneSelection lanes = LaneSelection::Active;    ///< The lanes it runs.
    FeatureSetName features = FeatureSetName::Full; ///< What its modules are generated from.
    /// Whose collector the participants collect with: Stress runs the stress lane.
    differential::ParticipantCollector collector = differential::ParticipantCollector::Copying;
};

/// Why a row's flags are refused.
enum class FuzzRowOptionsErrorKind : uint8_t
{
    UnknownFlag,         ///< A `-isoline_` token that names no flag, or has no `=`.
    RepeatedFlag,        ///< A flag given twice.
    UnknownValue,        ///< A value the flag does not take.
    NoReference,         ///< Participants that do not start with the reference, the expected side.
    RepeatedParticipant, ///< A participant named twice.
    Unavailable,         ///< A participant this build or host cannot run.
    /// A feature set of GC modules with a participant whose engine defers GC, or with `every`.
    GarbageCollectionDeferred,
};

/// A refused row: why, and the message naming what was refused.
struct FuzzRowOptionsError
{
    FuzzRowOptionsErrorKind kind = FuzzRowOptionsErrorKind::UnknownFlag; ///< Why.
    std::string message;                                                 ///< What to print.
};

/// Parses -isoline_participants=, -isoline_lane= and -isoline_features= among @p arguments; every other token
/// (libFuzzer's flags, corpus directories, input files) is left alone. Unknown values are named errors.
/// @param arguments The command line, after the program's name.
/// @return The options, or why they are refused.
[[nodiscard]] std::expected<FuzzRowOptions, FuzzRowOptionsError> parseFuzzRowOptions(
    std::span<std::string_view const> arguments);

/// Whether a build or host offers what a participant needs.
enum class HostCapability : uint8_t
{
    Absent,  ///< It does not.
    Present, ///< It does.
};

/// What the running build and host offer a row's participants.
struct ParticipantHost
{
    std::string_view sanitizer; ///< The build's ISOLINE_SANITIZE: empty without one.
    EngineSet engines =
        EngineSet::Explicit; ///< The target's engine set: guard-page code needs WithGuardPages.
    HostCapability compiledCode = HostCapability::Absent;  ///< Whether the host runs compiled code.
    HostCapability guardPageCode = HostCapability::Absent; ///< Whether its backend runs guard-page code.
};

/// What this build and host offer the target of engine set @p engines.
/// @param engines The target's engine set.
/// @return The build's sanitizer, and what the host runs.
[[nodiscard]] ParticipantHost thisParticipantHost(EngineSet engines) noexcept;

/// Refuses @p options when @p host cannot run every participant they name (with their peers): a row never
/// runs with fewer participants than it names, and an unavailable one is refused at initialization, never
/// skipped.
/// @param options The row's options.
/// @param host What the build and host offer.
/// @return Nothing, or the first participant refused and why.
[[nodiscard]] std::expected<void, FuzzRowOptionsError> checkParticipants(FuzzRowOptions const& options,
                                                                         ParticipantHost const& host);

/// @p names, each preceded by its peer (ParticipantNameRow::peer) where @p names does not hold it, once each.
/// @param names A row's participants.
/// @return The participants it runs.
[[nodiscard]] std::vector<ParticipantName> expandedParticipants(std::span<ParticipantName const> names);

/// The differential run @p options select on the target of engine set @p engines.
/// @param options The row's options.
/// @param engines The target's engine set.
/// @return Its lanes, generator modes and participants.
[[nodiscard]] DifferentialSelection selectionFor(FuzzRowOptions const& options, EngineSet engines);

/// What @p options compare, for a target's first line: the participants, the lanes and the feature set.
/// @param options The row's options.
/// @return The text.
[[nodiscard]] std::string describeRowOptions(FuzzRowOptions const& options);

} // namespace isoline::fuzz
