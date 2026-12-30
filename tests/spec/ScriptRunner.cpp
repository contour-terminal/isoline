// SPDX-License-Identifier: Apache-2.0
#include "ScriptRunner.hpp"

#include <core/Assert.hpp>
#include <core/Overloaded.hpp>
#include <core/Utils.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <expected>
#include <format>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <ostream>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "ComponentSpectest.hpp"
#include "ComponentValues.hpp"
#include "CoreTrapWording.hpp"
#include "InterleavingScheduler.hpp"
#include "SpecCheck.hpp"
#include "StateTrace.hpp"
#include "SteppedStore.hpp"
#include "SteppingHandler.hpp"
#include "StopRelay.hpp"
#include <isoline/api/Engine.hpp>
#include <isoline/api/EngineIdentity.hpp>
#include <isoline/api/ExecutionEngines.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/binary/BranchHints.hpp>
#include <isoline/binary/DecodeError.hpp>
#include <isoline/binary/Decoder.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/FeatureSupport.hpp>
#include <isoline/compiler/ObserverPolls.hpp>
#include <isoline/component/Limits.hpp>
#include <isoline/component/api/CallError.hpp>
#include <isoline/component/api/Component.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/component/api/Linker.hpp>
#include <isoline/component/binary/Decoder.hpp>
#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/runtime/ComponentStore.hpp>
#include <isoline/component/runtime/testing/Concurrency.hpp>
#include <isoline/component/text/Forms.hpp>
#include <isoline/component/types/TypeArena.hpp>
#include <isoline/component/validate/Names.hpp>
#include <isoline/component/validate/Validator.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/execution/StackBounds.hpp>
#include <isoline/execution/testing/SystemCodeMemory.hpp>
#include <isoline/platform/AlternateStack.hpp>
#include <isoline/platform/VirtualMemory.hpp>
#include <isoline/reference/ReferenceInterpreter.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/DebugCode.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Instantiate.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/runtime/SharedLinearMemory.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/Waiting.hpp>
#include <isoline/runtime/testing/DispatchRows.hpp>
#include <isoline/runtime/testing/SmallStackThread.hpp>
#include <isoline/text/TextError.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>
#include <isoline/validate/ValidatedModule.hpp>
#include <isoline/validate/ValidationError.hpp>

namespace isoline::spectest
{

namespace
{
    using binary::ExternKind;
    using runtime::ExternValue;
    using runtime::Value;

    [[nodiscard]] Failure harnessFailure(std::string message)
    {
        return Failure { .stage = Stage::Harness, .message = std::move(message) };
    }

    [[nodiscard]] Failure trapFailure(Stage stage, runtime::Trap const& trap)
    {
        return Failure { .stage = stage, .message = runtime::specMessage(trap) };
    }

    /// The failure of an exception no handler caught: always Stage::Exception, which only
    /// assert_exception expects, with the reference interpreter's message.
    [[nodiscard]] Failure thrownFailure(runtime::Thrown const& /*thrown*/)
    {
        return Failure { .stage = Stage::Exception, .message = "uncaught exception" };
    }

    /// The failure of a host function: the spectest module's never fail, so it is the harness's.
    [[nodiscard]] Failure hostFailure(runtime::HostFailure const& failure)
    {
        return harnessFailure(
            std::format("host failure {} (code {})", static_cast<int>(failure.kind), failure.code));
    }

    /// The failure of an invocation that ended abruptly: a trap at @p stage, an uncaught exception, or
    /// a host failure.
    [[nodiscard]] Failure abruptFailure(Stage stage, runtime::Abrupt const& abrupt)
    {
        if (auto const* thrown = std::get_if<runtime::Thrown>(&abrupt))
            return thrownFailure(*thrown);
        if (auto const* failure = std::get_if<runtime::HostFailure>(&abrupt))
            return hostFailure(*failure);
        return trapFailure(stage, std::get<runtime::Trap>(abrupt));
    }

    /// The failure of a module that does not load: a decode error's or a validation error's spec message.
    [[nodiscard]] Failure loadFailure(validate::ModuleError const& error)
    {
        struct Describe
        {
            Failure operator()(binary::DecodeError const& error) const
            {
                return Failure { .stage = Stage::Decode, .message = binary::specMessage(error) };
            }
            Failure operator()(validate::ValidationError const& error) const
            {
                // A valid module whose GC instructions the engine does not execute yet (its EngineRow's
                // unrunnable proposals): the module is pending (PendingRows).
                auto const stage = error.code == validate::ValidationErrorCode::UnsupportedProposal
                                           && error.subject == std::to_underlying(Feature::GarbageCollection)
                                       ? Stage::Pending
                                       : Stage::Validate;
                return Failure { .stage = stage, .message = validate::specMessage(error) };
            }
        };
        return std::visit(Describe {}, error);
    }

    /// The stage a text error is reported at, by text::TextErrorStage: a malformed custom annotation is
    /// what assert_malformed_custom expects, every other malformed text what assert_malformed does.
    constexpr auto TextErrorStages = std::to_array<Stage>({
        Stage::Decode,          // text::TextErrorStage::Syntax
        Stage::MalformedCustom, // text::TextErrorStage::Custom
    });
    static_assert(TextErrorStages.size() == std::to_underlying(text::TextErrorStage::Custom) + 1U
                      && TextErrorStages[std::to_underlying(text::TextErrorStage::Syntax)] == Stage::Decode
                      && TextErrorStages[std::to_underlying(text::TextErrorStage::Custom)]
                             == Stage::MalformedCustom,
                  "TextErrorStages holds one row per TextErrorStage, at the index of its enumerator");

    /// The failure of a module's text: its spec message, then where it is. A Text module's text is the
    /// script's own, so the position is shifted to the script's; a Quote module's is that of its
    /// concatenated strings, which have no place in the script.
    [[nodiscard]] Failure textFailure(ModuleSource const& source, text::TextError const& error)
    {
        auto const stage = TextErrorStages.at(static_cast<std::size_t>(text::stageOf(error.code)));
        auto const& at = error.position;
        auto const where =
            source.form == ModuleForm::Text || source.form == ModuleForm::ComponentText
                ? std::format("{}:{}",
                              source.position.line + at.line - 1,
                              at.line == 1 ? source.position.column + at.column - 1 : at.column)
                : std::format("{}:{} of its quoted text", at.line, at.column);
        return Failure { .stage = stage,
                         .message = std::format("{} at {}", text::specMessage(error), where) };
    }

    /// Compiles a command's module or component given as text: a `(component quote …)`'s strings as a
    /// component's fields, as wasm-tools reads them.
    /// @param source The module or component, of a text form (isTextForm()).
    /// @return Its bytes, or the text's first error.
    [[nodiscard]] std::expected<std::vector<std::byte>, text::TextError> compileSource(
        ModuleSource const& source)
    {
        if (source.form == ModuleForm::ComponentQuote)
            return text::compileText(
                std::format("(component {})", source.text), text::TextLimits {}, component::text::Forms);
        if (source.form == ModuleForm::ComponentText)
            return text::compileText(source.text, text::TextLimits {}, component::text::Forms);
        return text::compileText(source.text, text::TextLimits {}, text::CoreForms);
    }

    /// The text stage an assertion on malformed text expects: a custom annotation's for
    /// assert_malformed_custom, any other for assert_malformed.
    [[nodiscard]] constexpr text::TextErrorStage textStageOf(CommandKind kind) noexcept
    {
        return kind == CommandKind::AssertMalformedCustom ? text::TextErrorStage::Custom
                                                          : text::TextErrorStage::Syntax;
    }

    /// Whether an assertion that a command fails at @p stage expects its module to load first, so that a
    /// pending refusal of the module leaves the command pending rather than failed. An assertion that the
    /// module is malformed or invalid does not: a refusal past validation means the module validated.
    [[nodiscard]] constexpr bool expectsModuleToLoad(Stage stage) noexcept
    {
        switch (stage)
        {
            case Stage::Link:
            case Stage::Instantiate:
            case Stage::Execute:
            case Stage::Exception:
            case Stage::Custom: return true;
            case Stage::Harness:
            case Stage::Decode:
            case Stage::Validate:
            case Stage::MalformedCustom:
            case Stage::Pending: break;
        }
        return false;
    }

    /// The `spectest` module every script may import from, as the spec interpreter defines it.
    [[nodiscard]] runtime::ModuleInstance makeSpectest(runtime::Store& store)
    {
        using namespace binary;
        struct HostFunction
        {
            std::string_view name;
            std::vector<ValueType> params;
        };
        auto instance = runtime::ModuleInstance {};
        instance.module = std::make_shared<Module const>();
        auto const ignore = runtime::makeHostFunction(
            [](runtime::HostContext&,
               std::span<Value const>,
               std::span<Value>) noexcept -> std::expected<void, runtime::Abrupt> { return {}; });
        for (auto const& function: std::to_array<HostFunction>({
                 { .name = "print", .params = {} },
                 { .name = "print_i32", .params = { I32 } },
                 { .name = "print_i64", .params = { I64 } },
                 { .name = "print_f32", .params = { F32 } },
                 { .name = "print_f64", .params = { F64 } },
                 { .name = "print_i32_f32", .params = { I32, F32 } },
                 { .name = "print_f64_f64", .params = { F64, F64 } },
             }))
        {
            auto const address =
                store.addHostFunction(FuncType { .params = function.params, .results = {} }, ignore).value();
            instance.exports.emplace_back(std::string { function.name },
                                          ExternValue { .kind = ExternKind::Func, .address = address });
        }

        struct HostGlobal
        {
            std::string_view name;
            ValueType type;
            Value value;
        };
        for (auto const& global: std::to_array<HostGlobal>({
                 { .name = "global_i32", .type = I32, .value = runtime::I32 { 666 } },
                 { .name = "global_i64", .type = I64, .value = runtime::I64 { 666 } },
                 { .name = "global_f32",
                   .type = F32,
                   .value = runtime::F32 { std::bit_cast<uint32_t>(666.6F) } },
                 { .name = "global_f64",
                   .type = F64,
                   .value = runtime::F64 { std::bit_cast<uint64_t>(666.6) } },
             }))
        {
            auto const address = store.addGlobal(
                GlobalType { .type = global.type, .mutability = Mutability::Const }, global.value);
            instance.exports.emplace_back(std::string { global.name },
                                          ExternValue { .kind = ExternKind::Global, .address = address });
        }

        struct HostTable
        {
            std::string_view name;
            AddressType addressType;
        };
        for (auto const& table: std::to_array<HostTable>({
                 { .name = "table", .addressType = AddressType::I32 },
                 { .name = "table64", .addressType = AddressType::I64 },
             }))
        {
            auto const address = store.addTable(
                TableType { .element = FuncRef,
                            .limits = { .min = 10, .max = 20, .addressType = table.addressType } },
                runtime::Ref { .kind = runtime::RefKind::Null, .heap = FuncRef.heap, .address = 0 });
            if (!address)
                throw std::runtime_error { "cannot allocate a spectest table" };
            instance.exports.emplace_back(std::string { table.name },
                                          ExternValue { .kind = ExternKind::Table, .address = *address });
        }
        auto const memory =
            store.addMemory(MemoryType { .limits = { .min = 1, .max = 2, .addressType = AddressType::I32 } });
        if (!memory)
            throw std::runtime_error { "cannot allocate the spectest memory" };
        instance.exports.emplace_back("memory",
                                      ExternValue { .kind = ExternKind::Memory, .address = *memory });
        return instance;
    }

    /// One row of CallFailureStages: the stage a component call's failure is reported at, and the
    /// message it is reported with, empty for the failure's own.
    struct CallFailureRow
    {
        component::api::ComponentCallFailure failure; ///< The failure; equal to the row's index.
        Stage stage;                                  ///< Where it is reported.
        std::string_view text;                        ///< Its message; empty for the failure's own.
    };

