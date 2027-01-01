// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "Arguments.hpp"
#include "Comparison.hpp"
#include "Observation.hpp"
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/machine/Target.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/execution/FaultHandler.hpp>
#include <isoline/interpreter/Dispatch.hpp>
#include <isoline/meta/EnumRows.hpp>
#include <isoline/numerics/RelaxedResults.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/validate/ValidatedModule.hpp>
#include <isoline/validate/ValidationError.hpp>

namespace isoline::differential
{

/// The reference interpreter as a participant: it runs the validated module itself.
/// @param relaxed The choice each relaxed SIMD operator computes (numerics/RelaxedResults.hpp): lane 2's, the
///                choices of the production lowering compared; the text's deterministic profile, which
///                numerics' kernels and so the interpreter compute, unless given.
/// @return The participant, named "reference" at the deterministic profile and "reference.relaxed" at
///         other choices, which computes any choices it is given (Participant::atRelaxedChoices).
[[nodiscard]] Participant referenceParticipant(
    numerics::RelaxedChoicePolicy const& relaxed = numerics::RelaxedChoicePolicy::deterministic());

/// The interpreter under @p dispatch as a participant: its code lowered once per module and lane,
/// within the default compile budget (LoweringBudget). Precondition: @p dispatch is available.
/// @param dispatch The dispatch.
/// @return The participant, named "interpreter.<dispatch>".
[[nodiscard]] Participant interpreterParticipant(interpreter::Dispatch dispatch);

/// The reference interpreter and the interpreter's debug code under every available dispatch, each traced
/// (Participant::makeTracedExecutor): what holds the values a debugger shows to the reference's on a module,
/// in both lanes alike. Their observations agree with referenceParticipant()'s and
/// interpreterParticipant()'s, and may run beside them. A runner with one of them observes no module with
/// atomics, on any participant: debug code has no Atomic poll (runtime::PollEmission::ObserverOnly).
/// @param lane The lane.
/// @return The participants, named "reference.traced" and "interpreter.debug.<dispatch>".
[[nodiscard]] std::vector<Participant> debugCodeParticipants(Lane lane);

/// The compiled engine in @p mode as a participant: each module compiled once per lane for this host's
/// target with @p features (within LoweringBudget, Spectre guard on), and run on a thread of
/// CompiledThreadStackBytes whose executor is granted CompiledNativeStackBytes, so that the static limits of
/// a store of FuzzLimits always fire first. A compile refused for a deferred feature is
/// LoweringRefusal::DeferredFeature, any other refusal LoweringRefusal::Refused. Its code is compiled for
/// @p mode, whatever the lane: a runner names its lane's mode. Precondition (checked): the host runs compiled
/// code (hasCompiledEngine()), and @p features are its CPU's.
/// @param mode The mode its code is compiled for and its executor runs.
/// @param features The CPU features its code may use.
/// @return The participant, named "compiled.deterministic" or "compiled.production".
[[nodiscard]] Participant compiledParticipant(runtime::ExecutionMode mode,
                                              compiler::machine::CpuFeatures features);

/// compiledParticipant() for a target the caller made, under its own name: what a test whose target selects
/// by a table of its own (a row planted wrong) compares. Precondition (checked): the host runs compiled code,
/// and
/// @p target generates code for it.
/// @param mode The mode its code is compiled for and its executor runs.
/// @param target The code generator.
/// @param name Its name in a Divergence: a string that outlives the participant.
/// @return The participant.
[[nodiscard]] Participant compiledParticipant(runtime::ExecutionMode mode,
                                              std::shared_ptr<compiler::machine::ITarget const> target,
                                              std::string_view name);

/// compiledParticipant() whose exports the harness calls by their typed entries (invokeTyped()), which must
/// do what the checked path does. Precondition (checked): as compiledParticipant()'s.
/// @param mode The mode its code is compiled for and its executor runs.
/// @param features The CPU features its code may use.
/// @param typedCalls Counts the calls that went through a typed entry: not null (checked).
/// @return The participant, named "compiled.deterministic.typed" or "compiled.production.typed".
[[nodiscard]] Participant typedParticipant(runtime::ExecutionMode mode,
                                           compiler::machine::CpuFeatures features,
                                           std::shared_ptr<std::atomic<uint64_t>> typedCalls);

/// The process's fault handler on the system's interception (spec §7), while any guard-page participant
/// holds it: installed by the first caller, shared by every later one, and uninstalled with the last holder,
/// so that a run holds one and the next case installs afresh. Precondition (checked): no handler of another
/// owner is installed in the process.
/// @return The handler.
[[nodiscard]] std::shared_ptr<execution::FaultHandler> harnessFaultHandler();

/// The layout of published row @p layout for the harness's stores: of FuzzLimits' memory cap and the system's
/// page size (runtime::layoutOf()).
/// @param layout The published row.
/// @return The layout.
[[nodiscard]] runtime::MemoryLayout harnessLayoutOf(runtime::LayoutRow layout);

/// compiledParticipant() on guard pages (spec §7): its code compiled for @p mode as BoundsMode::GuardPages
/// relying on the harness's layout of @p layout (harnessLayoutOf()), registered with harnessFaultHandler(),
/// which the participant holds; its executor serves stores of that layout, whose memories are reserved with
/// it (Participant::guardPageLayout). An access the layout covers is checked by its fault, every other one
/// explicitly, and each traps as the reference's explicit check does. Its stores may hold no more than
/// FuzzLimits' memory cap (checked). Precondition (checked): the host runs compiled code, and @p features are
/// its CPU's.
/// @param mode The mode its code is compiled for and its executor runs.
/// @param features The CPU features its code may use.
/// @param layout The published layout its code relies on.
/// @return The participant, named "compiled.<mode>.guard.<layout>", whose exact peer is compiledParticipant()
/// in @p mode: it shares the code generator and the CPU, so where both run, they agree bit for bit.
[[nodiscard]] Participant compiledGuardParticipant(runtime::ExecutionMode mode,
                                                   compiler::machine::CpuFeatures features,
                                                   runtime::LayoutRow layout);

/// compiledGuardParticipant() for a target the caller made, under its own name: what a test whose target
/// selects by a table of its own compares. Precondition (checked): the host runs compiled code, and @p target
/// generates code for it.
/// @param mode The mode its code is compiled for and its executor runs.
/// @param target The code generator.
/// @param layout The published layout its code relies on.
/// @param name Its name in a Divergence: a string that outlives the participant.
/// @return The participant.
[[nodiscard]] Participant compiledGuardParticipant(runtime::ExecutionMode mode,
                                                   std::shared_ptr<compiler::machine::ITarget const> target,
                                                   runtime::LayoutRow layout,
                                                   std::string_view name);

/// @p participant, counting into @p converted the faults harnessFaultHandler() turns into traps while it runs
/// a call (execution::testing::FaultHandlerAccess::convertedFaults(), read around each outermost invoke):
/// what shows that a guard-page participant's traps came from its faults. Precondition: no other thread
/// runs guard-page code meanwhile.
/// @param participant The participant.
/// @param converted Where the count goes.
/// @return The participant, its executors counting.
[[nodiscard]] Participant countingConvertedFaults(Participant participant,
                                                  std::shared_ptr<std::atomic<uint64_t>> converted);

/// How a compiled participant reports a compile error: DeferredFeature for UnsupportedFeature naming a
/// feature checkModule() refuses for @p target (compiler::refusesModules(Feature, Architecture): Deferred or
/// Intermediate, or Staged for the other target alone, #175), Refused for every other error, an
/// UnsupportedFeature of a feature the table says @p target compiles among them (the compiler's bug).
/// @param error The error.
/// @param target The architecture the module was compiled for.
/// @return The refusal.
[[nodiscard]] LoweringRefusal refusalOf(compiler::CompileError const& error,
                                        compiler::machine::Architecture target) noexcept;

/// The choice each relaxed SIMD operator computes in the compiled engine's Production code on this host (P5b
/// Decision D14): arm64's production rows' (compiler/arm64/RelaxedChoices.hpp), or x86-64's at the host's
/// CPU features (compiler/x86_64/RelaxedChoices.hpp), what lane 2 runs the reference at against compiled
/// code; the text's deterministic profile on a host that runs no compiled code, and what the interpreters
/// compute in both modes.
/// @return The policy.
[[nodiscard]] numerics::RelaxedChoicePolicy compiledRelaxedPolicy() noexcept;

/// The choice each relaxed SIMD operator computes in the code the compiled engine generates for @p target in
/// @p mode (P5b Decision D14): the text's deterministic profile in Deterministic code; in Production code
/// arm64's production rows' (compiler/arm64/RelaxedChoices.hpp), or x86-64's at the target's CPU features
/// (compiler/x86_64/RelaxedChoices.hpp). A compiled participant's Participant::relaxed.
/// @param target The target the code is generated for.
/// @param mode The mode it is compiled for.
/// @return The policy.
[[nodiscard]] numerics::RelaxedChoicePolicy compiledRelaxedPolicyOf(
    compiler::machine::TargetDescription const& target, runtime::ExecutionMode mode) noexcept;

/// Whether this host runs compiled code: whether everyEngine() has a compiled participant.
/// @return Whether a compiled backend runs on it (execution::hostFrameRule()).
[[nodiscard]] bool hasCompiledEngine() noexcept;

/// The native stack a compiled participant's executor is granted: execution::requiredNativeStack() of
/// FuzzLimits, so that its stores' static limits fire before the native one in both modes.
[[nodiscard]] uint64_t compiledNativeStackBytes() noexcept;

/// The stack of the thread a compiled participant runs on: its grant and 1 MiB, for the harness's own frames
/// above the entry.
[[nodiscard]] std::size_t compiledThreadStackBytes() noexcept;

/// The stress lane (`--stress-collector`, P20 Task 14) of @p participants: the first one as it is, the
/// expected side, then every one of them, the first included, under the stress collector
/// (ParticipantCollector::Stress), named `<name>.stress`. Results, traps and steps must equal (D5); the
/// collector-dependent fields (gcLiveBytes, collections) are not compared across collectors.
/// @param participants The engines; the first one is the expected side.
/// @return The lane's participants.
[[nodiscard]] std::vector<Participant> underStressCollector(std::span<Participant const> participants);

/// Every engine of this build for @p lane: the reference first, then the interpreter under each
/// available dispatch, then, on a host that runs compiled code, the compiled engine in the lane's mode with
/// the host CPU's features.
/// @param lane The lane.
/// @return The participants.
[[nodiscard]] std::vector<Participant> everyEngine(Lane lane);

/// everyEngine(), and on a host that runs compiled code the compiled engine on guard pages in the lane's mode
/// on each published layout (compiledGuardParticipant(), runtime::MemoryLayoutTable's order), after the
/// explicit one: guard-page code compared with the interpreters and with explicit checks. Precondition: the
/// build runs guard-page mode (not under ThreadSanitizer), and Isoline's handler may install over every other
/// (AddressSanitizer's with allow_user_segv_handler=1, libFuzzer's with -handle_segv=0 -handle_bus=0).
/// @param lane The lane.
/// @return The participants.
[[nodiscard]] std::vector<Participant> everyEngineWithGuardPages(Lane lane);

/// Which engines a run compares.
enum class EngineSet : uint8_t
{
    Explicit,       ///< Every engine of the build (everyEngine()): every access checked explicitly.
    WithGuardPages, ///< And the compiled engine on guard pages (everyEngineWithGuardPages()).
};

/// The last EngineSet enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastEngineSet = EngineSet::WithGuardPages;

/// One engine set: its name, as the tools take it, and its participants.
struct EngineSetRow
{
    EngineSet set = EngineSet::Explicit; ///< The set.
    std::string_view name; ///< Its name, as isoline-fuzz-module and isoline-differential-replay take it.
    std::vector<Participant> (*participants)(Lane) = nullptr; ///< Its participants in a lane.
};

/// Every EngineSet, at its enumerator's index.
inline constexpr auto EngineSets = std::to_array<EngineSetRow>({
    { .set = EngineSet::Explicit, .name = "explicit", .participants = &everyEngine },
    { .set = EngineSet::WithGuardPages, .name = "guard-pages", .participants = &everyEngineWithGuardPages },
});

static_assert(meta::firstMisplacedRow<LastEngineSet>(EngineSets, &EngineSetRow::set) == meta::NoMisplacedRow,
              "EngineSets has one row per enumerator, at its index");

/// The engine set named @p name.
/// @param name A row's name.
/// @return Its set; none when no row has the name.
[[nodiscard]] std::optional<EngineSet> engineSetNamed(std::string_view name) noexcept;

/// The compile budget an interpreter participant lowers within: api::LoadLimits::maxCompileBytes' default.
inline constexpr auto LoweringBudget = uint64_t { 256 } << 20;

/// Whether the harness compares a module, and why not.
enum class Applicability : uint8_t
{
    Compared,          ///< It loads, and its imports can be bound alike in every store.
    Invalid,           ///< It does not decode or validate under the corpus's features: no engine runs it.
    UnsupportedImport, ///< An import names a concrete heap or a non-nullable reference, or an export that an
                       ///< earlier module of the run does not have (checkImports()).
};

/// The proposals whose bodies the harness refuses to compare: validate::UnrunnableProposals but GC, which
/// the reference runs (P20 Task 12).
inline constexpr auto ComparedUnrunnableProposals =
    validate::UnrunnableProposals.without(Feature::GarbageCollection);

/// Whether @p module is compared, and loads it.
/// @param module The module's bytes.
/// @param earlier The modules of its run instantiated before it, which it may import from; none for a module
///                that runs alone.
/// @return The validated module, or why it is not compared.
[[nodiscard]] std::expected<std::shared_ptr<validate::ValidatedModule const>, Applicability>
loadForComparison(std::span<std::byte const> module, std::span<LoadedModule const> earlier = {});

/// Whether every one of @p modules is compared, and loads them: loadForComparison() of each after the ones
/// before it.
/// @param modules The run's modules, in the order they are instantiated.
/// @return The loaded modules, or why the first that is not compared is not.
[[nodiscard]] std::expected<std::vector<LoadedModule>, Applicability> loadForComparison(
    std::span<LinkedModule const> modules);

/// The step budget of a generated module that throws (a throw or a throw_ref in a body), in place of
/// FuzzLimits.maxSteps: every throw on a full exception arena collects it, and a collection charges no step
/// (PollSite::Collection), so a throw-dense module's steps buy far more work than any other's (the fuzz
/// smoke's timeouts, tests/fuzz/regressions/differential/timeout-sweep-per-throw-*.bin).
inline constexpr auto ThrowingModuleSteps = uint64_t { 10'000 };

/// The instructions one call of a generated module may run on one participant, at the most: a step is a
/// poll, and between two polls a body runs straight at most once through, so a module whose longest body has
/// n instructions runs FuzzInstructionBudget / n steps at the most (fuzzLimitsFor()). Without it a body of
/// 100 straight-line instructions ending in a tail call to itself bought FuzzLimits' 100'000 steps 10⁷
/// instructions a participant, 10.9 s under ASan across a lane's participants (the fuzz smoke's timeout,
/// tests/fuzz/regressions/differential/timeout-long-body-tail-call.bin); a body of 20 or fewer keeps every
/// step.
inline constexpr auto FuzzInstructionBudget = uint64_t { 2'000'000 };

/// The limits a generated module runs with: FuzzLimits, with ThrowingModuleSteps where it throws, and at most
/// FuzzInstructionBudget over its longest body's instructions steps.
/// @param module The module's bytes; one the harness does not compare gets FuzzLimits.
/// @return The limits of every participant's store.
[[nodiscard]] runtime::StoreLimits fuzzLimitsFor(std::span<std::byte const> module);

/// fuzzLimitsFor() of a module loadForComparison() already loaded, so that it is not decoded again.
/// @param module The loaded module.
/// @return The limits of every participant's store.
[[nodiscard]] runtime::StoreLimits fuzzLimitsFor(validate::ValidatedModule const& module);

/// How a run is watched: with a poll observer (which counts the polls, and interrupts as planned), or
/// without, through the executors' unobserved fast paths. The steps of both are compared.
enum class ObservationMode : uint8_t
{
    Unobserved,
    Observed,
};

/// Which runs install the poll observer: the observed mode, the only one whose polls are counted (and the
/// only one an InterruptionPlan interrupts), forces every poll down the slow path, so a fuzzer observes a
/// seed-derived fraction of its runs and leaves the executors' fast paths to the rest. Every run is
/// unobserved too. The choice is per run, not per call: a store's poll observer is fixed at its construction
/// (runtime::StoreServices), and a call observed apart from its run's other calls would need a store of its
/// own, which would lose the state the calls before it left.
struct ObserverPlan
{
    /// One run in this many is observed, by its argument seed (isObserved()); 1 observes every run, 0 none.
    uint32_t observedOneIn = 8;
};

/// The plan that observes every run: what the corpus replay and the tests compare by.
inline constexpr auto EveryRunObserved = ObserverPlan { .observedOneIn = 1 };

/// Whether @p plan observes the run of @p argumentSeed.
/// @param plan The plan.
/// @param argumentSeed The run's argument seed.
/// @return Whether it does.
[[nodiscard]] bool isObserved(ObserverPlan plan, std::span<std::byte const> argumentSeed) noexcept;

/// What one participant observed of a module in one observation mode.
struct ParticipantObservation
{
    std::string_view participant;                       ///< The participant's name.
    ObservationMode mode = ObservationMode::Unobserved; ///< How it was watched.
    /// The collector its stores collected with: the collector-dependent fields are compared only between
    /// participants of the same one.
    ParticipantCollector collector = ParticipantCollector::Copying;
    /// What it did, or why it did not lower the module, when it lowers code.
    std::expected<ModuleObservation, LoweringRefusal> observation;
};

/// The verdict of a run, a Finding for its Divergence.
/// @param outcome What run() or compare() returned.
/// @return Its verdict.
[[nodiscard]] Verdict verdictOf(std::expected<Verdict, Divergence> const& outcome) noexcept;

/// The relaxed SIMD choices a DifferentialRunner of @p participants adds its first participant at: each that
/// another one computes and the first does not, once. The one rule of what is added: the runner adds by it,
/// and laneLimitsFor() counts by it.
/// @param participants The participants the runner is given, the expected one first.
/// @return The choices, one per participant added, in the order they are added.
[[nodiscard]] std::vector<numerics::RelaxedChoicePolicy> addedReferenceChoices(
    std::span<Participant const> participants);

/// Runs a module on every participant and compares what each observed with the first participant's, field
/// by field (Comparison.hpp's ObservationFields), by the lane's rule for the module (LaneRules). A
/// participant whose relaxed SIMD choices (Participant::relaxed) are not the first one's is compared with the
/// first one at its choices instead (Participant::atRelaxedChoices), which the runner adds as a participant
/// of its own, once per such choices (addedReferenceChoices()): in lane 2 the reference at the production
/// choices of compiled code, beside the reference at the profile the interpreters compute.
///
/// Each participant gets a fresh store of the limits, the same RecordingHost imports, and, in the observed
/// mode, a poll observer that counts the polls of each call and interrupts the store as planned. The module
/// is instantiated once per participant and mode, then each exported function is called, in export order,
/// CallRounds times over, with arguments derived from the seed (argumentsFor()); after the instantiation and
/// after each call, everything an Observation holds is read. The unobserved runs are compared with the first
/// participant's unobserved run, the observed ones, on the runs its ObserverPlan observes, with its observed
/// run. A participant that refused a deferred feature makes the run Inconclusive, as does, under
/// NanValuesTolerated, a difference in a call after which the memories differ solely in NaN words (what it
/// read of them is the CPU's); any other difference the rule does not tolerate is a Finding.
///
/// A run may link several modules (LinkedModule) in each store, a provider before the consumer that imports
/// what it exports: they are instantiated in their order, then every one's exports are called and every
/// one's state is read after each call, so that what a call into another instance does, and what it leaves
/// of its caller's, is compared. A module that runs alone is a run of one.
class DifferentialRunner
{
  public:
    /// The rounds of calls: every export is called this many times, with fresh arguments each.
    static constexpr auto CallRounds = uint32_t { 2 };

    /// A runner comparing @p participants in @p lane.
    /// @param participants The engines; the first one's observations are the expected ones. At least two.
    ///                     Precondition (checked): where another computes other relaxed choices than the
    ///                     first, the first computes any (Participant::atRelaxedChoices).
    /// @param lane The lane: what the participants lower their code for.
    /// @param limits The limits of every participant's store (FuzzLimits for generated modules).
    /// @param interruptions Data: for each call, the poll index k at which an observer interrupts the store
    ///                      (none by default).
    /// @param observers Which runs are observed: every one unless a fuzzer samples them.
    /// @param floats Whether a call's float arguments may be NaNs: any, unless the module's floats are not
    ///               canonicalized and the lane tolerates their NaNs (a spec binary in lane 2).
    DifferentialRunner(std::vector<Participant> participants,
                       Lane lane,
                       runtime::StoreLimits limits,
                       InterruptionPlan interruptions,
                       ObserverPlan observers = EveryRunObserved,
                       ArgumentFloats floats = ArgumentFloats::Any);

    /// The limits every participant's store gets.
    [[nodiscard]] runtime::StoreLimits const& limits() const noexcept { return _limits; }

    /// Runs @p module, whose floats carry @p nans, on every participant and compares.
    /// @param module The module's bytes. One the harness does not compare (loadForComparison()) is
    ///               Inconclusive: nothing was compared, so nothing agreed.
    /// @param argumentSeed What the calls' arguments are derived from.
    /// @param nans What the module's floats may carry, which picks the lane's rule (ruleOf()): any NaN unless
    ///             the caller generated it canonicalized.
    /// @return The verdict (never Finding), or the first divergence.
    [[nodiscard]] std::expected<Verdict, Divergence> run(std::span<std::byte const> module,
                                                         std::span<std::byte const> argumentSeed,
                                                         ModuleNans nans = ModuleNans::Arbitrary) const;

    /// What every participant observed of @p module, in each mode: what run() compares, for printing.
    /// @param module The module's bytes.
    /// @param argumentSeed What the calls' arguments are derived from.
    /// @return Each participant's observation in each mode (unobserved first), or why the module is not
    ///         compared.
    [[nodiscard]] std::expected<std::vector<ParticipantObservation>, Applicability> observe(
        std::span<std::byte const> module, std::span<std::byte const> argumentSeed) const;

    /// observe(), taking the first participant's observations from @p first instead of observing it again:
    /// what another lane's runner observed of the same module and seed. Precondition: the first participant
    /// is the same engine in both runners, and one whose code does not depend on the lane (the reference,
    /// which runs the validated module itself), so that its observations are the same in every lane.
    /// @param module The module's bytes.
    /// @param argumentSeed What the calls' arguments are derived from.
    /// @param first Observations of the first participant, in each mode; one missing is observed.
    /// @return As observe().
    [[nodiscard]] std::expected<std::vector<ParticipantObservation>, Applicability> observe(
        std::span<std::byte const> module,
        std::span<std::byte const> argumentSeed,
        std::span<ParticipantObservation const> first) const;

    /// observe() of a module loadForComparison() already loaded, so that it is not decoded again: what a
    /// caller that sized the limits from it (laneLimitsFor()) observes.
    /// @param module The loaded module.
    /// @param argumentSeed What the calls' arguments are derived from.
    /// @param first As the observe() that takes it; none by default.
    /// @return Each participant's observation in each mode (unobserved first).
    [[nodiscard]] std::vector<ParticipantObservation> observe(
        std::shared_ptr<validate::ValidatedModule const> const& module,
        std::span<std::byte const> argumentSeed,
        std::span<ParticipantObservation const> first = {}) const;

    /// run() of modules linked in one store.
    /// @param modules The modules, in the order they are instantiated.
    /// @param argumentSeed What the calls' arguments are derived from.
    /// @param nans What the modules' floats may carry.
    /// @return As run().
    [[nodiscard]] std::expected<Verdict, Divergence> run(std::span<LinkedModule const> modules,
                                                         std::span<std::byte const> argumentSeed,
                                                         ModuleNans nans = ModuleNans::Arbitrary) const;

    /// observe() of modules linked in one store: what every other observe() comes to.
    /// @param modules The loaded modules, in the order they are instantiated.
    /// @param argumentSeed What the calls' arguments are derived from.
    /// @param first As the observe() that takes it; none by default.
    /// @return Each participant's observation in each mode (unobserved first).
    [[nodiscard]] std::vector<ParticipantObservation> observe(
        std::span<LoadedModule const> modules,
        std::span<std::byte const> argumentSeed,
        std::span<ParticipantObservation const> first = {}) const;

    /// Compares what observe() returned of @p module: each participant's observation with the first
    /// participant's of the same mode, field by field, by the lane's rule for a module of @p nans, and that
    /// of a participant with an exact peer (Participant::exactPeer) with its peer's too, exactly. What run()
    /// does after observing. A memory divergence names the first offset that differs, from both participants
    /// run once more.
    /// @param module The module's bytes.
    /// @param argumentSeed The seed observe() was given.
    /// @param observations observe()'s observations of the module.
    /// @param nans What the module's floats may carry.
    /// @return The most severe verdict of the participants (never Finding), or the first divergence.
    [[nodiscard]] std::expected<Verdict, Divergence> compare(
        std::span<std::byte const> module,
        std::span<std::byte const> argumentSeed,
        std::span<ParticipantObservation const> observations,
        ModuleNans nans = ModuleNans::Arbitrary) const;

    /// compare() of modules linked in one store: what the other compare() comes to.
    /// @param modules The modules, in the order they are instantiated.
    /// @param argumentSeed The seed observe() was given.
    /// @param observations observe()'s observations of the modules.
    /// @param nans What the modules' floats may carry.
    /// @return As compare().
    [[nodiscard]] std::expected<Verdict, Divergence> compare(
        std::span<LinkedModule const> modules,
        std::span<std::byte const> argumentSeed,
        std::span<ParticipantObservation const> observations,
        ModuleNans nans = ModuleNans::Arbitrary) const;

  private:
    /// The modules a comparison loads once, and only for a memory divergence; none until then.
    using LoadedModules = std::optional<std::expected<std::vector<LoadedModule>, Applicability>>;

    /// @p loaded, loading @p modules into it first where it holds none.
    [[nodiscard]] static LoadedModules::value_type const& loadedModules(
        LoadedModules& loaded, std::span<LinkedModule const> modules);

    /// Compares @p actual's observation with @p expected's, of the same mode, field by field by @p rule: what
    /// compare() does per participant. A memory divergence names the first offset that differs, from both
    /// participants run once more on @p modules (loaded into @p loaded).
    /// @return The verdict, or the divergence.
    [[nodiscard]] std::expected<Verdict, Divergence> comparePair(LoadedModules& loaded,
                                                                 std::span<LinkedModule const> modules,
                                                                 std::span<std::byte const> argumentSeed,
                                                                 ParticipantObservation const& expected,
                                                                 ParticipantObservation const& actual,
                                                                 NanRule rule) const;

    std::vector<Participant> _participants;
    /// For each participant, the index of the one it is compared with: the first, or the first at its relaxed
    /// choices; its own for those two.
    std::vector<std::size_t> _expectedOf;
    Lane _lane;
    runtime::StoreLimits _limits;
    InterruptionPlan _interruptions;
    ObserverPlan _observers;
    ArgumentFloats _floats;
};

/// isoline-differential-replay's runner for @p module: @p engines in @p lane, within the limits the fuzzer
/// runs the module with (laneLimitsFor() for those participants in this build), so that a finding that
/// exhausts its step budget reproduces, every run observed.
/// @param module The module's bytes.
/// @param lane The lane.
/// @param engines The engine set.
/// @param interruptions When its runs are interrupted.
/// @return The runner.
[[nodiscard]] DifferentialRunner replayRunner(std::span<std::byte const> module,
                                              Lane lane,
                                              EngineSet engines,
                                              InterruptionPlan interruptions);

} // namespace isoline::differential
