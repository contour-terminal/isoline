// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "ModuleGenerator.hpp"
#include <DifferentialRunner.hpp>
#include <Observation.hpp>
#include <WorkBudget.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/interpreter/Lowering.hpp>
#include <isoline/meta/EnumRows.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/validate/ValidatedModule.hpp>

// What each fuzz target does with one input, apart from libFuzzer's entry point, so that the unit tests run
// the same code on chosen inputs and the targets stay one call each (DifferentialFuzzer.cpp, LoadFuzzer.cpp,
// TextFuzzer.cpp).

namespace isoline::fuzz
{

/// The leading bytes of a differential input that are its argument seed: a u64, little-endian, as the
/// corpus names a module's seed (`<seed>.wasm`), so that a finding becomes a regression module as it is.
inline constexpr auto ArgumentSeedBytes = std::size_t { 8 };

/// A differential input, split.
struct DifferentialInput
{
    uint64_t seed = 0;                        ///< The argument seed (differential::seedBytes()).
    std::span<std::byte const> moduleEntropy; ///< What the module is generated from: the rest.
};

/// Splits a differential input: its first ArgumentSeedBytes are the seed (missing bytes zero), the rest
/// the module's entropy.
/// @param input The fuzzer's bytes.
/// @return The seed and the entropy.
[[nodiscard]] DifferentialInput splitDifferentialInput(std::span<std::byte const> input) noexcept;

/// Whether a lane is worth fuzzing.
enum class LaneActivity : uint8_t
{
    Inactive, ///< Identical to an active lane, until an engine lowers it otherwise: no campaign, no smoke
              ///< run.
    Active,   ///< Fuzzed: by default, in campaigns and in CI's smoke run.
};

/// The generator modes lane 1's modules come in: every feature, and the compiled engine's alone, so that the
/// compiled participant runs on half of them rather than refusing nearly all.
inline constexpr auto DeterministicGeneratorModes =
    std::to_array<GeneratorMode>({ GeneratorMode::Harness, GeneratorMode::Compiled });

/// The generator mode lane 2's modules come in: the compiled engine's features, since the interpreters lower
/// Production as they lower Deterministic.
inline constexpr auto ProductionGeneratorModes = std::to_array<GeneratorMode>({ GeneratorMode::Compiled });

/// One lane of the differential target: whether it is fuzzed, how its modules are generated, and why.
struct DifferentialLaneRow
{
    differential::Lane lane;
    LaneActivity activity;
    /// What its modules do with their NaNs: lane 2's are canonicalized, so it compares them exactly.
    NanPolicy nans;
    /// The generator modes its modules come in, one picked per input by its seed (generatorModeFor()).
    std::span<GeneratorMode const> modes;
    std::string_view reason;
};

/// Every lane, in Lane order (P5 Decision "Differential lanes"). Lane 2 is active since P5's compiler lowers
/// Production otherwise: without canonicalizing a NaN.
inline constexpr auto DifferentialLanes = std::to_array<DifferentialLaneRow>({
    { .lane = differential::Lane::Deterministic,
      .activity = LaneActivity::Active,
      .nans = NanPolicy::Raw,
      .modes = DeterministicGeneratorModes,
      .reason = "lane 1: every engine, every observable exactly, NaN payloads included" },
    { .lane = differential::Lane::Production,
      .activity = LaneActivity::Active,
      .nans = NanPolicy::Canonicalize,
      .modes = ProductionGeneratorModes,
      .reason =
          "lane 2: the compiled engine lowers Production otherwise; its modules' NaNs are canonicalized, "
          "so it compares exactly" },
});

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: DifferentialLanes)
            if (static_cast<std::size_t>(row.lane) != index++)
                return false;
        return true;
    }(),
    "DifferentialLanes holds one row per Lane, at the index of its enumerator");

/// The generator mode of the input of @p seed in @p row's lane: one of its modes, by the seed's high half.
/// @param row The lane.
/// @param seed The input's argument seed.
/// @return The mode.
[[nodiscard]] GeneratorMode generatorModeFor(DifferentialLaneRow const& row, uint64_t seed) noexcept;