    /// How each failure of a component call is reported, in ComponentCallFailure's order. A store a trap
    /// locked down refuses every later call, which Wasmtime reports as the trap of entering it.
    constexpr auto CallFailureStages = std::to_array<CallFailureRow>({
        { .failure = component::api::ComponentCallFailure::Trap, .stage = Stage::Execute, .text = "" },
        { .failure = component::api::ComponentCallFailure::Interrupted, .stage = Stage::Execute, .text = "" },
        { .failure = component::api::ComponentCallFailure::HostFailure, .stage = Stage::Execute, .text = "" },
        { .failure = component::api::ComponentCallFailure::LockedDown,
          .stage = Stage::Execute,
          .text = component::canonical::trapCodeRow(component::canonical::TrapCode::CannotEnter).format },
        { .failure = component::api::ComponentCallFailure::ArgumentMismatch,
          .stage = Stage::Harness,
          .text = "" },
        { .failure = component::api::ComponentCallFailure::ForeignFunction,
          .stage = Stage::Harness,
          .text = "" },
        { .failure = component::api::ComponentCallFailure::StoreDeleted,
          .stage = Stage::Harness,
          .text = "" },
        { .failure = component::api::ComponentCallFailure::Instantiating,
          .stage = Stage::Harness,
          .text = "" },
        { .failure = component::api::ComponentCallFailure::ResourceExhausted,
          .stage = Stage::Execute,
          .text = "" },
        { .failure = component::api::ComponentCallFailure::LoopReentered,
          .stage = Stage::Harness,
          .text = "" },
        { .failure = component::api::ComponentCallFailure::NotResolved, .stage = Stage::Harness, .text = "" },
        { .failure = component::api::ComponentCallFailure::Cancelled, .stage = Stage::Harness, .text = "" },
        { .failure = component::api::ComponentCallFailure::NoRoomForArguments,
          .stage = Stage::Harness,
          .text = "" },
    });

    static_assert(
        [] {
            auto index = std::size_t { 0 };
            for (auto const& row: CallFailureStages)
                if (static_cast<std::size_t>(row.failure) != index++)
                    return false;
            return index == static_cast<std::size_t>(component::api::LastComponentCallFailure) + 1;
        }(),
        "CallFailureStages holds one row per ComponentCallFailure, at the index of its enumerator");

    /// One row of InstantiationStages: the stage a failed component instantiation is reported at.
    struct InstantiationFailureRow
    {
        component::runtime::InstantiationFailureKind kind; ///< The failure; equal to the row's index.
        Stage stage;                                       ///< Where it is reported.
        std::string_view text;                             ///< Its message, before its detail.
    };

    /// How each failure of a component instantiation is reported, in InstantiationFailureKind's order.
    constexpr auto InstantiationStages = std::to_array<InstantiationFailureRow>({
        { .kind = component::runtime::InstantiationFailureKind::Reentrant,
          .stage = Stage::Harness,
          .text = "instantiation re-entered its store" },
        { .kind = component::runtime::InstantiationFailureKind::LockedDown,
          .stage = Stage::Harness,
          .text = "instantiation in a locked-down store" },
        { .kind = component::runtime::InstantiationFailureKind::EngineMismatch,
          .stage = Stage::Harness,
          .text = "component of another engine" },
        { .kind = component::runtime::InstantiationFailureKind::ImportMismatch,
          .stage = Stage::Link,
          .text = "import has the wrong type" },
        { .kind = component::runtime::InstantiationFailureKind::LimitExceeded,
          .stage = Stage::Instantiate,
          .text = "component limit exceeded" },
        { .kind = component::runtime::InstantiationFailureKind::CoreInstantiation,
          .stage = Stage::Instantiate,
          .text = "core instantiation failed" },
        { .kind = component::runtime::InstantiationFailureKind::CoreDefinition,
          .stage = Stage::Instantiate,
          .text = "core definition failed" },
        { .kind = component::runtime::InstantiationFailureKind::Trap,
          .stage = Stage::Instantiate,
          .text = "" },
        { .kind = component::runtime::InstantiationFailureKind::HostFailure,
          .stage = Stage::Instantiate,
          .text = "host function failed" },
        { .kind = component::runtime::InstantiationFailureKind::HostMemoryExhausted,
          .stage = Stage::Harness,
          .text = "host out of memory" },
    });

    static_assert(
        [] {
            auto index = std::size_t { 0 };
            for (auto const& row: InstantiationStages)
                if (static_cast<std::size_t>(row.kind) != index++)
                    return false;
            return index
                   == static_cast<std::size_t>(
                          component::runtime::InstantiationFailureKind::HostMemoryExhausted)
                          + 1;
        }(),
        "InstantiationStages holds one row per InstantiationFailureKind, at the index of its enumerator");

    /// A component instance and the store it alone lives in: each component command gets a fresh store,
    /// as Wasmtime's runner gives it (D12).
    struct ComponentRun
    {
        std::unique_ptr<component::api::ComponentStore> store; ///< Its store.
        component::api::ComponentInstance instance;            ///< The instance.
    };

    /// A module another agent shares with a thread: what the thread may see of it, copied when the thread
    /// starts, so that the thread never reads the other agent's store while that agent runs.
    struct SharedInstance
    {
        /// Its exports, every one a shared memory, which each agent that imports it imports into its own
        /// store.
        std::vector<std::pair<std::string, std::shared_ptr<runtime::SharedLinearMemory>>> memories;
    };

    /// A core module instance a script names: one of the agent's store, or one another agent shares.
    using CoreInstance = std::variant<uint32_t, std::shared_ptr<SharedInstance const>>;

    /// What a command acts on: a core module instance of the agent's store, one another agent shares, or a
    /// component instance.
    using Target =
        std::variant<uint32_t, std::shared_ptr<SharedInstance const>, std::shared_ptr<ComponentRun>>;

    /// A validated core module with the bytes it was decoded from. The bytes are kept only on a
    /// `--via-object` run, where the object route precompiles them again: the definition owns them (moved in
    /// from the command's decoding, never copied), so they live exactly as long as every copy of the
    /// definition, which is as long as anything can instantiate the module.
    struct CoreDefinition
    {
        std::shared_ptr<validate::ValidatedModule const> module; ///< The validated module.
        std::shared_ptr<std::vector<std::byte> const> bytes;     ///< Its bytes; null off the object route.
    };

    /// What a definition names: a validated core module, or a loaded component.
    using Definition = std::variant<CoreDefinition, component::api::Component>;

    /// A component function's results, with the function that returned them.
    struct ComponentResults
    {
        component::api::ComponentFunction function; ///< The function called.
        component::canonical::Values values;        ///< Its results, in its arena.
    };
    /// What every agent of one run shares: the script, its oracle and its options, where failures go, and
    /// each command's verdict.
    struct RunContext
    {
        std::span<Command const> commands; ///< The script's commands.
        Oracle const& oracle;              ///< Its oracle.
        ScriptOptions const& options;      ///< How it runs.
        std::string_view location;         ///< What each failure is prefixed with.
        std::ostream& output;              ///< Where failures are printed.
        std::mutex& outputMutex;           ///< Serializes the agents' lines on output.
        IAgentObserver& observer;          ///< What is told of each agent.
        /// Each command's verdict, by ordinal. Each is written by the one agent that runs the command, and
        /// read only after every agent was joined.
        std::vector<Verdict>& verdicts;

        /// Prints why a command failed.
        void report(Command const& command, std::string_view why) const
        {
            auto const lock = std::scoped_lock { outputMutex };
            output << std::format("{}:{}: {}\n", location, command.line, why);
        }
    };

    /// The configuration of a run's components' engine: the run's own where its engine admits it. The
    /// compiled engine admits only the features it compiles (compiler::compiledFeatures()), and its scripts
    /// run under the suite's wider set, deferring per module what it does not compile; their components, of
    /// which no compiled spec test has any, are loaded by the reference engine under the same features.
    /// @param config The run's engine configuration.
    /// @return A configuration its engine admits.
    [[nodiscard]] isoline::api::EngineConfig componentEngineConfig(isoline::api::EngineConfig const& config)
    {
        if (isoline::api::engines::rowOf(config.engine)->admits(config))
            return config;
        return isoline::api::EngineConfig { .features = config.features,
                                            .engine = runtime::ExecutionEngine::Reference };
    }

    /// The engine configuration of every agent of a run under @p options: engineConfigOf()'s, with the
    /// compiled engine's observer-only poll sites when the run is interleaved, so that its scheduler switches
    /// agents before each atomic in compiled code as it does in the interpreters' (P21 D10).
    /// @param options How the run goes.
    /// @return The configuration.
    [[nodiscard]] isoline::api::EngineConfig agentConfigOf(ScriptOptions const& options)
    {
        auto config = engineConfigOf(options.features, options.engine, options.faultHandler);
        if (options.schedule == ThreadSchedule::Interleaved)
            config.observerPolls = compiler::ObserverPolls::Emitted;
        return config;
    }

    class Agent;

    /// The threads a run of consecutive Thread commands starts under ThreadSchedule::Interleaved: one
    /// scheduler serializes their agents, which it runs from a host thread of the batch's own.
    struct ScheduledBatch
    {
        /// A batch of @p agents agents, scheduled by @p seed. The script's own agent, or another batch, may
        /// wake one of its agents: a batch whose agents are all parked waits for that until a deadline.
        ScheduledBatch(uint64_t seed, uint32_t agents):
            scheduler { seed,
                        isoline::testing::ScheduleChoice::Seeded,
                        agents,
                        isoline::testing::OutsideWakes::Possible }
        {
        }
        ScheduledBatch(ScheduledBatch const&) = delete;
        ScheduledBatch(ScheduledBatch&&) = delete;
        ScheduledBatch& operator=(ScheduledBatch const&) = delete;
        ScheduledBatch& operator=(ScheduledBatch&&) = delete;
        /// Joins the host thread, once every agent of the batch has ended: the last of its threads to be
        /// joined drops the batch.
        ~ScheduledBatch()
        {
            if (host.joinable())
                host.join();
        }

        isoline::testing::InterleavingScheduler scheduler;    ///< What serializes the agents.
        std::vector<isoline::testing::AgentProgram> programs; ///< One per agent, in command order.
        std::thread host;                                     ///< Runs the scheduler.
    };

    /// Why the agent that started a thread interrupted it.
    enum class Interruption : uint8_t
    {
        None,     ///< It did not.
        Deadline, ///< The thread had not ended by its deadline.
        Agent,    ///< The agent was interrupted itself while it waited for the thread.
    };

    /// A thread an agent started: the agent that runs its commands, its interrupter, and how it ends.
    struct ThreadRun
    {
        std::size_t ordinal = 0;                           ///< Its Thread command's.
        std::unique_ptr<Agent> agent;                      ///< The agent running its commands.
        std::shared_ptr<runtime::Interrupter> interrupter; ///< Its store's.
        std::future<void> finished;                        ///< Ready once the agent finished.
        /// The thread it runs on; none when its batch's scheduler runs it (ThreadSchedule::Interleaved).
        std::thread thread;
        std::shared_ptr<ScheduledBatch> batch; ///< ThreadSchedule::Interleaved: the batch it runs in.
        Interruption interruption = Interruption::None; ///< Whether, and why, it was interrupted.
        /// How long it may take to end once interrupted: ScriptOptions::interruptGrace, and
        /// ScriptOptions::nestedGraceSlack for each level of threads nested below it (nestingBelow()).
        std::chrono::milliseconds grace {};
        /// When it was interrupted, when it must have ended by: grace later.
        std::chrono::steady_clock::time_point graceEnd {};
    };

    /// How many levels of threads the Thread command at @p ordinal starts below itself, the deepest counted:
    /// 0 for one whose own commands start none.
    [[nodiscard]] std::size_t nestingBelow(std::span<Command const> commands, std::size_t ordinal)
    {
        auto levels = std::size_t { 0 };
        auto const end = ordinal + 1 + commands[ordinal].thread.commands;
        auto inner = ordinal + 1;
        while (inner < end)
        {
            if (commands[inner].kind == CommandKind::Thread)
                levels = std::max(levels, 1 + nestingBelow(commands, inner));
            inner += 1 + commands[inner].thread.commands;
        }
        return levels;
    }

    /// How finely an agent that waits for a thread looks at its own interrupter: an agent interrupted while
    /// it waits interrupts the thread too, rather than waiting out its deadline, so an interrupt reaches
    /// every nested thread at once.
    constexpr auto WaitSlice = std::chrono::milliseconds { 10 };

