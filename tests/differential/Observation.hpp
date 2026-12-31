// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "ObservedReference.hpp"
#include <isoline/garbagecollection/Collector.hpp>
#include <isoline/numerics/RelaxedResults.hpp>
#include <isoline/reference/ReferenceInterpreter.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Instantiate.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/runtime/ModuleCode.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/validate/ValidatedModule.hpp>

/// The differential harness: one module run by every participant (an executor and the code it runs), each
/// observation compared exactly with the first participant's.
namespace isoline::differential
{

/// The lanes of the specification's differential testing (§11): what the code is lowered for.
///
/// The interpreters lower both modes alike, to the canonical-NaN kernels; the compiled engine lowers
/// Production without canonicalizing a NaN. Lane 1 compares every observable exactly, and so does lane 2 on a
/// module whose floats are canonicalized as they are made (ModuleNans::Canonical); on any other module lane 2
/// tolerates a difference solely in NaN-valued float results and globals (Comparison.hpp's LaneRules).
enum class Lane : uint8_t
{
    Deterministic, ///< Lane 1: ExecutionMode::Deterministic.
    Production,    ///< Lane 2: ExecutionMode::Production.
};

/// The execution mode a lane lowers its code for.
/// @param lane The lane.
/// @return Its mode.
[[nodiscard]] constexpr runtime::ExecutionMode modeOf(Lane lane) noexcept
{
    return lane == Lane::Deterministic ? runtime::ExecutionMode::Deterministic
                                       : runtime::ExecutionMode::Production;
}

/// One of the modules a run links in one store, by its bytes. A run of one module is a run of one of these;
/// of several, each is instantiated after the ones before it and may import what they export.
struct LinkedModule
{
    /// The module name the later ones import its exports by, and what its exports' names start with in the
    /// observations; empty for a module that runs alone.
    std::string_view name;
    std::span<std::byte const> bytes; ///< Its bytes.
};

/// A LinkedModule, loaded (loadForComparison()).
struct LoadedModule
{
    std::string_view name;                                   ///< LinkedModule::name.
    std::shared_ptr<validate::ValidatedModule const> module; ///< The validated module; not null.
};

/// Why an engine that lowers code did not lower a module.
enum class LoweringRefusal : uint8_t
{
    /// It refused the module: a divergence of the field "lowering" (a frame, a budget, a limit).
    Refused,
    /// It refused a feature its engine defers to a later plan (the compiler's CompilerSupport::Deferred
    /// rows): nothing to compare it on, so the module is Inconclusive for it.
    DeferredFeature,
};

/// The code a participant runs a module with: null for an engine that runs the validated module itself (the
/// reference); or why it did not lower the module.
using LoweredCode = std::expected<std::shared_ptr<runtime::ModuleCode const>, LoweringRefusal>;

/// The collector a participant's stores collect with (runtime::StoreServices::collector).
enum class ParticipantCollector : uint8_t
{
    Copying, ///< The default: the Cheney copying collector (D4).
    /// makeBudgetedStressCollector(): a collection at every safepoint, moving every object, which neither
    /// charges steps nor resets the trigger (D5), so that a participant under it observes what it does
    /// without it, but for the collector-dependent fields (CollectorDependence); until the stress
    /// collections spent the store's budget of collection work (WorkBudget.hpp's stressCollectionBudget()).
    Stress,
};

/// The last ParticipantCollector enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastParticipantCollector = ParticipantCollector::Stress;

/// What the stress lane's stores collect with (ParticipantCollector::Stress): a stress collector over a
/// poisoning copying collector whose stress collections stop once they spent stressCollectionBudget() of
/// this build (WorkBudget.hpp), so that a stress input's work is bounded as its steps are: a collection at
/// every one of thousands of safepoints over tens of thousands of roots took P20a's campaign past the fuzz
/// timeout. Defined in WorkBudget.cpp.
/// @return A new one.
[[nodiscard]] std::unique_ptr<garbagecollection::ICollector> makeBudgetedStressCollector();

/// One collector: its name, as a participant's name gets it appended, and what builds it.
struct ParticipantCollectorRow
{
    ParticipantCollector collector;                              ///< The collector, at its index.
    std::string_view name;                                       ///< Its name.
    std::unique_ptr<garbagecollection::ICollector> (*factory)(); ///< What builds it.
};

/// Every collector, at its enumerator's index.
inline constexpr auto ParticipantCollectors = std::to_array<ParticipantCollectorRow>({
    { .collector = ParticipantCollector::Copying,
      .name = "copying",
      .factory =
          garbagecollection::CollectorTable[std::to_underlying(garbagecollection::CollectorKind::Copying)]
              .factory },
    { .collector = ParticipantCollector::Stress, .name = "stress", .factory = makeBudgetedStressCollector },
});

static_assert(ParticipantCollectors.size() == std::to_underlying(LastParticipantCollector) + 1
                  && ParticipantCollectors[1].collector == ParticipantCollector::Stress,
              "ParticipantCollectors has one row per ParticipantCollector, at its enumerator's index");

/// How a participant's observations name the exceptions of its store's arena.
enum class ExceptionNaming : uint8_t
{
    /// By their store addresses (runtime::ExnAddr): what every lane of one collector compares, as each
    /// engine fills and sweeps the arena alike.
    Stored,
    /// By their position among the live exceptions ordered by tag and payload, from 1, an exception that is
    /// not live after them: what the stress lane compares, as a collection at every safepoint frees and
    /// reuses the arena's slots at other times (D8).
    ByContent,
};

/// One engine under comparison: how to make its executor, the code it runs for a module, and what its stores
/// and threads need.
struct Participant
{
    /// Its name in a Divergence: "reference", "interpreter.switch", "compiled.production".
    std::string_view name;
    /// Makes a fresh executor for a store of the limits, one per store, on the thread that runs the store.
    std::function<std::unique_ptr<runtime::ICodeExecutor>(runtime::StoreLimits const&)> makeExecutor;
    /// Makes one whose guest's state is traced before every instruction (Observation::states), in place of
    /// makeExecutor: the reference interpreter's tells the observer, and debug code's its store's debug hook.
    /// None for a participant without a trace.
    std::function<std::unique_ptr<runtime::ICodeExecutor>(runtime::StoreLimits const&,
                                                          reference::IInstructionObserver&)>
        makeTracedExecutor {};
    /// The code its executor runs @p module with, lowered for the mode.
    std::function<LoweredCode(std::shared_ptr<validate::ValidatedModule const>, runtime::ExecutionMode)>
        lowerModule;
    /// How the harness calls an export of its instances: the checked entry, or another way that must agree
    /// with it (invokeTyped()).
    std::function<runtime::InvocationResult(runtime::Store&,
                                            runtime::ICodeExecutor&,
                                            runtime::FuncAddr,
                                            std::span<runtime::Value const>,
                                            std::span<runtime::Value>)>
        invoke = &runtime::invokeChecked;
    /// Whether its stores keep dispatch rows: Kept for an executor whose code calls through them.
    runtime::DispatchRows dispatchRows = runtime::DispatchRows::Omitted;
    /// The stack of the thread its every run takes place on (runtime::testing::runOnSmallStack()), so that
    /// its native stack limit lies where its executor needs it; none for the calling thread.
    std::optional<std::size_t> threadStackBytes {};
    /// The layout its code relies on for guard pages (spec §7): its stores reserve their memories with it
    /// (runtime::ReservedMemoryAllocator, StoreServices::guardPageLayout); none for a participant that checks
    /// every access explicitly, whose memories are on the heap.
    std::optional<runtime::MemoryLayout> guardPageLayout {};
    /// The participant it is also compared with exactly (NanRule::Exact) in every lane, which every runner it
    /// takes part in must hold too (checked): one running the same code generator on the same CPU, whose NaNs
    /// are its own bit for bit (the compiled engine checking explicitly, for one on guard pages); none
    /// otherwise.
    std::optional<std::string_view> exactPeer {};
    /// The choice each relaxed SIMD operator computes in the code it runs (numerics/RelaxedResults.hpp, P5b
    /// Decision D14): the text's deterministic profile for the interpreters and Deterministic code, its
    /// target's production choices for compiled Production code (compiledRelaxedPolicyOf()), and the one it
    /// is given for the reference. A runner compares it with a first participant at the same choices.
    numerics::RelaxedChoicePolicy relaxed = numerics::RelaxedChoicePolicy::deterministic();
    /// The same engine computing the choices it is given: what a runner whose first participant this is
    /// compares a participant of other choices with (DifferentialRunner); none for an engine that computes
    /// only its own.
    Participant (*atRelaxedChoices)(numerics::RelaxedChoicePolicy const& relaxed) = nullptr;
    /// The collector its stores collect with: the copying collector, unless a stress lane runs it under the
    /// stress collector (underStressCollector()).
    ParticipantCollector collector = ParticipantCollector::Copying;
    /// How its observations name exceptions: ByContent on the stress lane (underStressCollector()).
    ExceptionNaming exceptionNaming = ExceptionNaming::Stored;
};

/// The limits every participant's store gets, pinned so that a run is the same on every host and every
/// engine: small enough that a generated module reaches each of them (the hard edges), large enough that
/// most calls end on their own.
inline constexpr auto FuzzLimits = runtime::StoreLimits {
    .maxCallDepth = 1'000,
    .maxStackValues = uint64_t { 1 } << 20,
    .maxNestedInvocations = 8,
    .maxMemoryBytes = uint64_t { 64 } << 20,
    .maxTableElements = uint64_t { 1 } << 20,
    .maxMemories = 16,
    .maxTables = 16,
    .maxInstances = 4,
    .maxExceptions = 64,
    .maxExceptionValues = 4'096,
    .maxTypes = 100'000,
    .maxTags = 1'000,
    .maxSteps = 100'000,
    // A run's modules define a few hundred functions at most: 1.5 MiB of dispatch rows reserved per compiled
    // store rather than the default's 96 MiB, which a fuzzer's many stores would take from its address space.
    .maxFunctionInstances = 65'536,
    // 256 KiB live at the most, as both semispaces are charged (D4): below the trigger's 1 MiB, so that a
    // collection runs whenever the active half fills, every 4'096 steps of allocation at the most (D5), which
    // a generated module's calls reach (ModuleGenerator.forcesCollections); and what its allocation loops
    // keep fills it now and then (AllocationLimitExceeded at the same allocation on every engine, D6).
    .maxGcHeapBytes = uint64_t { 512 } << 10,
};

/// What comparing the participants' observations of a module concluded, the least severe first: a run's
/// verdict is the most severe of its participants'.
enum class Verdict : uint8_t
{
    Agree,      ///< Every participant observed what the first one did, exactly.
    NanPayload, ///< They differ, solely in NaN-valued float results and globals, which the lane tolerates.
    /// They agree up to the first call that differs, at which the first participant, which roots the whole
    /// abstract stack, stopped on a limit its roots decide (RootDecidedTraps) where the other, rooting live
    /// references alone, did not: lane 2's tolerated divergence (P20 D6), after which nothing was compared
    /// (RootRule).
    FewerRootsSucceeded,
    /// A participant refused a feature its engine defers (LoweringRefusal::DeferredFeature), or the module
    /// was not compared at all (DifferentialRunner::run() of a module observe() refuses).
    Inconclusive,
    Finding, ///< They differ otherwise: a bug, reported as a Divergence.
};

/// How a call ended: its results, or how it ended abruptly (a refused call too: the arguments do not fit).
using CallOutcome = std::variant<std::vector<runtime::Value>, runtime::Abrupt>;

/// The exception a call threw out of the guest: its tag and its payload, which its address alone does not
/// show.
struct ThrownException
{
    runtime::TagAddr tag = 0;            ///< Its tag's store address.
    std::vector<runtime::Value> payload; ///< Its payload.
    /// Whether both are the same exception.
    [[nodiscard]] bool operator==(ThrownException const&) const = default;
};

/// An exception the store holds after a call: its address, its tag and its payload.
struct LiveException
{
    runtime::ExnAddr address = 0;        ///< Its store address.
    runtime::TagAddr tag = 0;            ///< Its tag's store address.
    std::vector<runtime::Value> payload; ///< Its payload.
    /// Whether both are the same exception.
    [[nodiscard]] bool operator==(LiveException const&) const = default;
};

/// Whether a passive segment can still be read.
enum class SegmentState : uint8_t
{
    Live,    ///< Not dropped: memory.init and table.init read it.
    Dropped, ///< Dropped by data.drop or elem.drop, or an active segment after instantiation.
};

/// The state of an instance's segments: what data.drop and elem.drop change.
struct SegmentStates
{
    std::vector<SegmentState> data;     ///< Each data segment, by segment index.
    std::vector<SegmentState> elements; ///< Each element segment, by segment index.
    /// Whether both are in the same state.
    [[nodiscard]] bool operator==(SegmentStates const&) const = default;
};

/// The states a guest came through, as a trace digests them.
struct TracedStates
{
    uint64_t count = 0;  ///< How many.
    uint64_t digest = 0; ///< Their digest (spectest::StateTrace::total()).