/// generatorModeFor() among @p modes in place of the lane's own, when any are given.
/// @param row The lane.
/// @param modes The modes to pick from; none for the lane's own (DifferentialLaneRow::modes).
/// @param seed The input's argument seed.
/// @return The mode.
[[nodiscard]] GeneratorMode generatorModeFor(DifferentialLaneRow const& row,
                                             std::span<GeneratorMode const> modes,
                                             uint64_t seed) noexcept;

/// The lanes a differential run compares.
enum class LaneSelection : uint8_t
{
    Active,        ///< Every Active lane of DifferentialLanes, the first's reference observations reused.
    Deterministic, ///< Lane 1 alone.
    Production,    ///< Lane 2 alone, active or not.
};

/// The generator limits the differential target builds its modules with: the defaults, with each lane's
/// NanPolicy and its engine set's AccessEdges, but the extra functions its work budget has room for
/// (differential::budgetedFunctions()): every participant compiles or lowers each, which no step charges, so
/// the default's 8,192 took an input past libFuzzer's timeout on the arm64 runner under ASan; and the extra
/// globals of a GC module the stress lane has room for (differential::budgetedGcGlobals()): it walks each at
/// every collection, so the default's 32,768 took inputs past it on both hosts (P20b's campaign).
inline constexpr auto DifferentialGeneratorLimits =
    GeneratorLimits { .maxExtraFunctions = differential::budgetedFunctions(),
                      .maxGcExtraGlobals = differential::budgetedGcGlobals() };

/// Which engines the differential target compares: differential::EngineSets.
using differential::EngineSet;
using differential::engineSetNamed;

/// How the differential target generates its modules for one engine set.
struct EngineSetGeneration
{
    EngineSet set = EngineSet::Explicit;         ///< The set.
    AccessEdges accessEdges = AccessEdges::Rare; ///< How often its modules' accesses lie at an edge.
};

/// Every EngineSet's generation, at its enumerator's index. The guard-page set biases its modules' accesses
/// to the edges (AccessEdges::Biased), where guard-page code faults and explicit code branches. It runs only
/// where Isoline's handler may install over every other (differential::everyEngineWithGuardPages()): its
/// fuzzer is built only without sanitizers, and run with -handle_segv=0 -handle_bus=0
/// (tests/fuzz/CMakeLists.txt).
inline constexpr auto EngineSetGenerations = std::to_array<EngineSetGeneration>({
    { .set = EngineSet::Explicit, .accessEdges = AccessEdges::Rare },
    { .set = EngineSet::WithGuardPages, .accessEdges = AccessEdges::Biased },
});

static_assert(meta::firstMisplacedRow<differential::LastEngineSet>(EngineSetGenerations,
                                                                   &EngineSetGeneration::set)
                  == meta::NoMisplacedRow,
              "EngineSetGenerations has one row per enumerator, at its index");

/// How the differential target generates its modules for the collector a selection's participants run
/// under (DifferentialSelection::collector).
struct CollectorGeneration
{
    differential::ParticipantCollector collector = differential::ParticipantCollector::Copying; ///< It.
    /// GeneratorLimits::maxExtraGlobals: every store root a collection walks, which on the stress lane it
    /// walks at every safepoint (D5).
    uint32_t maxExtraGlobals = DifferentialGeneratorLimits.maxExtraGlobals;
    std::string_view reason; ///< Why.
};

/// Every ParticipantCollector's generation, at its enumerator's index. The stress lane's modules define fewer
/// extra globals: it runs one participant more than a plain lane (underStressCollector()), each walking every
/// global at each stress collection, and P20a's campaign timed out on modules of 32,774 globals there
/// (timeout-stress-global-roots.bin); 2,048 keep such an input within a quarter of the timeout under ASan.
inline constexpr auto CollectorGenerations = std::to_array<CollectorGeneration>({
    { .collector = differential::ParticipantCollector::Copying,
      .maxExtraGlobals = DifferentialGeneratorLimits.maxExtraGlobals,
      .reason = "the differential target's own" },
    { .collector = differential::ParticipantCollector::Stress,
      .maxExtraGlobals = 2'048,
      .reason = "a stress collection walks every global at every safepoint" },
});