    /// One agent of a script: a store of its own, and the names its commands see. The script's commands
    /// run as one; each Thread command's as another, on a thread of its own. A component runs, as Wasmtime's
    /// runner runs it, in a store of its own against the component spectest.
    class Agent
    {
      public:
        /// @param context What every agent of the run shares.
        /// @param thread The ordinal of the Thread command it runs; nullopt for the script's own agent.
        /// @param scheduler What serializes it with the other agents of its batch, as its store's poll
        /// observer
        ///                  and wait environment (ThreadSchedule::Interleaved); none when it runs freely.
        Agent(RunContext const& context,
              std::optional<std::size_t> thread,
              isoline::testing::InterleavingScheduler* scheduler):
            _context { context },
            _thread { thread },
            _config { agentConfigOf(context.options) },
            _boundsEngine { boundsEngineOf(_config) },
            _stopRelay { thread || context.options.stops == nullptr
                             ? nullptr
                             : std::make_unique<StopRelay>(
                                   *context.options.stops, _plainStore, atStopOf(context.options.engine)) },
            _executor { makeExecutor(context.options.engine,
                                     _config,
                                     _limits,
                                     _stackBounds,
                                     _boundsEngine.get(),
                                     _stopRelay.get()) },
            _allocator { _boundsEngine ? _boundsEngine->defaultMemoryAllocator()
                                       : std::make_unique<runtime::HeapMemoryAllocator>() },
            _plainStore { _limits,
                          runtime::StoreServices {
                              .allocator = *_allocator,
                              .guardPageLayout = isoline::api::engines::guardPageLayoutOf(_config),
                              .pollObserver = scheduler,
                              .debugHook = _stopRelay.get(),
                              .dispatchRows = runtime::testing::dispatchRowsOf(
                                  context.options.engine.row->dispatchRows, _limits.maxFunctionInstances),
                              .waitEnvironment =
                                  scheduler == nullptr ? &runtime::systemWaitEnvironment() : scheduler,
                              .collector = context.options.engine.collector } },
            _steppedStore { context.options.stepping == nullptr
                                ? nullptr
                                : std::make_unique<SteppedStore>(_config,
                                                                 _limits,
                                                                 *_allocator,
                                                                 context.options.engine,
                                                                 context.options.steppingOptions) },
            _store { _steppedStore ? _steppedStore->runtimeStore() : _plainStore },
            _engine { componentEngineConfig(_config) },
            _loader { _engine },
            _validator { _engine },
            _componentConfig { .features = context.options.componentFeatures,
                               .limits = {},
                               .concurrency =
                                   component::runtime::testing::concurrencyOf(context.options.fiberPolicy) },
            _linker { linkSpectest(_engine, _componentConfig) }
        {
            _registered.emplace("spectest", CoreInstance { _store.addModuleInstance(makeSpectest(_store)) });
        }

        Agent(Agent const&) = delete;
        Agent& operator=(Agent const&) = delete;
        Agent(Agent&&) = delete;
        Agent& operator=(Agent&&) = delete;

        ~Agent()
        {
            // Never leave a thread running: an agent that ended early still joins what it started.
            joinAll();
        }

        /// The stack its thread needs: the build's host-stack row for the interpreters' nesting, and for
        /// compiled code the native stack its executor is granted besides (in Deterministic mode, what the
        /// default limits' deepest call needs, engineConfigOf()), which the thread must hold.
        [[nodiscard]] std::size_t stackBytes() const noexcept
        {
            auto bytes = runtime::testing::SmallStackBytes;
            if (_config.engine == runtime::ExecutionEngine::Compiled)
                bytes += static_cast<std::size_t>(_config.nativeStackBytes);
            return bytes;
        }

        /// The interrupter of its store, which another agent may use to stop it.
        [[nodiscard]] std::shared_ptr<runtime::Interrupter> const& interrupter() const noexcept
        {
            return _store.interrupter();
        }

        /// Makes a module of another agent visible by name, as a Thread command shares it.
        void share(std::string const& name,
                   std::shared_ptr<SharedInstance const> instance,
                   std::optional<CoreDefinition> definition)
        {
            _named.insert_or_assign(name, Target { std::move(instance) });
            if (definition)
                _definitions.insert_or_assign(name, Definition { std::move(*definition) });
        }

        /// Runs the commands [first, end) of the script: each Thread command's own as another agent, the
        /// others here. Then joins every thread it started and reports itself finished.
        void run(std::size_t first, std::size_t end)
        {
            // Guard-page code faults on this thread, which must be prepared for it while the agent runs.
            auto const preparation = prepareThread();
            _end = end;
            auto ordinal = first;
            while (ordinal < end)
                ordinal = runCommand(ordinal);
            joinAll();
            if (_steppedStore)
                _context.options.stepping->add(_steppedStore->handler().counts(),
                                               _steppedStore->handler().read(),
                                               _steppedStore->handler().bound(),
                                               _steppedStore->handler().wrong());
            _context.observer.agentFinished(_thread, _store);
        }

      private:
        /// A command's result: nothing when it holds, else its failure, a mismatch a check found being a
        /// Harness one.
        using Outcome = std::expected<void, Failure>;

        /// The result of starting or joining a thread: nothing when it did, else why not.
        using ThreadOutcome = std::expected<void, std::string>;

        /// The outcome of a check.
        [[nodiscard]] static Outcome checked(CheckResult const& result)
        {
            return result.transform_error(
                [](std::string const& mismatch) { return harnessFailure(mismatch); });
        }

        /// The failure of a command that uses the current module when there is none.
        [[nodiscard]] static std::unexpected<Failure> noCurrentModule()
        {
            return std::unexpected { harnessFailure("no current module") };
        }

        /// The component spectest, or an exception: an agent that cannot define it runs nothing.
        [[nodiscard]] static component::api::Linker linkSpectest(
            isoline::api::Engine const& engine, component::api::ComponentConfig const& config)
        {
            auto linker = makeComponentSpectest(engine, config);
            if (!linker)
                throw std::runtime_error { linker.error() };
            return std::move(*linker);
        }

        /// What an agent's store needs beside its code in guard mode: an engine of the compiled language
        /// under @p config's bounds, which lays out its memories (api::Engine::defaultMemoryAllocator()) and
        /// prepares its thread for faults (api::Engine::prepareThread()); null for explicit checks. Of the
        /// compiled language, since that depends on the bounds mode alone and the run's own features may name
        /// one the compiler defers.
        [[nodiscard]] static std::unique_ptr<isoline::api::Engine const> boundsEngineOf(
            isoline::api::EngineConfig config)
        {
            if (!config.guardPages)
                return nullptr;
            config.features = compiler::compiledFeatures();
            return std::make_unique<isoline::api::Engine const>(std::move(config));
        }

        /// Prepares the calling thread for the faults of the agent's guard-page code, or an exception: an
        /// agent whose thread cannot be prepared runs nothing.
        /// @return What the thread holds while the agent runs; none for explicit checks.
        [[nodiscard]] std::optional<isoline::api::ThreadPreparation> prepareThread() const
        {
            if (!_boundsEngine)
                return std::nullopt;
            auto preparation = _boundsEngine->prepareThread();
            if (!preparation)
                throw std::runtime_error { std::format("the thread could not be prepared (error {})",
                                                       std::to_underlying(preparation.error())) };
            return std::move(*preparation);
        }

        /// The executor of an agent's store, or an exception: an agent whose engine makes none runs nothing.
        [[nodiscard]] static std::unique_ptr<runtime::ICodeExecutor> makeExecutor(
            SpecEngine const& engine,
            isoline::api::EngineConfig const& config,
            runtime::StoreLimits const& limits,
            execution::IStackBounds const& stackBounds,
            isoline::api::Engine const* boundsEngine,
            StopRelay* stopRelay)
        {
            if (stopRelay != nullptr)
            {
                // The engine's own row knows no observer: it is for tests alone.
                if (engine.row->engine == runtime::ExecutionEngine::Reference)
                    return std::make_unique<reference::ReferenceInterpreter>(
                        static_cast<reference::IInstructionObserver&>(*stopRelay));
                Require(engine.debugCode == runtime::DebugCode::Emitted);
            }
            // Guard-page code takes its faults on the alternate signal stack the bounds engine prepares the
            // thread with; explicit checks take none.
            auto const alternateStack = boundsEngine != nullptr
                                            ? boundsEngine->alternateStack()
                                            : std::shared_ptr<platform::IAlternateStack> {};
            auto executor =
                engine.row->executor(api::engines::ExecutorRequest { .config = config,
                                                                     .limits = limits,
                                                                     .stackBounds = stackBounds,
                                                                     .alternateStack = alternateStack });
            if (!executor)
                throw std::runtime_error { std::format("the engine made no executor (error {})",
                                                       std::to_underlying(executor.error())) };
            return std::move(*executor);
        }

        /// What runs the code of the store the agent uses.
        [[nodiscard]] runtime::ICodeExecutor& executor() noexcept
        {
            return _steppedStore ? _steppedStore->executor() : *_executor;
        }

        [[nodiscard]] Verdict& verdictOf(std::size_t ordinal) { return _context.verdicts.at(ordinal); }

        /// Runs the command at @p ordinal, records its verdict, and returns the ordinal of the next command:
        /// after a Thread command, the first after its own.
        std::size_t runCommand(std::size_t ordinal)
        {
            auto const& command = _context.commands[ordinal];
            auto const body = std::views::iota(ordinal + 1, ordinal + 1 + command.thread.commands);
            auto const next = ordinal + 1 + command.thread.commands;
            if (command.kind == CommandKind::Skip)
            {
                // A skipped thread's commands are skipped with it: none of them can run. A module of its own
                // the oracle records as unrunnable is loaded only all the same, as that needs no agent.
                for (auto const own: body)
                    verdictOf(own) = verdictInSkippedThread(own);
                verdictOf(ordinal) = Verdict::Skipped;
                return next;
            }
            if (command.kind != CommandKind::Thread)
            {
                verdictOf(ordinal) = execute(ordinal);
                return next;
            }
            if (_context.options.schedule == ThreadSchedule::Interleaved)
                return startBatch(ordinal);
            auto const outcome = startThread(ordinal);
            verdictOf(ordinal) = outcome ? Verdict::Passed : Verdict::Failed;
            if (!outcome)
                refuseThread(ordinal, outcome.error());
            return next;
        }

        /// Fails the Thread command at @p ordinal, which could not start, for @p why, and every command of
        /// its own: it runs none of them.
        void refuseThread(std::size_t ordinal, std::string const& why)
        {
            auto const& command = _context.commands[ordinal];
            _context.report(command, why);
            verdictOf(ordinal) = Verdict::Failed;
            for (auto const own: std::views::iota(ordinal + 1, ordinal + 1 + command.thread.commands))
                verdictOf(own) = Verdict::Failed;
        }

        /// The verdict of the command at @p ordinal, which a skipped thread holds: Passed or Failed for a
        /// module the oracle records as unrunnable, which is loaded only (loadOnly()), as it is anywhere;
        /// Skipped for every other.
        [[nodiscard]] Verdict verdictInSkippedThread(std::size_t ordinal) const
        {
            auto const entry = _context.oracle.entries.find(ordinal);
            if (entry == _context.oracle.entries.end() || !entry->second.unrunnable)
                return Verdict::Skipped;
            auto const& command = _context.commands[ordinal];
            auto const loaded = loadOnly(command);
            if (loaded)
                return Verdict::Passed;
            _context.report(command, describeFailure(loaded.error()));
            return Verdict::Failed;
        }

        /// Runs the command at @p ordinal; a command on a module the compiler defers, or on one importing
        /// from it, is skipped with the reason, whatever its outcome.
        [[nodiscard]] Verdict execute(std::size_t ordinal)
        {
            auto const& command = _context.commands[ordinal];
            _deferred = std::nullopt;
            auto const outcome = executeCommand(ordinal);
            if (_deferred)
            {
                _context.report(command, std::format("skipped: {}", *_deferred));
                return Verdict::Skipped;
            }
            if (outcome)
                return Verdict::Passed;
            if (outcome.error().stage == Stage::Pending)
                if (auto const deferral = garbageCollectionDeferral())
                {
                    // The compiled engine compiles no GC before P20b: a GC module, and every command on it,
                    // skips there as a module of any feature its compiler defers does.
                    _context.report(command, std::format("skipped: {}", *deferral));
                    return Verdict::Skipped;
                }
            if (outcome.error().stage == Stage::Pending)
                if (auto const reason = pendingReason(_context.options.engine.row->name))
                {
                    _context.report(command, std::format("{}: {}", *reason, outcome.error().message));
                    return Verdict::Pending;
                }
            _context.report(command, describeFailure(outcome.error()));
            return Verdict::Failed;
        }

        [[nodiscard]] Outcome executeCommand(std::size_t ordinal)
        {
            auto const& command = _context.commands[ordinal];
            // A command the oracle records a divergence for is checked against it instead of run, and a
            // module it records as unrunnable is loaded only.
            if (auto const entry = _context.oracle.entries.find(ordinal);
                entry != _context.oracle.entries.end())
            {
                if (entry->second.message)
                    return checkDivergence(command, *entry->second.message);
                if (entry->second.unrunnable)
                    return loadOnly(command);
            }
            return _context.options.suite.execution == Execution::ValidateOnly ? validateOnly(command)
                                                                               : performCommand(command);
        }