    /// Equal when both are.
    [[nodiscard]] bool operator==(TracedStates const&) const = default;
};

/// What one participant did in one export call, or in the instantiation: everything compared, each field
/// exactly (Comparison.hpp's ObservationFields, one row per field).
struct Observation
{
    /// The export called; "(instantiation)" for the instantiation's own observation.
    std::string exportName;
    /// Its results, or how it ended. The instantiation's: no values, or how its start function ended.
    CallOutcome outcome = std::vector<runtime::Value> {};
    /// The steps the invocation used (Store::used(Limit::Steps)).
    uint64_t steps = 0;
    /// The polls of each site during the call, by PollSite; all zero in an unobserved run.
    std::array<uint64_t, std::to_underlying(runtime::LastPollSite) + 1> polls {};
    /// The bytes the GC heap holds after the call (garbagecollection::Heap::usedBytes()): its live objects
    /// and the garbage since the last collection, the same on every engine in deterministic mode (D6), and
    /// not compared between collectors (CollectorDependence).
    uint64_t gcLiveBytes = 0;
    /// The collections the call completed (Store::completedCollections()): a small one polls nowhere.
    uint64_t collections = 0;
    /// Every struct and array the results, the globals and the tables refer to after the call, in that
    /// order, each object once (observeReference()). Each such Ref in the outcome, the globals, the tables
    /// and the exceptions holds its object's position here, from 1, in place of its heap offset, which
    /// differs between collectors and is never observable (Global Constraints, Determinism).
    std::vector<ObservedReference> references;
    /// A digest of each memory (memoryDigest()), by memory index: its bytes and size. This, the globals, the
    /// tables and the segments are every instance's, one instance's after another's in the order the modules
    /// were instantiated: what a call into one instance does to another is compared after that call.
    std::vector<uint64_t> memoryHashes;
    /// Each global, by global index.
    std::vector<runtime::Value> globals;
    /// Each table, by table index: every element.
    std::vector<std::vector<runtime::Ref>> tables;
    /// The first refused memory.grow and table.grow of the call, and why.
    runtime::GrowthRecord growth;
    /// The exceptions the store holds after the call, by ascending address.
    std::vector<LiveException> exceptions;
    /// The data and element segments: which a call dropped.
    SegmentStates segments;
    /// The stack values still charged after the call: zero, unless a frame leaked its charge.
    uint64_t chargedStackValues = 0;
    /// How many slots of the store's tables, every table's, hold a row other than their word's
    /// (runtime::Store::slotOf()): zero, unless a writer left a slot whose row a call would jump through
    /// stale.
    uint64_t staleSlots = 0;
    /// The calls of the recording host's functions during the call, in order (RecordingHost).
    std::vector<std::string> hostTrace;
    /// The exception the call threw, when it threw one.
    std::optional<ThrownException> thrown;
    /// The guest's states before every instruction so far (spectest::StateTrace); none of a participant
    /// without a trace.
    std::optional<TracedStates> states;
};

/// Everything one participant did with the modules of a run, in one lane and one observation mode.
struct ModuleObservation
{
    /// Whether every module instantiated, and if not, why: the error as text (describe()), empty on success.
    std::string instantiation;
    /// What instantiating the first module did: the start function, the data and element copies, the imports.
    Observation instantiated;
    /// What instantiating each later module did, in their order, then each export call, in the order the
    /// modules export their functions.
    std::vector<Observation> calls;
};

/// Where a participant observed otherwise than the first one.
struct Divergence
{
    std::string participant; ///< The participant that diverged, and its observation mode.
    std::string
        field; ///< The field that differs: a row of ObservationFields, or "instantiation", "lowering".
    std::string expected; ///< The first participant's value, and the call it was observed in.
    std::string actual;   ///< The diverging participant's.
};

/// Which call an observer interrupts: derived from the argument seed by a fuzzer.
///
/// The interrupt is level-triggered and never lowered (runtime::Interrupter), so the interrupted call is one
/// more call after every complete one: those keep their polls, and the interrupted one is the last the store
/// runs.
struct InterruptionPlan
{
    /// The poll of the interrupted call, counted from 1, at which the store's interrupt is raised; none (no
    /// interrupted call) by default. A collection's polls (PollSite::Collection) are not counted: how many a
    /// call takes depends on the collector.
    std::optional<uint64_t> interruptAtPoll;
    /// Which exported function the interrupted call calls: this, modulo the function exports, in export
    /// order.
    uint64_t exportPick = 0;
};

/// What a participant's runner does about how a run ended before it reports it: Wasmtime's errors
/// (OracleErrorRows, ThreadsRunnerErrorRows) and an engine's threads run (RunFailureRows) alike.
enum class OracleRecovery : uint8_t
{
    Report, ///< Nothing: the ending is the run's answer.
    Rerun,  ///< Runs it once more, with OracleRerunDeadlineScale times its limit, and answers with what that
            ///< run makes of it: for an ending that may be the machine's rather than the participant's.
};

/// How many times the first run's limit (Wasmtime's deadline and grace, an engine's CPU-time budget) a rerun
/// is given.
inline constexpr auto OracleRerunDeadlineScale = 4;

} // namespace isoline::differential