static_assert(meta::firstMisplacedRow<differential::LastParticipantCollector>(CollectorGenerations,
                                                                              &CollectorGeneration::collector)
                  == meta::NoMisplacedRow,
              "CollectorGenerations has one row per ParticipantCollector, at its index");

/// Whether a run's verdict on a module of @p mode is a finding: a Finding, and an Inconclusive one of
/// GeneratorMode::Compiled, whose modules are within the compiled engine's features.
/// @param mode The module's generator mode.
/// @param verdict The run's verdict.
/// @return Whether it is.
[[nodiscard]] bool isFindingFor(GeneratorMode mode, differential::Verdict verdict) noexcept;

/// The module a differential input generates in @p row's lane: of its NanPolicy and its generator mode for
/// the input's seed (generatorModeFor()).
/// @param input The input, split.
/// @param row The lane.
/// @return The module's bytes.
[[nodiscard]] std::vector<std::byte> differentialModule(DifferentialInput const& input,
                                                        DifferentialLaneRow const& row);

/// differentialModule() for engine set @p engines: its accesses as often at an edge as the set's row says.
/// @param input The input, split.
/// @param row The lane.
/// @param engines The engine set.
/// @return The module's bytes.
[[nodiscard]] std::vector<std::byte> differentialModule(DifferentialInput const& input,
                                                        DifferentialLaneRow const& row,
                                                        EngineSet engines);

/// differentialModule() for engine set @p engines among generator modes @p modes (generatorModeFor()).
/// @param input The input, split.
/// @param row The lane.
/// @param engines The engine set.
/// @param modes The generator modes to pick from; none for the lane's own.
/// @return The module's bytes.
[[nodiscard]] std::vector<std::byte> differentialModule(DifferentialInput const& input,
                                                        DifferentialLaneRow const& row,
                                                        EngineSet engines,
                                                        std::span<GeneratorMode const> modes);

/// differentialModule() whose GeneratorMode::Compiled modules draw from @p compiledFeatures
/// (GeneratorLimits::compiledFeatures): what a committed input replays with, the set it names.
/// @param input The input, split.
/// @param row The lane.
/// @param engines The engine set.
/// @param modes The generator modes to pick from; none for the lane's own.
/// @param compiledFeatures The features a compiled-mode module draws from.
/// @return The module's bytes.
[[nodiscard]] std::vector<std::byte> differentialModule(DifferentialInput const& input,
                                                        DifferentialLaneRow const& row,
                                                        EngineSet engines,
                                                        std::span<GeneratorMode const> modes,
                                                        FeatureSet compiledFeatures);

/// differentialModule() for participants under @p collector: its CollectorGenerations row's limits.
/// @param input The input, split.
/// @param row The lane.
/// @param engines The engine set.
/// @param modes The generator modes to pick from; none for the lane's own.
/// @param compiledFeatures The features a compiled-mode module draws from.
/// @param collector The collector the participants run under.
/// @return The module's bytes.
[[nodiscard]] std::vector<std::byte> differentialModule(DifferentialInput const& input,
                                                        DifferentialLaneRow const& row,
                                                        EngineSet engines,
                                                        std::span<GeneratorMode const> modes,
                                                        FeatureSet compiledFeatures,
                                                        differential::ParticipantCollector collector);

/// How many of a lane's runs the differential target observes: one in eight (P5 Decision "Differential
/// lanes"), since the observer forces the slow path of every poll, and the rest keep the fast paths fuzzed.
inline constexpr auto DifferentialObservers = differential::ObserverPlan { .observedOneIn = 8 };

/// Generates a module from @p input for each selected lane (its row's NanPolicy and generator mode) and runs
/// it on every engine of the build for the lane, under differential::laneLimitsFor() (FuzzLimits, its steps
/// sized from libFuzzer's timeout and the build), with the interruption plan the seed asks for
/// (differential::interruptionFor()) on the runs DifferentialObservers observes. A generated module that does
/// not validate is the generator's divergence: participant "generator", field "validation".
/// @param input The fuzzer's bytes (splitDifferentialInput()).
/// @param lanes The lanes.
/// @return The most severe verdict of the lanes (never Finding), or the first divergence.
[[nodiscard]] std::expected<differential::Verdict, differential::Divergence> runDifferential(
    std::span<std::byte const> input, LaneSelection lanes);