        /// Runs a command in full.
        [[nodiscard]] Outcome performCommand(Command const& command)
        {
            switch (command.kind)
            {
                case CommandKind::Module: return defineModule(command);
                case CommandKind::ModuleDefinition: return defineDefinition(command);
                case CommandKind::ModuleInstance: return instantiateDefinition(command);
                case CommandKind::Register: return registerModule(command);
                case CommandKind::Invoke: return performAny(command);
                case CommandKind::AssertReturn: return assertReturn(command);
                case CommandKind::AssertTrap:
                case CommandKind::AssertExhaustion:
                    return expectFailure(command, performAny(command), Stage::Execute);
                case CommandKind::AssertTrapModule:
                case CommandKind::AssertUninstantiable:
                    return expectFailure(command, instantiateCommandModule(command), Stage::Instantiate);
                case CommandKind::AssertInvalid:
                    return expectFailure(command, loadDefinition(command), Stage::Validate);
                case CommandKind::AssertMalformed:
                    return expectFailure(command, loadDefinition(command), Stage::Decode);
                case CommandKind::AssertMalformedCustom:
                    return expectFailure(command, loadModule(command), Stage::MalformedCustom);
                case CommandKind::AssertUnlinkable:
                    return expectFailure(command, instantiateCommandModule(command), Stage::Link);
                case CommandKind::AssertException: return assertException(command);
                case CommandKind::AssertInvalidCustom: return assertInvalidCustom(command);
                case CommandKind::Wait: return wait(command);
                case CommandKind::Thread:
                case CommandKind::Skip: break;
            }
            return std::unexpected { harnessFailure("unknown command") };
        }

        [[nodiscard]] static std::string describeFailure(Failure const& failure)
        {
            return failure.stage == Stage::Harness ? failure.message
                                                   : std::format("unexpected failure: {}", failure.message);
        }

        /// Checks that @p result failed at @p stage with a message holding the expected one, as the
        /// suite's rule finds it; a pending refusal of a module the assertion expects to load leaves the
        /// command pending (expectsModuleToLoad()).
        template <typename T>
        [[nodiscard]] Outcome expectFailure(Command const& command,
                                            std::expected<T, Failure> const& result,
                                            Stage stage) const
        {
            if (!result && result.error().stage == Stage::Pending && expectsModuleToLoad(stage))
                return std::unexpected { result.error() };
            return checked(checkFailure(stage,
                                        expectedMessageOf(command.text, _context.options.suite.locus),
                                        result ? std::nullopt : std::optional { result.error() },
                                        _context.options.suite.rule,
                                        _context.options.suite.wordings));
        }

        /// assert_exception: a core invocation must throw; a component call must trap with the uncaught
        /// exception's trap, as no exception crosses the component boundary.
        [[nodiscard]] Outcome assertException(Command const& command)
        {
            auto const target = instanceNamed(command.action.module);
            if (!target)
                return std::unexpected { target.error() };
            auto const* run = std::get_if<std::shared_ptr<ComponentRun>>(&*target);
            if (run == nullptr)
                return expectFailure(command, perform(command.action), Stage::Exception);
            auto const uncaught =
                component::canonical::trapCodeRow(component::canonical::TrapCode::UncaughtException).format;
            auto const result = performComponent(command, **run);
            return checked(checkFailure(Stage::Execute,
                                        uncaught,
                                        result ? std::nullopt : std::optional { result.error() },
                                        MessageRule::Substring,
                                        _context.options.suite.wordings));
        }

        /// Checks an expected divergence: an assert_malformed's or assert_malformed_custom's module text must
        /// fail to compile, at the stage the assertion expects, with exactly the message the oracle records
        /// for Isoline, its position aside; an assert_malformed's binary module must fail to decode with
        /// exactly that message. It stands in for the assertion, whose message the reference's is.
        /// @param command The assertion, which checkEntries() found to carry a module.
        /// @param message Isoline's message, as the oracle records it.
        /// @return Nothing, or why Isoline's error is not the one recorded.
        [[nodiscard]] Outcome checkDivergence(Command const& command, std::string_view message)
        {
            if (!isTextForm(command.source.form))
            {
                auto const loaded = loadDefinition(command);
                if (loaded)
                    return std::unexpected { harnessFailure(std::format(
                        "expected the recorded divergence '{}', but the module loads", message)) };
                if (loaded.error().stage != Stage::Decode || loaded.error().message != message)
                    return std::unexpected { harnessFailure(std::format(
                        "expected the recorded divergence '{}' (decode stage), got {} failure '{}'",
                        message,
                        stageName(loaded.error().stage),
                        loaded.error().message)) };
                return {};
            }
            auto const compiled = compileSource(command.source);
            if (compiled)
                return std::unexpected { harnessFailure(
                    std::format("expected the recorded divergence '{}', but the text compiles", message)) };
            auto const actual = text::specMessage(compiled.error());
            if (text::stageOf(compiled.error().code) != textStageOf(command.kind) || actual != message)
                return std::unexpected { harnessFailure(std::format(
                    "expected the recorded divergence '{}' ({} stage), got '{}'",
                    message,
                    stageName(TextErrorStages.at(static_cast<std::size_t>(textStageOf(command.kind)))),
                    actual)) };
            return {};
        }

        /// Loads a module the oracle records as unrunnable, and never instantiates it: it must decode and
        /// type in full, and then be refused as ValidationErrorCode::UnsupportedProposal, as every module of
        /// a proposal no engine runs yet is. Its uses are skipped (the oracle's `skip` entries), so it is
        /// neither named nor made current.
        /// @param command A command whose module the suite expects valid (checkEntries).
        /// @return Nothing, or how the module failed otherwise: it validates (the proposal runs now, so its
        ///         importer row is stale), or it fails before typing ends.
        [[nodiscard]] Outcome loadOnly(Command const& command) const
        {
            auto const bytes = moduleBytesOf(command.source);
            if (!bytes)
                return std::unexpected { bytes.error() };
            auto const loaded = validate::ValidatedModule::load(*bytes,
                                                                _context.options.features,
                                                                binary::DecodeLimits {},
                                                                validate::BodyOrder::InSectionOrder,
                                                                unrunnable());
            if (loaded)
                return std::unexpected { harnessFailure("expected a module loaded only to be refused as an "
                                                        "unsupported proposal, but it validates") };
            auto const* const refusal = std::get_if<validate::ValidationError>(&loaded.error());
            if (refusal && validate::isUnsupported(refusal->code))
                return {};
            auto const failure = loadFailure(loaded.error());
            return std::unexpected { harnessFailure(std::format(
                "expected a module loaded only to be refused as an unsupported proposal, got {} failure '{}'",
                stageName(failure.stage),
                failure.message)) };
        }

        /// Checks that a module loads, and that one of the custom sections the decoder interpreted was
        /// refused with a message starting with the expected one.
        [[nodiscard]] Outcome assertInvalidCustom(Command const& command) const
        {
            auto const module = loadModule(command);
            if (!module && module.error().stage == Stage::Pending)
                return std::unexpected { module.error() };
            if (!module)
                return checked(checkFailure(Stage::Custom, command.text, module.error()));
            auto const& errors = (*module)->module().customErrors;
            auto const matches = [&](binary::CustomSectionError const& error) {
                return binary::specMessage(error.code).starts_with(command.text);
            };
            if (std::ranges::any_of(errors, matches))
                return {};
            // None matches: the first refusal, if any, is the one reported.
            if (errors.empty())
                return checked(checkFailure(Stage::Custom, command.text, std::nullopt));
            auto const message = std::string { binary::specMessage(errors.front().code) };
            return checked(checkFailure(
                Stage::Custom, command.text, Failure { .stage = Stage::Custom, .message = message }));
        }

        /// The proposals the agent's engine does not run yet: its row's (EngineRow::unrunnable).
        /// @return The proposals a module the agent loads is refused for.
        [[nodiscard]] FeatureSet unrunnable() const noexcept
        {
            return _context.options.engine.row->unrunnable;
        }

        /// Decodes and validates a module for the agent's engine, which refuses the proposals it does not run
        /// yet (unrunnable()).
        [[nodiscard]] std::expected<std::shared_ptr<validate::ValidatedModule const>, Failure> loadModule(
            std::span<std::byte const> bytes) const
        {
            return validate::ValidatedModule::load(bytes,
                                                   _context.options.features,
                                                   binary::DecodeLimits {},
                                                   validate::BodyOrder::InSectionOrder,
                                                   unrunnable(),
                                                   _context.options.stepping == nullptr
                                                       ? binary::InstructionOffsets::Omitted
                                                       : binary::InstructionOffsets::Recorded)
                .transform_error(&loadFailure);
        }

        /// Decodes and validates a command's module.
        [[nodiscard]] std::expected<std::shared_ptr<validate::ValidatedModule const>, Failure> loadModule(
            Command const& command) const
        {
            return moduleBytesOf(command.source).and_then([this](std::vector<std::byte> const& bytes) {
                return loadModule(bytes);
            });
        }
        /// Loads a component on the agent's engine.
        [[nodiscard]] std::expected<component::api::Component, Failure> loadComponent(
            std::span<std::byte const> bytes)
        {
            struct Describe
            {
                Failure operator()(component::binary::DecodeError const& error) const
                {
                    return Failure { .stage = Stage::Decode,
                                     .message = component::binary::specMessage(error) };
                }
                Failure operator()(component::validate::ValidationError const& error) const
                {
                    // An embedded module that does not decode makes the component malformed, as wasmparser,
                    // which reads the module as part of the component, reports it.
                    auto const malformed =
                        error.coreModule
                        && std::holds_alternative<binary::DecodeError>(error.coreModule->error);
                    return Failure { .stage = malformed ? Stage::Decode : Stage::Validate,
                                     .message = component::validate::specMessage(error) };
                }
                Failure operator()(component::api::CoreModuleLoadError const& error) const
                {
                    return Failure { .stage = Stage::Validate,
                                     .message =
                                         std::format("core module {} refused at load", error.ordinal) };
                }
                Failure operator()(component::api::CoreModuleEngineMismatch const& error) const
                {
                    return harnessFailure(std::format("core module {} is of another engine", error.ordinal));
                }
                Failure operator()(component::api::CoreModuleShapeMismatch const& error) const
                {
                    return harnessFailure(std::format("core module {} is of another shape", error.ordinal));
                }
                Failure operator()(component::api::CoreModuleContextSlotsMismatch const& error) const
                {
                    return harnessFailure(
                        std::format("core module {} has other context slot imports", error.ordinal));
                }
                Failure operator()(component::api::CoreFeaturesMismatch const&) const
                {
                    return harnessFailure("the core module validator's features are not the engine's");
                }
                Failure operator()(isoline::api::HostMemoryExhausted const&) const
                {
                    return harnessFailure("the host ran out of memory loading a component");
                }
            };
            return component::api::Component::load(_engine, bytes, _componentConfig, _loader, _validator)
                .transform_error([](component::api::ComponentLoadError const& error) {
                    return std::visit(Describe {}, error);
                });
        }

        /// Whether a command's bytes are a component: by their preamble (layerOf()), or, for bytes of no
        /// layer, by the form the script gives them in, which decides whose decoder reports them.
        [[nodiscard]] static bool isComponent(ModuleSource const& source,
                                              std::span<std::byte const> bytes) noexcept
        {
            switch (component::binary::layerOf(bytes))
            {
                case component::binary::LayerKind::Component: return true;
                case component::binary::LayerKind::CoreModule: return false;
                case component::binary::LayerKind::Unknown: break;
            }
            return isComponentForm(source.form);
        }

        /// Loads a command's module or component, by the layer of its bytes.
        [[nodiscard]] std::expected<Definition, Failure> loadDefinition(Command const& command)
        {
            auto bytes = moduleBytesOf(command.source);
            if (!bytes)
                return std::unexpected { bytes.error() };
            if (isComponent(command.source, *bytes))
                return loadComponent(*bytes).transform(
                    [](component::api::Component component) { return Definition { std::move(component) }; });
            return loadModule(*bytes).transform([&](std::shared_ptr<validate::ValidatedModule const> module) {
                return Definition { CoreDefinition {
                    .module = std::move(module),
                    .bytes = _context.options.objectRoute != nullptr
                                 ? std::make_shared<std::vector<std::byte> const>(std::move(*bytes))
                                 : nullptr } };
            });
        }

