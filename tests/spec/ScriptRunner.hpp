// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <ostream>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "ComponentWording.hpp"
#include "Oracle.hpp"
#include "Script.hpp"
#include "SpecCheck.hpp"
#include "SpecEngine.hpp"
#include "StateTrace.hpp"
#include "SteppingHandler.hpp"
#include <isoline/Features.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/component/Features.hpp>
#include <isoline/component/runtime/Scheduler.hpp>
#include <isoline/execution/FaultHandler.hpp>
#include <isoline/runtime/ModuleCode.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::spectest
{

/// The bytes of a command's module or component: a binary's strings, or the text compiled (a
/// `(component quote …)`'s strings as a component's fields, as wasm-tools reads them).
/// @param source The module or component.
/// @return The bytes, or the failure of malformed text: Stage::Decode, or Stage::MalformedCustom for a
///         malformed custom annotation, with the error's position in the script (a Text module's) or in
///         its quoted strings (a Quote module's).
[[nodiscard]] std::expected<std::vector<std::byte>, Failure> moduleBytesOf(ModuleSource const& source);

/// The result of one command.
enum class Verdict : uint8_t
{
    Passed,  ///< It held.
    Failed,  ///< It did not, or could not run.
    Skipped, ///< Its oracle skips it.
    Pending, ///< Refused for work a later P20 task does (PendingRows), and pinned like a skip.
};

/// What a script run reports of each agent it ran: the script's own, and one per Thread command.
class IAgentObserver
{
  public:
    virtual ~IAgentObserver() = default;

    /// An agent called a function of its store, or instantiated a module in it. Called on the agent's own
    /// thread.
    /// @param thread The ordinal of the Thread command the agent ran; nullopt for the script's own agent.
    /// @param store The store.
    /// @param outcome The call's results, none for an instantiation; or how it failed.
    virtual void acted(
        [[maybe_unused]] std::optional<std::size_t> thread,
        [[maybe_unused]] runtime::Store const& store,
        [[maybe_unused]] std::expected<std::span<runtime::Value const>, Failure> const& outcome)
    {
    }

    /// An agent ran its last command and joined its threads; its store is about to be destroyed.
    /// Called on the agent's own thread.
    /// @param thread The ordinal of the Thread command the agent ran; nullopt for the script's own agent.
    /// @param store The store the agent's commands ran against.
    virtual void agentFinished(std::optional<std::size_t> thread, runtime::Store const& store) = 0;
};

/// An observer that observes nothing: what a run reports to when nobody asks.
class NoAgentObserver final: public IAgentObserver
{
  public:
    void agentFinished(std::optional<std::size_t> /*thread*/, runtime::Store const& /*store*/) override {}
};

/// How long a Wait waits for its thread by default: well inside a spec test's CTest bound (120 s), and far
/// beyond what any thread of the suite needs.
inline constexpr auto DefaultWaitDeadline = std::chrono::milliseconds { 30'000 };

/// How long an interrupted thread may take to end by default: its guest code traps at its next poll, so it
/// ends within milliseconds, and DefaultWaitDeadline and this together stay well inside the CTest bound.
inline constexpr auto DefaultInterruptGrace = std::chrono::milliseconds { 5'000 };

/// How much longer, by default, an interrupted thread may take for each level of threads nested below it: its
/// own threads are interrupted only once it notices its interrupt (within milliseconds), so their graces end
/// after its own would, and this keeps each level's ending before the one above it.
inline constexpr auto DefaultNestedGraceSlack = std::chrono::milliseconds { 1'000 };

/// How a suite's assertions word a core trap that reached a component call (canonical::Trap of code
/// Core).
enum class CoreTrapText : uint8_t
{
    Isoline,  ///< As the component layer reports it: the core's spec message.
    Wasmtime, ///< As Wasmtime words it (CoreTrapWording), which the component suites assert.
};

/// Which reasons a suite's oracles may skip a command, or record a parity divergence, for.
enum class SkipPolicy : uint8_t
{
    AnyReason,   ///< Any: the core suites' importer words its own. Such a file may hold no component.
    SkipReasons, ///< Only a SkipReasons row's of its use (D12); any other reason fails the file.
};

/// How far a suite's commands run.
enum class Execution : uint8_t
{
    Run, ///< Every command, as the reference interpreter and Wasmtime run a script.
    /// Short of executing anything, as wasm-tools' `wast` checks its own tests: a module command and an
    /// assertion that a module links or instantiates assert only that it is valid (a component that
    /// imports what no runner provides is), and an action is read, never performed (`map.wast` calls a
    /// function that is `unreachable`).
    ValidateOnly,
};

/// One suite a file can come from: how `--suite` names it, and the rules its files run by.
struct SuiteRow
{
    std::string_view name;  ///< What `--suite` spells it as.
    MessageRule rule;       ///< How an assertion's expected message must occur in the actual one.
    ExpectedLocus locus;    ///< What of an assertion's expected text is the message.
    CoreTrapText coreTraps; ///< How a core trap a component call met is worded.
    SkipPolicy skips;       ///< Which skip reasons its oracles may give.
    /// How it words what Isoline words otherwise (ComponentWording), which its assertions may hold.
    std::span<WordingRow const> wordings;
    Execution execution; ///< How far its commands run.
};

/// Every suite. The core suites hold to the reference interpreter's rules, the component suites to
/// Wasmtime's (D12). Adding a suite is adding a row.
inline constexpr auto Suites = std::to_array<SuiteRow>({
    { .name = "core",
      .rule = MessageRule::Prefix,
      .locus = ExpectedLocus::Verbatim,
      .coreTraps = CoreTrapText::Isoline,
      .skips = SkipPolicy::AnyReason,
      .wordings = {},
      .execution = Execution::Run },
    { .name = "component",
      .rule = MessageRule::Substring,
      .locus = ExpectedLocus::WithoutOffsetSuffix,
      .coreTraps = CoreTrapText::Wasmtime,
      .skips = SkipPolicy::SkipReasons,
      .wordings = ComponentWording,
      .execution = Execution::Run },
    { .name = "wasm-tools",
      .rule = MessageRule::Substring,
      .locus = ExpectedLocus::WithoutOffsetSuffix,
      .coreTraps = CoreTrapText::Wasmtime,
      .skips = SkipPolicy::SkipReasons,
      .wordings = ComponentWording,
      .execution = Execution::ValidateOnly },
});

/// How a script's threads run.
enum class ThreadSchedule : uint8_t
{
    Concurrent,  ///< Each on a std::thread of its own, as the OS schedules them.
    Interleaved, ///< Each run of consecutive Thread commands as one batch, whose agents an
                 ///< isoline::testing::InterleavingScheduler serializes by ScriptOptions::scheduleSeed (D10,
                 ///< D15).
};

/// How a script runs: the features and the engine, its suite's rules, the gated component features, how
/// long a Wait may wait, and how long an interrupted thread may take to end.
/// Why the object route gave no module back: its refusal of what it sealed, or of writing it. Not a refusal
/// of the module (api::LoadError), which a run treats as it does the engine's own.
struct ObjectFailure
{
    std::string message; ///< What failed.
};

/// Why a module has no code: the engine refused it, or the object route failed.
using CodeError = std::variant<api::LoadError, ObjectFailure>;

/// The code of a module, or why it has none.
using CodeResult = std::expected<std::shared_ptr<runtime::ModuleCode const>, CodeError>;

/// Where a `--via-object` run's compiled code comes from instead of the engine's own compile (P8 D11): a
/// precompile, a sealed object and its load. Every agent of a run calls it, each from its own thread.
class IObjectRoute
{
  public:
    virtual ~IObjectRoute() = default;

    /// The code of the module @p bytes, made through a sealed object.
    /// @param bytes The module's bytes.
    /// @return The code; or why the engine refused the module, or the route failed.
    [[nodiscard]] virtual CodeResult codeOf(std::span<std::byte const> bytes) = 0;

    /// Counts a module the route's engine could not load, whose code the run's engine made itself.
    virtual void noteOutside() = 0;
};

struct ScriptOptions
{
    FeatureSet features;             ///< The features the decoder and the validator accept.
    SpecEngine engine;               ///< The engine every agent runs on.
    SuiteRow suite = Suites.front(); ///< The suite's rules.
    /// The gated component features: wasm-tools' defaults, which enable implements, unless
    /// `--component-features` names others (the importer maps them per file).
    component::ComponentFeatureSet componentFeatures =
        component::ComponentFeatureSet::defaults().with(component::ComponentFeature::Implements);
    /// When a component store runs a call on a fiber: only where it may block, unless `--force-fibers`
    /// forces every call onto one (the `.fibers` variants), so that the suites run the fiber path too.
    component::runtime::FiberPolicy fiberPolicy = component::runtime::FiberPolicy::Static;
    /// How long a Wait waits for its thread to end. A thread still running then is interrupted (its store's
    /// interrupter, so its guest code traps at its next poll) and fails the Wait. An agent's threads never
    /// waited for share one such deadline, from the end of its commands.
    std::chrono::milliseconds waitDeadline = DefaultWaitDeadline;
    /// How long an interrupted thread may take to end. One that has not ended by then is stuck where no poll
    /// reaches it (the harness, a host call): the run reports its Thread command, by line and ordinal, and
    /// aborts the process, since the thread references the run and is never detached. So a script never
    /// hangs: a Wait takes at most waitDeadline, interruptGrace and the thread's nestedGraceSlack together,
    /// and so do the joins at the end of an agent's commands, all of them.
    std::chrono::milliseconds interruptGrace = DefaultInterruptGrace;
    /// How much longer than interruptGrace an interrupted thread may take for each level of threads nested
    /// below it, the deepest counted: a thread stuck below others is so reported by the agent waiting for it,
    /// before any agent above gives up on its own thread. A script nesting N levels bounds a Wait by
    /// waitDeadline + interruptGrace + (N - 1) × this.
    std::chrono::milliseconds nestedGraceSlack = DefaultNestedGraceSlack;
    /// How its threads run. Interleaved, an agent that starts a batch (the script's own among them) runs on
    /// beside it and is none of its agents: a batch's agents are interleaved with each other only.
    ThreadSchedule schedule = ThreadSchedule::Concurrent;
    /// ThreadSchedule::Interleaved: the seed each batch's scheduler is seeded by, with the batch's first
    /// ordinal; the same seed, the same interleavings.
    uint64_t scheduleSeed = 0;
    /// How many seeds a runner (isoline_spec_runner) runs a script that starts threads under after its
    /// concurrent run: 0 to this - 1, each Interleaved. ScriptRunner itself reads only schedule and
    /// scheduleSeed.
    uint32_t interleavedSeeds = 0;
    /// Where the compiled engine's code comes from: null where the engine makes it itself, else the object
    /// route of a `--via-object` run, which outlives the run.
    IObjectRoute* objectRoute = nullptr;
    /// Told of every instruction the script's own agent runs, on the reference interpreter or on the
    /// interpreter's debug code (checked); null for nobody. The agents of its threads tell nobody: their
    /// interleaving is no engine's to choose. It outlives the run.
    IStopObserver* stops = nullptr;
    /// Has every agent's guest run under a debugger that steps through every instruction and reads all there
    /// is at each (SteppingHandler), and receives what they saw: on the interpreter's debug code (checked),
    /// and under no interleaving scheduler. Null for no debugger. It outlives the run.
    SteppingReport* stepping = nullptr;
    /// Which of those stops it reads, and what a test falsifies.
    SteppingOptions steppingOptions {};
    /// The process's fault handler, which guard-page code (SpecEngine::guardPages) needs: each agent's
    /// engine configuration names it, and each agent's thread is prepared for its faults. Null for explicit
    /// checks.
    std::shared_ptr<execution::FaultHandler> faultHandler = nullptr;
};

/// The engine configuration a run's code is made under: @p features, @p engine's engine, dispatch, mode and
/// bounds (guard pages handled by @p faultHandler), the running CPU's features, and in Deterministic mode a
/// grant of the default store limits' requiredNativeStack() (P5 R9), which the run's thread holds.
/// @param features The features the decoder and the validator accept.
/// @param engine The engine every agent runs on.
/// @param faultHandler The fault handler guard-page code reports to; null for explicit checks.
/// @return The configuration.
[[nodiscard]] api::EngineConfig engineConfigOf(FeatureSet const& features,
                                               SpecEngine const& engine,
                                               std::shared_ptr<execution::FaultHandler> faultHandler);

/// Runs a script's commands as the spec interpreter runs a `.wast` file: against one store, with the
/// `spectest` module registered; a component, as Wasmtime's runner does, in a store of its own against the
/// component spectest; and each Thread command's commands as another agent, on a std::thread and a
/// store of its own. A thread sees no module, definition or registration of the script but the modules it
/// shares; a shared module's exports must all be shared memories, as the threads proposal's interpreter
/// requires. A Wait joins its thread within ScriptOptions::waitDeadline, and an agent joins the threads it
/// never waited for before it finishes, likewise; a thread that does not end once interrupted aborts the
/// process (ScriptOptions::interruptGrace). Each thread runs on a stack of at least
/// runtime::testing::SmallStackBytes, the build's host-stack row, as the engine's nesting bound requires.
class ScriptRunner
{
  public:
    /// @param options The features, the engine and the wait deadline.
    /// @param output Where each failure is printed, `<location>:<line>: <why>`, one line at a time from any
    ///               agent.
    /// @param observer What is told of each agent as it finishes.
    ScriptRunner(ScriptOptions options, std::ostream& output, IAgentObserver& observer);

    /// Runs @p commands. A command the oracle records a `message` divergence for is checked against it
    /// instead: its module must fail at the stage its assertion expects with exactly that message. One it
    /// records as unrunnable loads its module only: decoded and typed, it must be refused as an unsupported
    /// proposal, and it is never instantiated.
    /// @param commands The script's commands, the oracle's skips applied.
    /// @param oracle Its oracle, which describes @p commands (checkAlignment, checkEntries).
    /// @param location What each failure is prefixed with: the script's path.
    /// @return Each command's verdict, by ordinal. A skipped thread's commands are skipped with it (its
    ///         unrunnable modules aside, which are loaded only there too, needing no agent), a thread
    ///         that could not start fails its commands, and one never waited for that does not end within the
    ///         deadline fails its Thread command.
    [[nodiscard]] std::vector<Verdict> run(std::span<Command const> commands,
                                           Oracle const& oracle,
                                           std::string_view location) const;

  private:
    ScriptOptions _options;
    std::ostream* _output;
    IAgentObserver* _observer;
};

} // namespace isoline::spectest