/// What a differential input generates, and what each engine instantiates in one store.
enum class DifferentialForm : uint8_t
{
    LoneModule, ///< One module, which imports the host's functions alone (differentialModule()).
    LinkedPair, ///< A provider and a consumer whose calls cross instances (differentialPair()).
};

/// What a differential run compares, and on which modules: what a fuzz-table row selects
/// (FuzzRowOptions.hpp).
struct DifferentialSelection
{
    LaneSelection lanes = LaneSelection::Active; ///< The lanes it runs.
    EngineSet engines = EngineSet::Explicit; ///< The target's engine set, which its modules' edges follow.
    /// The generator modes its modules come in, one picked per input by its seed; none for each lane's own.
    std::span<GeneratorMode const> modes {};
    /// Its participants in a lane, the reference first; none for the engine set's own (EngineSets).
    std::function<std::vector<differential::Participant>(differential::Lane)> participants {};
    /// The features its GeneratorMode::Compiled modules draw from: the live fuzzer's, or the set a committed
    /// input names (GeneratorLimits::compiledFeatures).
    FeatureSet compiledFeatures = CompiledGeneratorFeatures;
    /// The collector its stressed participants run under, whose CollectorGenerations row its modules follow.
    differential::ParticipantCollector collector = differential::ParticipantCollector::Copying;
    /// What its inputs generate: the target's, not a row's (DifferentialEntry.hpp).
    DifferentialForm form = DifferentialForm::LoneModule;
};

/// The runner runDifferential() compares @p modules with in @p row's lane: @p selection's participants,
/// within the modules' limits for them (differential::laneLimitsFor(), as the replay's:
/// differential::replayRunner()), interrupted by @p seed's plan and observed one run in
/// DifferentialObservers.
/// @param modules The loaded modules of a run, in the order they are instantiated: one, or those it links.
/// @param row The lane.
/// @param selection What it compares: its participants, or its engine set's.
/// @param seed The argument seed.
/// @return The runner.
[[nodiscard]] differential::DifferentialRunner differentialRunnerFor(
    std::span<differential::LoadedModule const> modules,
    DifferentialLaneRow const& row,
    DifferentialSelection const& selection,
    std::span<std::byte const> seed);

/// The linked pair a differential input generates in @p row's lane for @p selection: the input's entropy is
/// the pair's (generateLinkedPair(), which splits it between the two modules), its seed picks the generator
/// mode, which both modules have, and the limits are differentialModule()'s, but half its extra functions and
/// globals for each module: what bounds them is the time one input takes.
/// Precondition (checked): the mode imports the host's functions, which the garbage-collection mode does not.
/// @param input The input, split.
/// @param row The lane.
/// @param selection What it is generated for.
/// @return The pair.
[[nodiscard]] LinkedPair differentialPair(DifferentialInput const& input,
                                          DifferentialLaneRow const& row,
                                          DifferentialSelection const& selection);

/// runDifferential() of @p selection: its lanes, its participants, its modules' generator modes.
/// @param input The fuzzer's bytes (splitDifferentialInput()).
/// @param selection What it compares.
/// @return As runDifferential().
[[nodiscard]] std::expected<differential::Verdict, differential::Divergence> runDifferential(
    std::span<std::byte const> input, DifferentialSelection const& selection);

/// runDifferential() on engine set @p engines, its modules generated by the set's row (EngineSets).
/// @param input The fuzzer's bytes (splitDifferentialInput()).
/// @param lanes The lanes.
/// @param engines The engine set.
/// @return As runDifferential().
[[nodiscard]] std::expected<differential::Verdict, differential::Divergence> runDifferential(
    std::span<std::byte const> input, LaneSelection lanes, EngineSet engines);

/// How a module fed to the load target ended.
enum class LoadVerdict : uint8_t
{
    Refused,    ///< It does not decode or validate.
    OverBudget, ///< Lowering refused it at the compile budget.
    Lowered,    ///< It lowered within the budget and every published bound.
};