        /// The export @p name of a core instance, its address in the store the instance lives in.
        /// A shared memory of another agent's store imports into this one once (Store::importSharedMemory()),
        /// so that every module of this agent that imports it reaches the same memory.
        [[nodiscard]] std::optional<ExternValue> exportOf(CoreInstance const& instance, std::string_view name)
        {
            auto const byName = [](auto const& entry) -> std::string_view {
                return entry.first;
            };
            if (auto const* local = std::get_if<uint32_t>(&instance))
            {
                auto const& exports = _store.moduleInstance(*local).exports;
                auto const found = std::ranges::find(exports, name, byName);
                return found == exports.end() ? std::nullopt : std::optional { found->second };
            }
            auto const& memories = std::get<std::shared_ptr<SharedInstance const>>(instance)->memories;
            auto const found = std::ranges::find(memories, name, byName);
            if (found == memories.end())
                return std::nullopt;
            return importedShared(found->second);
        }

        /// The address in this agent's store of another agent's shared @p memory, imported at its first use.
        /// @return Its extern value; nullopt when the store refuses it (Store::importSharedMemory()).
        [[nodiscard]] std::optional<ExternValue> importedShared(
            std::shared_ptr<runtime::SharedLinearMemory> const& memory)
        {
            auto address = _importedShared.find(memory.get());
            if (address == _importedShared.end())
            {
                auto const imported = _store.importSharedMemory(memory);
                if (!imported)
                    return std::nullopt;
                address = _importedShared.emplace(memory.get(), *imported).first;
            }
            return ExternValue { .kind = ExternKind::Memory, .address = address->second };
        }

        /// Resolves a module's imports against the registered modules, in import order.
        [[nodiscard]] std::expected<std::vector<ExternValue>, Failure> resolveImports(
            binary::Module const& module)
        {
            auto resolved = std::vector<ExternValue> {};
            for (auto const& import: module.imports)
            {
                if (auto const deferred = _deferredRegistered.find(binary::importModuleOf(module, import));
                    deferred != _deferredRegistered.end())
                    return std::unexpected { defer(deferred->second) };
                auto const exporter = _registered.find(binary::importModuleOf(module, import));
                if (exporter != _registered.end() && !exporter->second)
                    return std::unexpected { exporter->second.error() }; // registered while pending
                auto const value =
                    exporter == _registered.end() ? std::nullopt : exportOf(*exporter->second, import.name);
                if (!value)
                    return std::unexpected { Failure { .stage = Stage::Link, .message = "unknown import" } };
                resolved.push_back(*value);
            }
            return resolved;
        }

        /// The code of @p definition: the engine's own, or on the object route what a precompile, seal and
        /// load of it gives. A module the engine's compile refuses (a deferral) is refused as it would be;
        /// one the compile accepts but the route refuses keeps the route's refusal, which fails the run,
        /// except one the route's engine decodes or validates differently: the run's features are wider than
        /// those a compiled api::Engine admits (typed references the compiler compiles where no value of a
        /// concrete type occurs), so its API cannot load that module, and its code is the engine's own.
        [[nodiscard]] CodeResult codeOf(CoreDefinition const& definition,
                                        compiler::CompileCancellation const& cancellation)
        {
            // The compiled engine compiles only within the features it compiles (Compiler's precondition),
            // and the run's wider features defer per module, by use, below.
            auto identity = _config.identity();
            if (_context.options.engine.row->engine == runtime::ExecutionEngine::Compiled)
                identity.features = compiler::compiledFeatures();
            auto const direct = [&] {
                return _context.options.engine.row
                    ->code(*definition.module, {}, _config, identity, cancellation)
                    .transform_error([](api::LoadError error) { return CodeError { std::move(error) }; });
            };
            auto* const route = _context.options.objectRoute;
            if (route == nullptr)
                return direct();
            Require(definition.bytes != nullptr);
            auto viaObject = route->codeOf(*definition.bytes);
            if (viaObject)
                return viaObject;
            // A module the engine's own compile refuses is refused as it would be.
            auto code = direct();
            if (!code)
                return code;
            auto const* const loadError = std::get_if<api::LoadError>(&viaObject.error());
            if (loadError == nullptr
                || !(std::holds_alternative<binary::DecodeError>(*loadError)
                     || std::holds_alternative<validate::ValidationError>(*loadError)))
                return viaObject;
            route->noteOutside();
            return code;
        }

        [[nodiscard]] std::expected<uint32_t, Failure> instantiateModule(CoreDefinition const& definition)
        {
            auto module = definition.module;
            auto const imports = resolveImports(module->module());
            if (!imports)
                return std::unexpected { imports.error() };
            auto const cancellation = compiler::CompileCancellation {};
            auto code = codeOf(definition, cancellation);
            if (!code)
            {
                if (auto const* const failed = std::get_if<ObjectFailure>(&code.error()))
                    return std::unexpected { harnessFailure(
                        std::format("object route: {}", failed->message)) };
                auto const& loadError = std::get<api::LoadError>(code.error());
                // The compiler refuses a feature it defers by use (P5 Decision "Scope of the compiled
                // language"): the module, and every command on it, skips.
                if (auto const* const refused = std::get_if<api::CompileRefused>(&loadError);
                    refused != nullptr
                    && refused->error.code == compiler::CompileErrorCode::UnsupportedFeature
                    && refused->error.feature)
                {
                    // A deferral is of a feature the compiler does not compile: one it compiles refused so is
                    // a compiler bug, never a skip.
                    Require(!compiler::compiledFeatures().has(*refused->error.feature));
                    return std::unexpected { defer(deferralReason(*refused->error.feature)) };
                }
                return std::unexpected { harnessFailure(
                    std::format("the engine refused the module: {}", describeRefusal(loadError))) };
            }
            // The refusal Store::instantiate() makes (P21 D10): an interleaved run's scheduler, the store's
            // poll observer, would never see the atomics of code made without their poll sites.
            if (_store.isObserved()
                && isoline::api::engines::lacksObserverPolls(_config.identity(), module->module()))
                return std::unexpected { harnessFailure("the store's poll observer needs the code's "
                                                        "poll sites (ObserverPollsMissing)") };
            if (_steppedStore)
                _steppedStore->prepare(module, *code);
            auto const instance =
                runtime::instantiate(_store, executor(), std::move(module), std::move(*code), *imports);
            if (instance)
            {
                _context.observer.acted(_thread, _store, {});
                return *instance;
            }
            struct Describe
            {
                Failure operator()(runtime::LinkError const& error) const
                {
                    return Failure { .stage = Stage::Link,
                                     .message = std::string { runtime::specMessage(error.code) } };
                }
                Failure operator()(runtime::LimitExceeded const& exceeded) const
                {
                    return Failure { .stage = Stage::Instantiate, .message = runtime::describe(exceeded) };
                }
                Failure operator()(runtime::AllocationFailure const& failure) const
                {
                    return Failure { .stage = Stage::Instantiate,
                                     .message = std::string { runtime::specMessage(failure) } };
                }
                Failure operator()(runtime::NativeGrantBelowRequired const& grant) const
                {
                    return Failure { .stage = Stage::Instantiate,
                                     .message = std::format("native stack grant of {} bytes below the {} "
                                                            "the module needs",
                                                            grant.granted,
                                                            grant.required) };
                }
                Failure operator()(runtime::Trap const& trap) const
                {
                    return trapFailure(Stage::Instantiate, trap);
                }
                Failure operator()(runtime::Thrown const& thrown) const { return thrownFailure(thrown); }
                Failure operator()(runtime::HostFailure const& failure) const { return hostFailure(failure); }
            };
            auto failure = std::visit(Describe {}, instance.error());
            _context.observer.acted(_thread, _store, std::unexpected { failure });
            return std::unexpected { std::move(failure) };
        }

        /// The text of a component trap: a core trap as the suite words it, else the trap's own.
        [[nodiscard]] std::string trapText(component::canonical::Trap const& trap) const
        {
            if (trap.code == component::canonical::TrapCode::Core && trap.core
                && _context.options.suite.coreTraps == CoreTrapText::Wasmtime)
                return std::string { coreTrapWording(*trap.core) };
            return trap.message();
        }

        /// Instantiates a component in a store of its own, against the component spectest.
        [[nodiscard]] std::expected<std::shared_ptr<ComponentRun>, Failure> instantiateComponent(
            component::api::Component const& component)
        {
            auto store = std::make_unique<component::api::ComponentStore>(
                _engine, _componentAllocator, _componentConfig);
            auto instance = store->instantiate(component, _linker);
            if (instance)
                return std::make_shared<ComponentRun>(
                    ComponentRun { .store = std::move(store), .instance = std::move(*instance) });
            auto const describe = [this](component::api::InstantiateComponentError const& error) -> Failure {
                if (auto const* missing = std::get_if<component::api::UnsatisfiedImport>(&error))
                    return Failure { .stage = Stage::Link,
                                     .message = std::format("import `{}` was not found", missing->name) };
                if (auto const* mismatch = std::get_if<component::api::ImportTypeMismatch>(&error))
                    return Failure { .stage = Stage::Link,
                                     .message = std::format("import `{}` has the wrong type: {}",
                                                            mismatch->name,
                                                            mismatch->detail) };
                if (std::holds_alternative<isoline::api::EngineMismatch>(error))
                    return harnessFailure("a component of another engine");
                if (auto const* foreign = std::get_if<component::api::ForeignInstance>(&error))
                    return harnessFailure(std::format("import `{}` of another store", foreign->name));
                auto const& failure = std::get<component::runtime::InstantiationFailure>(error);
                auto const& row = InstantiationStages.at(static_cast<std::size_t>(failure.kind));
                if (auto const* trap = std::get_if<component::canonical::Trap>(&failure.detail))
                    return Failure { .stage = row.stage, .message = trapText(*trap) };
                return Failure { .stage = row.stage, .message = std::string { row.text } };
            };
            return std::unexpected { describe(instance.error()) };
        }

        /// Instantiates a definition: a core module in the agent's store, a component in one of its own.
        [[nodiscard]] std::expected<Target, Failure> instantiateDefinition(Definition const& definition)
        {
            if (auto const* component = std::get_if<component::api::Component>(&definition))
                return instantiateComponent(*component).transform([](std::shared_ptr<ComponentRun> run) {
                    return Target { std::move(run) };
                });
            return instantiateModule(std::get<CoreDefinition>(definition)).transform([](uint32_t instance) {
                return Target { instance };
            });
        }

        [[nodiscard]] std::expected<Target, Failure> instantiateCommandModule(Command const& command)
        {
            return loadDefinition(command).and_then(
                [&](Definition const& definition) { return instantiateDefinition(definition); });
        }

        /// Instantiates a module or a component and makes it current. A name names both the instance and,
        /// as in the reference interpreter's scripts, a definition for ModuleInstance.
        [[nodiscard]] Outcome defineModule(Command const& command)
        {
            _current = noCurrentModule(); // the commands after a module that failed fail too
            _currentDeferred = std::nullopt;
            auto const definition = loadDefinition(command);
            if (command.name && (definition || definition.error().stage == Stage::Pending))
                _definitions.insert_or_assign(*command.name, definition);
            if (!definition)
                return makeCurrent(command, std::unexpected { definition.error() });
            return makeCurrent(command, instantiateDefinition(*definition));
        }

        /// Runs a command short of executing anything (Execution::ValidateOnly): a module, and a module that
        /// must link or instantiate, must load; an instance must name a definition; an assertion about a
        /// module that must fail to load is checked as ever; an action is read only.
        [[nodiscard]] Outcome validateOnly(Command const& command)
        {
            switch (command.kind)
            {
                case CommandKind::Module:
                case CommandKind::ModuleDefinition: return defineDefinition(command);
                case CommandKind::AssertTrapModule:
                case CommandKind::AssertUnlinkable:
                case CommandKind::AssertUninstantiable:
                    return loadDefinition(command).transform([](Definition const&) {});
                case CommandKind::ModuleInstance:
                    if (!_definitions.contains(command.definition))
                        return std::unexpected { harnessFailure(
                            std::format("no module definition named {}", command.definition)) };
                    return {};
                case CommandKind::Register:
                case CommandKind::Invoke:
                case CommandKind::AssertReturn:
                case CommandKind::AssertTrap:
                case CommandKind::AssertExhaustion:
                case CommandKind::AssertException: return {};
                case CommandKind::AssertInvalid:
                case CommandKind::AssertMalformed:
                case CommandKind::AssertMalformedCustom:
                case CommandKind::AssertInvalidCustom:
                case CommandKind::Thread:
                case CommandKind::Wait:
                case CommandKind::Skip: break;
            }
            return performCommand(command);
        }

        /// Decodes and validates a module or a component without instantiating it; a name keeps it for
        /// ModuleInstance.
        [[nodiscard]] Outcome defineDefinition(Command const& command)
        {
            auto const definition = loadDefinition(command);
            if (command.name && (definition || definition.error().stage == Stage::Pending))
                _definitions.insert_or_assign(*command.name, definition);
            if (!definition)
                return std::unexpected { definition.error() };
            return {};
        }

        /// Instantiates a named definition, as a module command instantiates its file.
        [[nodiscard]] Outcome instantiateDefinition(Command const& command)
        {
            _current = noCurrentModule(); // the commands after an instance that failed fail too
            _currentDeferred = std::nullopt;
            auto const definition = _definitions.find(command.definition);
            if (definition == _definitions.end())
                return std::unexpected { harnessFailure(
                    std::format("no module definition named {}", command.definition)) };
            if (!definition->second)
                return makeCurrent(command, std::unexpected { definition->second.error() });
            return makeCurrent(command, instantiateDefinition(*definition->second));
        }

        /// Makes an instantiated target current, under the command's name if it gives one. A named
        /// component's modules and resources become the linker's, under its name (nameComponent()). A
        /// deferred one is current, and named, as deferred, so that the commands on it skip too; a pending
        /// one is current and named all the same, so that the commands using it are pending too.
        [[nodiscard]] Outcome makeCurrent(Command const& command,
                                          std::expected<Target, Failure> const& instance)
        {
            if (command.name)
                _deferredNamed.erase(*command.name);
            if (!instance && instance.error().stage == Stage::Pending)
            {
                _current = instance;
                if (command.name)
                    _named.insert_or_assign(*command.name, instance);
            }
            if (!instance)
            {
                if (_deferred)
                {
                    _currentDeferred = _deferred;
                    if (command.name)
                        _deferredNamed[*command.name] = *_deferred;
                }
                return std::unexpected { instance.error() };
            }
            _current = *instance;
            if (command.name)
            {
                _named.insert_or_assign(*command.name, *instance);
                if (auto const* run = std::get_if<std::shared_ptr<ComponentRun>>(&*instance))
                    return nameComponent(*command.name, (*run)->instance);
            }
            return {};
        }

        /// Defines a named component instance's exported core modules and resource types in the linker as
        /// an instance of its name (without its `$`), replacing one of that name, as Wasmtime's script runner
        /// does (crates/wast/src/wast.rs:400-427): its other exports are not reflected, as there. The linker
        /// never replaces a definition, so it is built again, the spectest's and every named instance's.
        [[nodiscard]] Outcome nameComponent(std::string const& name,
                                            component::api::ComponentInstance const& instance)
        {
            auto definitions = std::vector<NamedDefinition> {};
            for (auto const& entry: instance.component().exports())
            {
                auto const& exportName = entry.name.str();
                if (std::holds_alternative<component::types::CoreModuleTypeId>(entry.type))
                {
                    auto const module = instance.module(exportName);
                    if (!module || !*module)
                        return std::unexpected { harnessFailure(
                            std::format("register: no module export '{}'", exportName)) };
                    definitions.push_back({ .name = exportName, .definition = **module });
                }
                else if (auto const* type = std::get_if<component::types::TypeExtern>(&entry.type);
                         type != nullptr
                         && std::holds_alternative<component::types::ResourceTypeId>(type->type))
                {
                    auto const resource = instance.resource(exportName);
                    if (!resource || !*resource)
                        return std::unexpected { harnessFailure(
                            std::format("register: no resource export '{}'", exportName)) };
                    definitions.push_back({ .name = exportName, .definition = **resource });
                }
            }
            _namedComponents.insert_or_assign(
                std::string { std::string_view { name }.substr(name.starts_with('$') ? 1 : 0) },
                std::move(definitions));
            auto linker = linkSpectest(_engine, _componentConfig);
            for (auto const& [instanceName, exports]: _namedComponents)
            {
                // No import can name an instance whose name is no extern name (`$Strings`), so it is not
                // defined: Wasmtime's linker takes any string, Isoline's only the names imports have.
                if (!component::validate::parseExternName(instanceName, _componentConfig.features))
                    continue;
                auto defined = linker.defineEmptyInstance(instanceName);
                for (auto const& [exportName, definition]: exports)
                {
                    if (!defined)
                        break;
                    auto const path =
                        std::format("{}{}{}", instanceName, component::api::PathSeparator, exportName);
                    defined = std::visit(core::Overloaded {
                                             [&](isoline::api::Module const& module) {
                                                 return linker.defineModule(path, module);
                                             },
                                             [&](component::api::HostResourceType const& resource) {
                                                 return linker.defineResource(path, resource);
                                             },
                                         },
                                         definition);
                }
                if (!defined)
                    return std::unexpected { harnessFailure(
                        std::format("register: {}", defined.error().message())) };
            }
            _linker = std::move(linker);
            return {};
        }

        [[nodiscard]] std::expected<Target, Failure> instanceNamed(std::optional<std::string> const& name)
        {
            if (auto const deferred = name ? _deferredNamed.find(*name) : _deferredNamed.end();
                deferred != _deferredNamed.end())
                return std::unexpected { defer(deferred->second) };
            if (!name && _currentDeferred)
                return std::unexpected { defer(*_currentDeferred) };
            if (!name)
                return _current;
            auto const found = _named.find(*name);
            if (found == _named.end())
                return std::unexpected { harnessFailure(std::format("no module named {}", *name)) };
            return found->second;
        }

        /// The core module instance @p name names: one of the agent's store, or one another agent shares.
        [[nodiscard]] std::expected<CoreInstance, Failure> coreInstanceNamed(
            std::optional<std::string> const& name)
        {
            return instanceNamed(name).and_then(
                [](Target const& target) -> std::expected<CoreInstance, Failure> {
                    if (auto const* instance = std::get_if<uint32_t>(&target))
                        return CoreInstance { *instance };
                    if (auto const* shared = std::get_if<std::shared_ptr<SharedInstance const>>(&target))
                        return CoreInstance { *shared };
                    return std::unexpected { harnessFailure(
                        "a component instance where a core module is expected") };
                });
        }

        /// Registers a core module instance for later imports. A component instance lives in a store of its
        /// own, which no other store's instantiation reaches, so it is no exporter (as in Wasmtime's runner).
        [[nodiscard]] Outcome registerModule(Command const& command)
        {
            auto const instance = coreInstanceNamed(command.name);
            if (!instance && _deferred)
            {
                // What imports from a deferred module is deferred too.
                _deferredRegistered[command.text] = *_deferred;
                return std::unexpected { harnessFailure(
                    std::format("register: {}", instance.error().message)) };
            }
            if (!instance && instance.error().stage == Stage::Pending)
                _registered.insert_or_assign(command.text, instance); // its importers are pending too
            if (!instance)
                return std::unexpected { instance.error().stage == Stage::Pending
                                             ? instance.error()
                                             : harnessFailure(
                                                   std::format("register: {}", instance.error().message)) };
            _deferredRegistered.erase(command.text);
            _registered.insert_or_assign(command.text, *instance);
            return {};
        }

        /// Performs an action on its target, whichever layer it is of, its results unchecked.
        [[nodiscard]] std::expected<void, Failure> performAny(Command const& command)
        {
            auto const target = instanceNamed(command.action.module);
            if (!target)
                return std::unexpected { target.error() };
            if (auto const* run = std::get_if<std::shared_ptr<ComponentRun>>(&*target))
                return performComponent(command, **run).transform([](auto const&) {});
            return perform(command.action).transform([](auto const&) {});
        }

        /// Invokes an exported function or reads an exported global of a core module instance.
        [[nodiscard]] std::expected<std::vector<Value>, Failure> perform(Action const& action)
        {
            auto const instance = coreInstanceNamed(action.module);
            if (!instance)
                return std::unexpected { instance.error() };
            if (action.args.size() != action.arity)
                return std::unexpected { harnessFailure(
                    std::format("a component value passed to the core function '{}'", action.field)) };
            auto const target = exportOf(*instance, action.field);
            if (!target)
                return std::unexpected { harnessFailure(std::format("no export '{}'", action.field)) };

            // A shared module exports shared memories only, so it has nothing to invoke nor to read.
            auto const local = std::holds_alternative<uint32_t>(*instance);
            if (action.kind == ActionKind::Get)
            {
                if (target->kind != ExternKind::Global || !local)
                    return std::unexpected { harnessFailure(std::format("'{}' is no global", action.field)) };
                return std::vector { _store.global(target->address).value() };
            }

            if (target->kind != ExternKind::Func || !local)
                return std::unexpected { harnessFailure(std::format("'{}' is no function", action.field)) };
            auto const& type = _store.functionType(target->address);
            auto results = std::vector<Value> {};
            for (auto const& resultType: type.results)
                results.push_back(runtime::defaultValue(resultType, runtime::StoreKinds { &_store }));
            auto const invoked =
                runtime::invokeChecked(_store, executor(), target->address, action.args, results);
            if (invoked.entry == runtime::Entry::Refused)
                return std::unexpected { harnessFailure(
                    std::format("arguments {} do not match '{}'", describeAll(action.args), action.field)) };
            if (!invoked.outcome)
            {
                auto failure = abruptFailure(Stage::Execute, invoked.outcome.error());
                _context.observer.acted(_thread, _store, std::unexpected { failure });
                return std::unexpected { std::move(failure) };
            }
            _context.observer.acted(_thread, _store, std::span<Value const> { results });
            return results;
        }

        /// The failure of a component call, as CallFailureStages reports it.
        [[nodiscard]] Failure callFailure(component::api::ComponentCallError const& error) const
        {
            auto const& row = CallFailureStages.at(static_cast<std::size_t>(error.failure));
            if (!row.text.empty())
                return Failure { .stage = row.stage, .message = std::string { row.text } };
            if (auto const* trap = std::get_if<component::canonical::Trap>(&error.detail))
                return Failure { .stage = row.stage, .message = trapText(*trap) };
            return Failure { .stage = row.stage, .message = error.message() };
        }

        /// Calls an exported function of a component instance with the command's component arguments.
        [[nodiscard]] std::expected<ComponentResults, Failure> performComponent(Command const& command,
                                                                                ComponentRun& run) const
        {
            auto const& action = command.action;
            if (action.kind == ActionKind::Get)
                return std::unexpected { harnessFailure(
                    std::format("a component exports no global '{}'", action.field)) };
            if (command.componentArgs.size() != action.arity)
                return std::unexpected { harnessFailure(
                    std::format("a core value passed to the component function '{}'", action.field)) };
            auto const found = run.instance.function(action.field);
            if (!found)
                return std::unexpected { callFailure(found.error()) };
            if (!*found)
                return std::unexpected { harnessFailure(std::format("no export '{}'", action.field)) };
            auto const& function = **found;
            auto builder = run.instance.argumentsFor(function);
            if (!builder)
                return std::unexpected { callFailure(builder.error()) };
            auto const* type = function.type();
            auto const* arena = function.types();
            if (type == nullptr || arena == nullptr)
                return std::unexpected { harnessFailure("the component store is gone") };
            auto parameters = std::vector<component::types::TypeId> {};
            for (auto const& [label, parameter]: type->params)
                parameters.push_back(parameter);
            if (auto const built = buildComponentValues(command.componentArgs, *arena, parameters, *builder);
                !built)
                return std::unexpected { built.error() };
            auto const arguments = builder->finish();
            if (!arguments)
                return std::unexpected { harnessFailure(arguments.error().message()) };
            auto results = run.instance.call(function, *arguments);
            if (!results)
                return std::unexpected { callFailure(results.error()) };
            return ComponentResults { .function = function, .values = std::move(*results) };
        }

        [[nodiscard]] Outcome assertReturn(Command const& command)
        {
            auto const target = instanceNamed(command.action.module);
            if (!target)
                return std::unexpected { target.error() };
            if (auto const* run = std::get_if<std::shared_ptr<ComponentRun>>(&*target))
                return assertComponentReturn(command, **run);
            if (command.expected.size() != command.expectedCount)
                return std::unexpected { harnessFailure(std::format(
                    "'{}': a component value expected of a core function", command.action.field)) };
            auto const results = perform(command.action);
            if (!results)
                return std::unexpected { results.error() };
            return checkResults(command.expected, *results).transform_error([&](std::string const& mismatch) {
                return harnessFailure(std::format("'{}': {}", command.action.field, mismatch));
            });
        }