/// One lowered function's code words, and its bound (interpreter::codeBoundWords()).
struct FunctionWords
{
    uint64_t words = 0;
    uint64_t bound = 0;
};

/// What a lowering measured, which judgeLowering() holds against linear lowering's published bounds.
struct LoweringMeasures
{
    uint64_t peak = 0;   ///< The arena's peak.
    uint64_t budget = 0; ///< Its budget.
    /// Why lowering refused the module, or nothing when it lowered.
    std::optional<interpreter::LoweringFailure> refusal;
    std::vector<FunctionWords> functions; ///< Each lowered function's code words.
    uint64_t work = 0;                    ///< LoweringStats::work.
    uint64_t bodyUnits = 0;               ///< LoweringStats::bodyUnits.
};

/// Holds a lowering against its published bounds (Lowering.hpp), each a row of its own: the arena's peak
/// within its budget, the compile budget the only refusal, every function's code within codeBoundWords(),
/// and the work within WorkPerBodyUnit per body unit.
/// @param measures What the lowering measured.
/// @return OverBudget or Lowered, or the bound broken, as text.
[[nodiscard]] std::expected<LoadVerdict, std::string> judgeLowering(LoweringMeasures const& measures);

/// The compile budget the load target lowers within: small, so that a lowering that is not linear in its
/// input meets it, or the fuzzer's RSS limit, well before its timeout.
inline constexpr auto LoadCompileBudget = uint64_t { 16 } << 20;

/// Loads @p bytes with every feature and lowers the module for the Switch dispatch within @p compileBudget,
/// then judges the lowering (judgeLowering()).
/// @param bytes The module's bytes.
/// @param compileBudget The arena's budget.
/// @return The verdict, or the bound the lowering broke, as text.
[[nodiscard]] std::expected<LoadVerdict, std::string> runLoad(std::span<std::byte const> bytes,
                                                              uint64_t compileBudget);

/// The largest binary the text target compiles: a source that asks for more is refused as it reaches it.
inline constexpr auto TextModuleBytes = std::size_t { 4 } << 20;

/// Compiles @p bytes as the text format, and gives a binary it compiles to the load target (runLoad()).
/// @param bytes The source.
/// @return Refused when the text does not compile, else runLoad()'s verdict or the bound broken.
[[nodiscard]] std::expected<LoadVerdict, std::string> runText(std::span<std::byte const> bytes);

/// Where the compile target's module comes from.
enum class CompileSource : uint8_t
{
    Generated, ///< generateModule() of the input's rest, in GeneratorMode::Compiled.
    Raw,       ///< The input's rest itself, through load: decoded and validated with every feature.
};

/// What a compile target input asks for: its first byte's bits, then the module's bytes or entropy.
struct CompileInput
{
    CompileSource source = CompileSource::Generated; ///< Bit 0.
    runtime::ExecutionMode mode =
        runtime::ExecutionMode::Production; ///< Bit 1: Production, or Deterministic.
    /// Bit 2: the target's CPU features, its architecture's baseline or every CpuFeature of it (code that is
    /// compiled only, never run, may use them all; another architecture's its target refuses).
    compiler::machine::CpuFeatures features {};
    NanPolicy nans = NanPolicy::Raw; ///< Bit 3: what a generated module does with its NaNs.
    /// Bit 4: the architecture compiled for (CompileArchitectures), under the host's OS ABI.
    compiler::machine::Architecture architecture = compiler::machine::Architecture::X64;
    std::span<std::byte const> moduleBytes; ///< The rest: the module, or its entropy.
};

/// The architectures the compile target compiles for, by bit 4 of its first byte: every backend's, on every
/// host, since nothing compiled runs.
inline constexpr auto CompileArchitectures =
    std::to_array({ compiler::machine::Architecture::X64, compiler::machine::Architecture::Arm64 });

/// Splits a compile target input (an empty one is a generated module of empty entropy).
/// @param input The fuzzer's bytes.
/// @return What it asks for.
[[nodiscard]] CompileInput splitCompileInput(std::span<std::byte const> input) noexcept;