        /// assert_return of a component function: each result equal to its expected value
        /// (canonical::equal(), every NaN equal to every NaN), built against the result's type.
        [[nodiscard]] Outcome assertComponentReturn(Command const& command, ComponentRun& run) const
        {
            auto const& field = command.action.field;
            if (command.componentExpected.size() != command.expectedCount)
                return std::unexpected { harnessFailure(
                    std::format("'{}': a core pattern expected of a component function", field)) };
            auto const results = performComponent(command, run);
            if (!results)
                return std::unexpected { results.error() };
            auto const* type = results->function.type();
            auto const* arena = results->function.types();
            if (type == nullptr || arena == nullptr)
                return std::unexpected { harnessFailure("the component store is gone") };
            auto resultTypes = std::vector<component::types::TypeId> {};
            if (type->result)
                resultTypes.push_back(*type->result);
            auto const expected = componentValuesOf(command.componentExpected,
                                                    *arena,
                                                    resultTypes,
                                                    std::make_shared<component::canonical::LiveBytesBudget>(
                                                        _componentConfig.limits.maxLiveValueBytes));
            if (!expected)
                return std::unexpected { harnessFailure(
                    std::format("'{}': {}", field, expected.error().message)) };
            auto const& actual = results->values;
            for (auto const index: std::views::iota(std::size_t { 0 }, actual.rootCount()))
                if (!component::canonical::equal(expected->root(index), actual.root(index)))
                    return std::unexpected { harnessFailure(
                        std::format("'{}': expected {}, got {}",
                                    field,
                                    component::canonical::toText(*arena, expected->root(index)),
                                    component::canonical::toText(*arena, actual.root(index)))) };
            return {};
        }

        /// What a thread may see of a module of this agent's: its exports, which must all be shared
        /// memories (the threads proposal's interpreter refuses to share any other).
        [[nodiscard]] std::expected<std::shared_ptr<SharedInstance const>, std::string> sharedInstanceOf(
            std::string const& name) const
        {
            auto const found = _named.find(name);
            if (found == _named.end())
                return std::unexpected { std::format("no module named {} to share", name) };
            if (!found->second)
                return std::unexpected { std::format(
                    "module {} cannot be shared: {}", name, describeFailure(found->second.error())) };
            auto const& target = *found->second;
            // A module shared with this agent is shared on as it is.
            if (auto const* shared = std::get_if<std::shared_ptr<SharedInstance const>>(&target))
                return *shared;
            // A component lives in a store of its own, which no thread reaches.
            if (!std::holds_alternative<uint32_t>(target))
                return std::unexpected { std::format("module {} is not sharable", name) };
            auto const& exports = _store.moduleInstance(std::get<uint32_t>(target)).exports;
            auto const sharable = [&](auto const& entry) {
                auto const& [exportName, value] = entry;
                return value.kind == ExternKind::Memory
                       && _store.memory(value.address).type.sharing == binary::Sharing::Shared;
            };
            if (!std::ranges::all_of(exports, sharable))
                return std::unexpected { std::format("module {} is not sharable", name) };
            auto memories =
                std::vector<std::pair<std::string, std::shared_ptr<runtime::SharedLinearMemory>>> {};
            for (auto const& [exportName, value]: exports)
                memories.emplace_back(exportName, _store.memory(value.address).shared());
            return std::make_shared<SharedInstance const>(SharedInstance { .memories = std::move(memories) });
        }

        /// A module a Thread command shares, resolved: its name, its instance, and its core definition.
        struct Share
        {
            std::string name;                               ///< As the command names it.
            std::shared_ptr<SharedInstance const> instance; ///< Its shared memories.
            std::optional<CoreDefinition> definition;       ///< A core module's; none else.
        };

        /// The modules the Thread command at @p ordinal shares, or why one cannot be.
        [[nodiscard]] std::expected<std::vector<Share>, std::string> sharesOf(std::size_t ordinal)
        {
            auto shares = std::vector<Share> {};
            for (auto const& name: _context.commands[ordinal].thread.sharedModules)
            {
                auto shared = sharedInstanceOf(name);
                if (!shared)
                    return std::unexpected { shared.error() };
                // Only a core module's definition is shared: a component's is of this agent's engine.
                auto const definition = _definitions.find(name);
                auto const* const module = definition == _definitions.end() || !definition->second
                                               ? nullptr
                                               : std::get_if<CoreDefinition>(&*definition->second);
                shares.push_back(
                    Share { .name = name,
                            .instance = std::move(*shared),
                            .definition = module == nullptr ? std::nullopt : std::optional { *module } });
            }
            return shares;
        }

        /// The agent of the Thread command at @p ordinal, sharing @p shares, and its ThreadRun, which no
        /// thread runs yet; @p finished is set when the agent finished.
        [[nodiscard]] ThreadRun threadRunOf(std::size_t ordinal,
                                            std::vector<Share> const& shares,
                                            isoline::testing::InterleavingScheduler* scheduler,
                                            std::promise<void>& finished)
        {
            auto agent = std::make_unique<Agent>(_context, ordinal, scheduler);
            for (auto const& share: shares)
                agent->share(share.name, share.instance, share.definition);
            auto const interrupter = agent->interrupter();
            return ThreadRun { .ordinal = ordinal,
                               .agent = std::move(agent),
                               .interrupter = interrupter,
                               .finished = finished.get_future(),
                               .thread = {},
                               .batch = nullptr,
                               .grace = _context.options.interruptGrace
                                        + _context.options.nestedGraceSlack
                                              * static_cast<std::chrono::milliseconds::rep>(
                                                  nestingBelow(_context.commands, ordinal)) };
        }

        /// Runs @p agent's commands [first, end) on a stack of its own (Agent::stackBytes()), which holds as
        /// many nested invocations as the store admits: a std::thread's size cannot be chosen, and a
        /// platform's default (512 KiB for a macOS secondary thread) is smaller than a debug build's row.
        /// The calling thread only waits for it.
        /// @return The harness's exception (never the guest's: an abrupt end is a failure), which reaches
        ///         the agent that joins the thread; null when none was thrown.
        [[nodiscard]] static std::exception_ptr runOnAgentStack(Agent& agent,
                                                                std::size_t first,
                                                                std::size_t end)
        {
            auto thrown = std::exception_ptr {};
            auto const ran = runtime::testing::runOnSmallStack(agent.stackBytes(), [&] {
                try
                {
                    agent.run(first, end);
                }
                catch (...)
                {
                    thrown = std::current_exception();
                }
            });
            if (!ran)
                thrown = std::make_exception_ptr(
                    std::runtime_error { "no thread of the host-stack row's stack size could start" });
            return thrown;
        }

        /// Sets @p finished: to @p thrown, if anything was.
        static void settle(std::promise<void>& finished, std::exception_ptr const& thrown)
        {
            if (thrown)
                finished.set_exception(thrown);
            else
                finished.set_value();
        }

        /// Starts the thread of the Thread command at @p ordinal: an agent of its own, sharing the modules it
        /// names, running its commands on a std::thread.
        [[nodiscard]] ThreadOutcome startThread(std::size_t ordinal)
        {
            auto const shares = sharesOf(ordinal);
            if (!shares)
                return std::unexpected { shares.error() };
            auto finished = std::promise<void> {};
            auto run = threadRunOf(ordinal, *shares, nullptr, finished);
            auto const first = ordinal + 1;
            auto const end = first + _context.commands[ordinal].thread.commands;
            run.thread = std::thread {
                [agent = run.agent.get(), first, end, finished = std::move(finished)]() mutable {
                    settle(finished, runOnAgentStack(*agent, first, end));
                }
            };
            _threads.push_back(std::move(run));
            _latestThread = _threads.size() - 1;
            return {};
        }

        /// Under ThreadSchedule::Interleaved: starts the Thread command at @p ordinal and every one right
        /// after it among this agent's commands as one batch, whose agents one InterleavingScheduler
        /// serializes, seeded by ScriptOptions::scheduleSeed and the batch's first ordinal. A command that
        /// cannot start fails alone. A batch's agents run beside this one, which is none of them.
        /// @return The ordinal of the first command after the batch.
        [[nodiscard]] std::size_t startBatch(std::size_t ordinal)
        {
            auto members = std::vector<std::pair<std::size_t, std::vector<Share>>> {};
            auto next = ordinal;
            while (next < _end && _context.commands[next].kind == CommandKind::Thread)
            {
                if (auto shares = sharesOf(next))
                    members.emplace_back(next, std::move(*shares));
                else
                    refuseThread(next, shares.error());
                next += 1 + _context.commands[next].thread.commands;
            }
            if (members.empty())
                return next;
            auto const seed = _context.options.scheduleSeed ^ (uint64_t { ordinal } * 0x9E37'79B9'7F4A'7C15);
            auto batch = std::make_shared<ScheduledBatch>(seed, static_cast<uint32_t>(members.size()));
            auto longestGrace = std::chrono::milliseconds {};
            for (auto const& [member, shares]: members)
            {
                auto finished = std::make_shared<std::promise<void>>();
                auto run = threadRunOf(member, shares, &batch->scheduler, *finished);
                run.batch = batch;
                longestGrace = std::max(longestGrace, run.grace);
                auto const first = member + 1;
                auto const end = first + _context.commands[member].thread.commands;
                batch->programs.push_back(
                    isoline::testing::AgentProgram { [agent = run.agent.get(), first, end, finished, seed](
                                                         isoline::testing::InterleavingScheduler& scheduler) {
                        scheduler.enlist(agent->interrupter());
                        auto thrown = runOnAgentStack(*agent, first, end);
                        if (auto const failure = scheduler.failure(); failure && !thrown)
                            thrown = std::make_exception_ptr(std::runtime_error {
                                std::format("the interleaving scheduler (seed {}) ended the run: {}",
                                            seed,
                                            isoline::testing::describe(*failure)) });
                        settle(*finished, thrown);
                        return isoline::testing::AgentObservation {};
                    } });
                verdictOf(member) = Verdict::Passed;
                _threads.push_back(std::move(run));
                _latestThread = _threads.size() - 1;
            }
            // The scheduler's own deadline is a backstop beside the joins' (ScriptOptions::waitDeadline): a
            // run it ends early fails its threads' Waits too, through their promises.
            auto const deadline = _context.options.waitDeadline + longestGrace;
            batch->host = std::thread { [batch = batch.get(), deadline] {
                [[maybe_unused]] auto const ran = batch->scheduler.run(batch->programs, deadline);
            } };
            return next;
        }

        /// Joins @p run by @p deadline. One that is still running then, or that this agent is interrupted
        /// while waiting for, is interrupted together with @p stragglers, and joined once its guest code
        /// trapped. One that has not ended its grace (ThreadRun::grace) after the deadline, or after this
        /// agent's own interrupt, is stuck: the run aborts (abandon()).
        /// @param run The thread.
        /// @param deadline When it must have ended.
        /// @param stragglers The threads interrupted with it, itself among them: a Wait's thread alone, every
        ///                   thread left to join at the end of an agent's commands, which so share one grace.
        /// @return Nothing when it ended by the deadline, else why not: the deadline passed, this agent was
        ///         interrupted, or the harness threw on the thread (an exception that ended it). A thread
        ///         joined already passes.
        [[nodiscard]] ThreadOutcome join(ThreadRun& run,
                                         std::chrono::steady_clock::time_point deadline,
                                         std::span<ThreadRun> stragglers)
        {
            // Joined already: its agent is gone.
            if (!run.agent)
                return {};
            while (run.interruption == Interruption::None
                   && run.finished.wait_for(WaitSlice) != std::future_status::ready)
            {
                auto const interrupted = interrupter()->state() == runtime::InterruptState::Interrupted;
                auto const now = std::chrono::steady_clock::now();
                if (now < deadline && !interrupted)
                    continue;
                // Interrupting its store makes its guest code trap at the next poll, and its own waits
                // interrupt their threads in turn (WaitSlice), so it ends promptly. Those still running
                // are interrupted together, at once, and share one grace.
                for (auto& straggler: stragglers)
                {
                    if (!straggler.agent || straggler.interruption != Interruption::None
                        || straggler.finished.wait_for(std::chrono::seconds { 0 })
                               == std::future_status::ready)
                        continue;
                    straggler.interruption = interrupted ? Interruption::Agent : Interruption::Deadline;
                    straggler.graceEnd = std::min(now, deadline) + straggler.grace;
                    straggler.interrupter->interrupt();
                }
            }
            if (run.interruption != Interruption::None
                && run.finished.wait_until(run.graceEnd) != std::future_status::ready)
                abandon(run);
            auto outcome = interruptionOutcome(run.interruption);
            if (run.thread.joinable())
                run.thread.join();
            run.agent.reset();
            // The last of a batch's threads to be joined joins its host, every agent of it having ended.
            run.batch.reset();
            try
            {
                run.finished.get();
            }
            catch (std::exception const& error)
            {
                outcome = std::unexpected { std::format("the thread ended: {}", error.what()) };
            }
            catch (...)
            {
                outcome =
                    std::unexpected { std::string { "the thread ended: an exception of an unknown type" } };
            }
            return outcome;
        }

        /// What a Wait or a join reports of a thread that was interrupted, or nothing.
        [[nodiscard]] ThreadOutcome interruptionOutcome(Interruption interruption) const
        {
            switch (interruption)
            {
                case Interruption::None: break;
                case Interruption::Deadline:
                    return std::unexpected { std::format(
                        "the thread did not end within {} ms, and was interrupted",
                        _context.options.waitDeadline.count()) };
                case Interruption::Agent:
                    return std::unexpected { std::string {
                        "the thread was interrupted with the agent waiting for it" } };
            }
            return {};
        }

        /// Ends the process over a thread that did not end once interrupted: it is stuck where no poll
        /// reaches it, and it references the run's context, so it can be neither joined nor detached.
        /// @param run The thread, which is reported by its Thread command's line and ordinal.
        [[noreturn]] void abandon(ThreadRun const& run) const
        {
            _context.report(_context.commands[run.ordinal],
                            std::format("the thread of command {} did not end within {} ms of its interrupt; "
                                        "aborting, as a running thread is never detached",
                                        run.ordinal,
                                        run.grace.count()));
            {
                auto const lock = std::scoped_lock { _context.outputMutex };
                _context.output.flush();
            }
            std::abort();
        }

        /// Joins every thread this agent started and did not wait for, by one deadline:
        /// ScriptOptions::waitDeadline from now, for all of them. One that fails to join fails its Thread
        /// command, which this agent ran and no other agent writes the verdict of.
        void joinAll()
        {
            auto const deadline = std::chrono::steady_clock::now() + _context.options.waitDeadline;
            for (auto const index: std::views::iota(std::size_t { 0 }, _threads.size()))
            {
                auto& run = _threads[index];
                auto const joined = join(run, deadline, std::span { _threads }.subspan(index));
                if (joined)
                    continue;
                verdictOf(run.ordinal) = Verdict::Failed;
                _context.report(
                    _context.commands[run.ordinal],
                    std::format("{} (never waited for, joined at the end of its parent's commands)",
                                joined.error()));
            }
        }

        /// The index in _threads of the latest thread named @p name: a thread named again shadows the
        /// earlier one, as a rebinding does in the reference.
        [[nodiscard]] std::optional<std::size_t> threadNamed(std::string_view name) const
        {
            for (auto const index: std::views::iota(std::size_t { 0 }, _threads.size()) | std::views::reverse)
                if (_context.commands[_threads[index].ordinal].thread.name == name)
                    return index;
            return std::nullopt;
        }

        /// `(wait $T)`: joins the thread named, or the latest one started, within the deadline. A thread
        /// joined already passes at once, as the reference's wait on a finished thread does.
        [[nodiscard]] Outcome wait(Command const& command)
        {
            auto const found = command.name ? threadNamed(*command.name) : _latestThread;
            if (!found)
                return std::unexpected { harnessFailure(command.name
                                                            ? std::format("no thread named {}", *command.name)
                                                            : std::string { "no thread to wait for" }) };
            return join(_threads[*found],
                        std::chrono::steady_clock::now() + _context.options.waitDeadline,
                        std::span { &_threads[*found], 1 })
                .transform_error([](std::string const& why) { return harnessFailure(why); });
        }

        /// Why a command whose module is pending (a GC module) skips on the run's engine: the compiled
        /// engine's compiler does not compile GC (compiler::CompilerFeatureTable), which P20b gives it.
        /// @return The skip reason, or nothing on an engine that runs GC modules once P20a's tasks have.
        [[nodiscard]] std::optional<std::string> garbageCollectionDeferral() const
        {
            if (_context.options.engine.row->engine != runtime::ExecutionEngine::Compiled
                || compiler::compiledFeatures().has(Feature::GarbageCollection))
                return std::nullopt;
            return deferralReason(Feature::GarbageCollection);
        }

        /// Why a module of @p feature skips on the compiled engine: `compiler: <feature> deferred to <plan>`,
        /// the plan being its compiler::CompilerFeatureTable row's.
        [[nodiscard]] static std::string deferralReason(Feature feature)
        {
            return std::format("compiler: {} deferred to {}",
                               featureRow(feature).name,
                               compiler::CompilerFeatureTable[std::to_underlying(feature)].plan);
        }

        /// Records that the command in progress is on a module the compiler defers, for @p reason.
        /// @return The failure the command's step reports.
        [[nodiscard]] Failure defer(std::string reason)
        {
            _deferred = reason;
            return harnessFailure(std::move(reason));
        }

        /// A refusal of an engine's code, as a failure report says it.
        [[nodiscard]] static std::string describeRefusal(api::LoadError const& error)
        {
            return std::visit(
                core::Overloaded {
                    [](api::CompileLimitExceeded const& exceeded) {
                        return std::format("{} at function {}",
                                           api::compileLimitRow(exceeded.kind).name,
                                           exceeded.codeIndex);
                    },
                    [](api::CompileRefused const& refused) { return compiler::describe(refused.error); },
                    [](api::EngineUnavailable const& unavailable) {
                        return std::string { api::engineUnavailableRow(unavailable.reason).text };
                    },
                    [](api::HostMemoryExhausted const&) { return std::string { "host memory exhausted" }; },
                    [](auto const&) { return std::string { "an error only loading reports" }; },
                },
                error);
        }

        RunContext const& _context;
        std::optional<std::size_t> _thread;
        isoline::api::EngineConfig _config;        ///< What the engine's code is made under.
        runtime::StoreLimits _limits;              ///< The store's, which its executor is made for.
        execution::ThreadStackBounds _stackBounds; ///< The running thread's stack, as its executor reads it.
        /// Guard mode's engine of the compiled language (boundsEngineOf()); null for explicit checks.
        std::unique_ptr<isoline::api::Engine const> _boundsEngine;
        std::unique_ptr<StopRelay> _stopRelay; ///< Tells ScriptOptions::stops; null where nobody is told.
        std::unique_ptr<runtime::ICodeExecutor> _executor;
        std::unique_ptr<runtime::IMemoryAllocator> _allocator; ///< The store's memories' allocator.
        runtime::Store _plainStore; ///< The store of an agent without a debugger, else empty.
        std::unique_ptr<SteppedStore> _steppedStore; ///< The store of one with a debugger; null without.
        runtime::Store& _store;                      ///< The one of the two the agent uses.
        isoline::api::Engine _engine;
        component::api::EngineCoreModuleLoader _loader;
        component::api::EngineCoreModuleValidator _validator;
        isoline::api::HeapMemoryAllocator _componentAllocator;
        component::api::ComponentConfig _componentConfig;
        component::api::Linker _linker;
        /// What a named component instance defines in the linker: an export's name and its module or
        /// resource type.
        struct NamedDefinition
        {
            std::string name;                                                                ///< The export.
            std::variant<isoline::api::Module, component::api::HostResourceType> definition; ///< Its value.
        };
        /// The named component instances' definitions, by name without its `$`: what the linker holds
        /// beside the spectest's (nameComponent()).
        std::map<std::string, std::vector<NamedDefinition>> _namedComponents;
        /// The current instance, or why there is none: a pending one is the pending refusal, so that the
        /// commands using it are pending too; so with the named instances, registrations and definitions.
        std::expected<Target, Failure> _current = noCurrentModule();
        std::map<std::string, std::expected<Target, Failure>, std::less<>> _named;
        std::map<std::string, std::expected<CoreInstance, Failure>, std::less<>> _registered;
        std::map<std::string, std::expected<Definition, Failure>, std::less<>> _definitions;
        /// The end of the commands it runs: where a batch of Thread commands ends at last.
        std::size_t _end = 0;
        /// The threads it started, in order; a thread named again shadows the earlier one for a Wait.
        std::vector<ThreadRun> _threads;
        std::optional<std::size_t> _latestThread; ///< The index in _threads of the latest one.
        /// Why the command in progress skips: it is on a module the compiler defers; none when it runs.
        std::optional<std::string> _deferred;
        std::optional<std::string> _currentDeferred; ///< Why the current module is deferred, if it is.
        /// The names of deferred instances, and of deferred registered modules, with why each is.
        std::map<std::string, std::string, std::less<>> _deferredNamed;
        std::map<std::string, std::string, std::less<>> _deferredRegistered;
        /// The shared memories of other agents' stores imported into this one, by memory.
        std::map<runtime::SharedLinearMemory const*, runtime::MemAddr> _importedShared;
    };
} // namespace

namespace
{
    /// The memory cap the guard-capped run's layout reserves (runtime::LayoutRow::Capped): Contour's present
    /// one, 32 MiB. Below 4 GiB, so that its code checks the index and leaves only the offset to the guard
    /// (BoundsStrategy::IndexOnly), where Wasmtime parity's elides the check; the store keeps its default
    /// caps.
    constexpr auto CappedReservationBytes = uint64_t { 32 } << 20;

    /// The layout of guard pages of the published row @p row for a run's default store limits.
    [[nodiscard]] runtime::MemoryLayout layoutOf(runtime::LayoutRow row)
    {
        auto const pageSize = platform::SystemVirtualMemory {}.pageSize();
        auto const maxMemoryBytes = row == runtime::LayoutRow::Capped
                                        ? CappedReservationBytes
                                        : runtime::StoreLimits {}.maxMemoryBytes;
        return runtime::layoutOf(row, maxMemoryBytes, pageSize);
    }
} // namespace

std::expected<std::vector<std::byte>, Failure> moduleBytesOf(ModuleSource const& source)
{
    if (!isTextForm(source.form))
    {
        auto const bytes = std::as_bytes(std::span { source.text });
        return std::vector<std::byte> { bytes.begin(), bytes.end() };
    }
    return compileSource(source).transform_error(
        [&](text::TextError const& error) { return textFailure(source, error); });
}

isoline::api::EngineConfig engineConfigOf(FeatureSet const& features,
                                          SpecEngine const& engine,
                                          std::shared_ptr<execution::FaultHandler> faultHandler)
{
    auto config = isoline::api::EngineConfig {};
    config.features = features;
    config.engine = engine.row->engine;
    config.dispatch = engine.dispatch;
    config.debugCode = engine.debugCode;
    config.mode = engine.mode;
    config.cpuFeatures = execution::HostCpuFeatureProbe {}.features();
    // The runner makes code through the engine's row itself (instantiateModule()), not through an
    // api::Engine, whose constructor would build the system's code memory.
    if (config.engine == runtime::ExecutionEngine::Compiled)
        config.codeMemory = execution::testing::sharedSystemCodeMemory();
    if (auto const rule = execution::hostFrameRule();
        rule && engine.mode == runtime::ExecutionMode::Deterministic)
        // The wide rate (P5b Decision D5), so that the SIMD files are not refused NativeGrantBelowRequired
        // in Deterministic mode once they compile.
        config.nativeStackBytes = execution::requiredNativeStack(
            *rule, runtime::StoreLimits {}, compiler::machine::WideValues::Yes);
    if (engine.guardPages)
        config.guardPages = isoline::api::GuardPageMode { .layout = layoutOf(*engine.guardPages),
                                                          .faultHandler = std::move(faultHandler) };
    return config;
}

ScriptRunner::ScriptRunner(ScriptOptions options, std::ostream& output, IAgentObserver& observer):
    _options { std::move(options) }, _output { &output }, _observer { &observer }
{
}

std::vector<Verdict> ScriptRunner::run(std::span<Command const> commands,
                                       Oracle const& oracle,
                                       std::string_view location) const
{
    auto verdicts = std::vector<Verdict>(commands.size(), Verdict::Failed);
    auto outputMutex = std::mutex {};
    auto const context = RunContext { .commands = commands,
                                      .oracle = oracle,
                                      .options = _options,
                                      .location = location,
                                      .output = *_output,
                                      .outputMutex = outputMutex,
                                      .observer = *_observer,
                                      .verdicts = verdicts };
    {
        auto agent = Agent { context, std::nullopt, nullptr };
        agent.run(0, commands.size());
    }
    return verdicts;
}

} // namespace isoline::spectest