/// How a module fed to the compile target ended.
enum class CompileVerdict : uint8_t
{
    Invalid,  ///< Raw bytes that do not decode or validate.
    Refused,  ///< Raw bytes the compiler refused as it may: a deferred feature, a limit, a budget.
    Compiled, ///< The compiler compiled it.
};

/// The compile errors a raw module may be refused with but that are a compiler bug all the same: a frame the
/// published frame rule does not bound (P5 Decision "Native frames are bounded"), a cancellation nobody
/// asked for, a target refused after it was made, and a pass that left a function ill-formed. A generated
/// module, of the compiled engine's features and far within every limit, must compile: any error is one.
inline constexpr auto RawCompileFindings = std::to_array<compiler::CompileErrorCode>({
    compiler::CompileErrorCode::FrameTooLarge,
    compiler::CompileErrorCode::Cancelled,
    compiler::CompileErrorCode::UnsupportedTarget,
    compiler::CompileErrorCode::InternalVerificationFailed,
});

/// Whether a compile error of a module from @p source is a finding: any for a generated module; for raw
/// bytes one of RawCompileFindings, an UnsupportedFeature of a feature the compiler does not defer for
/// @p target (refusalOf(): the compiler refused what its CompilerFeatureTable says @p target compiles), or an
/// ArtifactTooLarge that is not above @p artifactBound (the code grew past a cap the compiler did not
/// derive).
/// @param source Where the module came from.
/// @param error The error.
/// @param artifactBound The cap an ArtifactTooLarge of @p error must name (artifactBoundOf()).
/// @param target The architecture the module was compiled for.
/// @return Whether it is.
[[nodiscard]] bool isCompileFinding(CompileSource source,
                                    compiler::CompileError const& error,
                                    uint64_t artifactBound,
                                    compiler::machine::Architecture target) noexcept;

/// The code cap an ArtifactTooLarge @p error of @p module may name: its function's, derived from the
/// function's shape (compiler::artifactCapOf()); compiler::MaxModuleCodeBytes when it names none (only the
/// module's code as a whole is a raw module's to grow, never the entry trampoline).
/// @param module The module compiled.
/// @param config How it was compiled.
/// @param error The error.
/// @return The bytes.
[[nodiscard]] uint64_t artifactBoundOf(validate::ValidatedModule const& module,
                                       compiler::CompileConfig const& config,
                                       compiler::CompileError const& error) noexcept;

/// The compile budget the compile target compiles within: api::LoadLimits::maxCompileBytes' default, which
/// the fuzzer's RSS limit (2 GiB) holds with room for its own.
inline constexpr auto CompileFuzzBudget = uint64_t { 256 } << 20;

/// Compiles the module @p input asks for (splitCompileInput()) for this build's x86-64 target, through the
/// Compiler alone: nothing is sealed or run, so it runs on every host.
/// @param input The fuzzer's bytes.
/// @return The verdict; or, for a compile error that is a finding (RawCompileFindings, or any for a generated
///         module), the error as text.
[[nodiscard]] std::expected<CompileVerdict, std::string> runCompile(std::span<std::byte const> input);

/// runCompile() whose generated module draws from @p compiledFeatures (GeneratorLimits::compiledFeatures):
/// what a committed input replays with, the set it names.
/// @param input The fuzzer's bytes.
/// @param compiledFeatures The features a generated module draws from.
/// @return As runCompile().
[[nodiscard]] std::expected<CompileVerdict, std::string> runCompile(std::span<std::byte const> input,
                                                                    FeatureSet compiledFeatures);

/// The most bytes an x86-64 instruction takes.
inline constexpr auto LongestInstructionBytes = std::size_t { 15 };

/// Decodes @p bytes from each offset with x86-64's disassembler, and dumps them as one function's code in
/// the assembly format: every instruction it reads lies within the bytes, at most LongestInstructionBytes
/// long, and has a text; the dump renders. Reading past the bytes is the sanitizer's finding.
/// @param bytes The code.
/// @return Nothing; or the rule broken, as text.
[[nodiscard]] std::expected<void, std::string> runDisassembly(std::span<std::byte const> bytes);

} // namespace isoline::fuzz
