// SPDX-License-Identifier: Apache-2.0
#include "DifferentialRunner.hpp"

#include <core/Assert.hpp>
#include <core/Utils.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <format>
#include <iterator>
#include <memory>
#include <memory_resource>
#include <mutex>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

#include "Arguments.hpp"
#include "Comparison.hpp"
#include "Corpus.hpp"
#include "Observation.hpp"
#include "RecordingHost.hpp"
#include "StateTrace.hpp"
#include "StopRelay.hpp"
#include "TypedInvocation.hpp"
#include "WorkBudget.hpp"
#include <isoline/Features.hpp>
#include <isoline/HostTarget.hpp>
#include <isoline/api/ExecutionEngines.hpp>
#include <isoline/binary/AtomicAccess.hpp>
#include <isoline/binary/DecodeLimits.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/compiler/BoundsMode.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/CompileLimits.hpp>
#include <isoline/compiler/CompiledCode.hpp>
#include <isoline/compiler/Compiler.hpp>
#include <isoline/compiler/FeatureSupport.hpp>
#include <isoline/compiler/arm64/RelaxedChoices.hpp>
#include <isoline/compiler/machine/TargetTable.hpp>
#include <isoline/compiler/x86_64/RelaxedChoices.hpp>
#include <isoline/execution/CodeMemory.hpp>
#include <isoline/execution/CompiledExecutor.hpp>
#include <isoline/execution/CompiledModuleCode.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/execution/FaultHandler.hpp>
#include <isoline/execution/StackBounds.hpp>
#include <isoline/execution/testing/FaultHandlerAccess.hpp>
#include <isoline/execution/testing/SystemCodeMemory.hpp>
#include <isoline/interpreter/Dispatch.hpp>
#include <isoline/interpreter/Interpreter.hpp>
#include <isoline/interpreter/Lowering.hpp>
#include <isoline/numerics/RelaxedResults.hpp>
#include <isoline/platform/FaultInterception.hpp>
#include <isoline/platform/VirtualMemory.hpp>
#include <isoline/reference/ReferenceInterpreter.hpp>
#include <isoline/runtime/CountingArena.hpp>
#include <isoline/runtime/DebugCode.hpp>
#include <isoline/runtime/DebugHook.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Instantiate.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/runtime/ReservedMemoryAllocator.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/testing/DispatchRows.hpp>
#include <isoline/runtime/testing/SmallStackThread.hpp>
#include <isoline/validate/ValidatedModule.hpp>
#include <isoline/validate/ValidationError.hpp>
#include <isoline/validate/Validator.hpp>

namespace isoline::differential
{

namespace
{
    /// The name an interpreter participant has under each dispatch: string literals, which a Participant's
    /// name views.
    struct InterpreterParticipantName
    {
        interpreter::Dispatch dispatch; ///< The dispatch.
        std::string_view name;          ///< The participant's name.
    };
    constexpr auto DebugCodeParticipantNames = std::to_array<InterpreterParticipantName>({
        { .dispatch = interpreter::Dispatch::Switch, .name = "interpreter.debug.switch" },
        { .dispatch = interpreter::Dispatch::Threaded, .name = "interpreter.debug.threaded" },
        { .dispatch = interpreter::Dispatch::TailCall, .name = "interpreter.debug.tailcall" },
    });

    constexpr auto InterpreterParticipantNames = std::to_array<InterpreterParticipantName>({
        { .dispatch = interpreter::Dispatch::Switch, .name = "interpreter.switch" },
        { .dispatch = interpreter::Dispatch::Threaded, .name = "interpreter.threaded" },
        { .dispatch = interpreter::Dispatch::TailCall, .name = "interpreter.tailcall" },
    });

    /// The name a compiled participant has in each mode: string literals, which a Participant's name views.
    struct CompiledParticipantName
    {
        runtime::ExecutionMode mode; ///< The mode.
        std::string_view name;       ///< The participant's name.
    };
    constexpr auto TypedParticipantNames = std::to_array<CompiledParticipantName>({
        { .mode = runtime::ExecutionMode::Deterministic, .name = "compiled.deterministic.typed" },
        { .mode = runtime::ExecutionMode::Production, .name = "compiled.production.typed" },
    });
    constexpr auto CompiledParticipantNames = std::to_array<CompiledParticipantName>({
        { .mode = runtime::ExecutionMode::Deterministic, .name = "compiled.deterministic" },
        { .mode = runtime::ExecutionMode::Production, .name = "compiled.production" },
    });

    /// The name of the compiled participant on guard pages in each mode and published layout.
    struct CompiledGuardParticipantName
    {
        runtime::ExecutionMode mode; ///< The mode.
        runtime::LayoutRow layout;   ///< The published layout its code relies on.
        std::string_view name;       ///< The participant's name.
    };
    constexpr auto CompiledGuardParticipantNames = std::to_array<CompiledGuardParticipantName>({
        { .mode = runtime::ExecutionMode::Deterministic,
          .layout = runtime::LayoutRow::WasmtimeParity,
          .name = "compiled.deterministic.guard.wasmtime-parity" },
        { .mode = runtime::ExecutionMode::Deterministic,
          .layout = runtime::LayoutRow::Capped,
          .name = "compiled.deterministic.guard.capped" },
        { .mode = runtime::ExecutionMode::Production,
          .layout = runtime::LayoutRow::WasmtimeParity,
          .name = "compiled.production.guard.wasmtime-parity" },
        { .mode = runtime::ExecutionMode::Production,
          .layout = runtime::LayoutRow::Capped,
          .name = "compiled.production.guard.capped" },
    });
    static_assert(
        [] {
            for (auto const& participant: CompiledParticipantNames)
                for (auto const& layout: runtime::MemoryLayoutTable)
                    if (std::ranges::count_if(CompiledGuardParticipantNames,
                                              [&](auto const& row) {
                                                  return row.mode == participant.mode
                                                         && row.layout == layout.row;
                                              })
                        != 1)
                        return false;
            return CompiledGuardParticipantNames.size()
                   == CompiledParticipantNames.size() * runtime::MemoryLayoutTable.size();
        }(),
        "CompiledGuardParticipantNames names each mode on each published layout once");

    /// What a compiled participant's thread holds above its grant: the harness's frames over the entry.
    constexpr auto CompiledThreadMarginBytes = std::size_t { 1 } << 20;

    /// The export name of the instantiation's own observation.
    constexpr auto InstantiationName = std::string_view { "(instantiation)" };

    [[nodiscard]] std::string_view nameOf(ObservationMode mode) noexcept
    {
        return mode == ObservationMode::Observed ? "observed" : "unobserved";
    }

    /// Whether a call is the one the InterruptionPlan interrupts.
    enum class CallKind : uint8_t
    {
        Complete,    ///< Runs as far as it goes on its own.
        Interrupted, ///< The planned call: interrupted at the plan's poll.
    };

    /// Counts the polls of each call, and raises the store's interrupt at the planned poll of the planned
    /// call, counting the polls of a collection's work (PollSite::Collection) apart: how many a call takes
    /// depends on the collector (the stress lane's collects at every safepoint), so the interrupt lands at
    /// the same point of the call on either collector.
    class CallObserver final: public runtime::IPollObserver
    {
      public:
        explicit CallObserver(InterruptionPlan plan) noexcept: _plan { plan } {}

        /// Wires the store's interrupter, which exists only once the store does: the one call after
        /// construction that the store and its observer, which know each other, need.
        void attach(std::shared_ptr<runtime::Interrupter> interrupter) noexcept
        {
            _interrupter = std::move(interrupter);
        }

        /// Starts counting a call afresh.
        /// @param kind Whether it is the call to interrupt.
        void beginCall(CallKind kind) noexcept
        {
            _polls = {};
            _pollsOfCall = 0;
            _kind = kind;
        }

        /// The polls of each site since beginCall().
        [[nodiscard]] std::array<uint64_t, runtime::PollSiteTable.size()> const& polls() const noexcept
        {
            return _polls;
        }

        void onPoll(runtime::PollSite site) noexcept override
        {
            ++_polls[std::to_underlying(site)];
            if (site == runtime::PollSite::Collection)
                return;
            ++_pollsOfCall;
            if (_kind == CallKind::Interrupted && _plan.interruptAtPoll == _pollsOfCall && _interrupter)
                _interrupter->interrupt();
        }

      private:
        InterruptionPlan _plan;
        std::shared_ptr<runtime::Interrupter> _interrupter;
        std::array<uint64_t, runtime::PollSiteTable.size()> _polls {};
        uint64_t _pollsOfCall = 0;
        CallKind _kind = CallKind::Complete;
    };

    /// Each memory's bytes after one call: what a memory divergence is diffed from.
    using MemoryBytes = std::vector<std::vector<std::byte>>;

    /// Reads what an Observation holds of the store after a call: the memories, globals, tables and segments
    /// of every one of @p instances, and what the store charges and holds.
    void readState(runtime::Store const& store,
                   std::span<LinkedInstance const> instances,
                   runtime::GrowthRecord const& growth,
                   Observation& observation)
    {
        observation.steps = store.used(runtime::Limit::Steps);
        observation.growth = growth;
        observation.chargedStackValues = store.chargedStackValues();
        // Every table's, not only the instance's: a slot's row is what call_indirect jumps through.
        for (auto const table:
             std::views::iota(runtime::TableAddr { 0 }, static_cast<runtime::TableAddr>(store.tableCount())))
            observation.staleSlots += static_cast<uint64_t>(
                std::ranges::count_if(store.table(table).slots(), [&store](runtime::RefSlot const& slot) {
                    return slot != store.slotOf(slot.ref());
                }));
        // Every address an exception can have is below the store's limit of them.
        for (auto const address: std::views::iota(
                 runtime::ExnAddr { 0 }, static_cast<runtime::ExnAddr>(store.limits().maxExceptions)))
        {
            if (!store.isLiveException(address))
                continue;
            auto const& exception = store.exception(address);
            observation.exceptions.push_back(
                LiveException { .address = address, .tag = exception.tag, .payload = exception.payload });
        }
        if (auto const* abrupt = std::get_if<runtime::Abrupt>(&observation.outcome))
        {
            if (auto const* thrown = std::get_if<runtime::Thrown>(abrupt))
            {
                auto const& exception = store.exception(thrown->exception);
                observation.thrown = ThrownException { .tag = exception.tag, .payload = exception.payload };
            }
        }
        auto const stateOf = [](auto const& segment) {
            return segment.has_value() ? SegmentState::Live : SegmentState::Dropped;
        };
        for (auto const& linked: instances)
        {
            auto const& module = store.moduleInstance(linked.instance);
            for (auto const memory: module.memories)
                observation.memoryHashes.push_back(memoryDigest(store.memory(memory).bytes()));
            for (auto const global: module.globals)
                observation.globals.push_back(store.global(global).value());
            for (auto const table: module.tables)
            {
                auto const elements =
                    store.table(table).slots() | std::views::transform(&runtime::RefSlot::ref);
                observation.tables.emplace_back(elements.begin(), elements.end());
            }
            for (auto const& segment: module.data)
                observation.segments.data.push_back(stateOf(segment));
            for (auto const& segment: module.elements)
                observation.segments.elements.push_back(stateOf(segment));
        }
    }

    /// Names @p observation's exceptions by content (ExceptionNaming::ByContent): each by its position, from
    /// 1, in the order the outcome, the globals, the tables and the thrown payload first name it, then the
    /// other live ones ordered by tag and payload. Which garbage exceptions the arena still holds depends on
    /// when collections ran, so the live ones are a collector-dependent field (CollectorDependence).
    void nameExceptionsByContent(Observation& observation)
    {
        std::ranges::stable_sort(
            observation.exceptions, [](LiveException const& left, LiveException const& right) {
                return std::pair { left.tag, describe(std::span<runtime::Value const> { left.payload }) }
                       < std::pair { right.tag, describe(std::span<runtime::Value const> { right.payload }) };
            });
        auto positions = std::unordered_map<runtime::ExnAddr, runtime::ExnAddr> {};
        auto const positionOf = [&positions](runtime::ExnAddr address) {
            return positions.try_emplace(address, static_cast<runtime::ExnAddr>(positions.size() + 1))
                .first->second;
        };
        auto const renameAll = [&](std::vector<runtime::Value>& values) {
            for (auto& value: values)
                if (auto* reference = std::get_if<runtime::Ref>(&value);
                    reference != nullptr && reference->kind == runtime::RefKind::Exn)
                    reference->address = positionOf(reference->address);
        };
        if (auto* abrupt = std::get_if<runtime::Abrupt>(&observation.outcome))
            if (auto* thrown = std::get_if<runtime::Thrown>(abrupt))
                thrown->exception = positionOf(thrown->exception);
        if (auto* results = std::get_if<std::vector<runtime::Value>>(&observation.outcome))
            renameAll(*results);
        renameAll(observation.globals);
        for (auto& table: observation.tables)
            for (auto& element: table)
                if (element.kind == runtime::RefKind::Exn)
                    element.address = positionOf(element.address);
        if (observation.thrown)
            renameAll(observation.thrown->payload);
        for (auto& exception: observation.exceptions)
            exception.address = positionOf(exception.address);
        for (auto& exception: observation.exceptions)
            renameAll(exception.payload);
    }

    /// The GC part of an Observation, after readState(): the bytes the heap holds, and every struct and array
    /// the outcome, the globals, the tables and the exceptions refer to, each observed (observeReference())
    /// and named by its position in Observation::references, from 1, in place of its heap offset. A
    /// collection an interrupted call paused is completed first, as any next heap access completes it (D7).
    void observeHeap(runtime::Store& store, Observation& observation, ExceptionNaming naming)
    {
        if (store.isCollectionPaused())
        {
            [[maybe_unused]] auto const completed =
                store.completePausedCollection(garbagecollection::PollMode::None);
        }
        observation.gcLiveBytes = store.heap().usedBytes();
        auto positions = std::unordered_map<uint32_t, uint32_t> {};
        auto const rename = [&](runtime::Ref& reference) {
            if (reference.kind != runtime::RefKind::Struct && reference.kind != runtime::RefKind::Array)
                return;
            auto const [at, added] =
                positions.try_emplace(reference.address, static_cast<uint32_t>(positions.size() + 1));
            if (added)
                observation.references.push_back(observeReference(store, reference));
            reference.address = at->second;
        };
        auto const renameAll = [&](std::vector<runtime::Value>& values) {
            for (auto& value: values)
                if (auto* reference = std::get_if<runtime::Ref>(&value))
                    rename(*reference);
        };
        if (auto* results = std::get_if<std::vector<runtime::Value>>(&observation.outcome))
            renameAll(*results);
        renameAll(observation.globals);
        for (auto& table: observation.tables)
            for (auto& element: table)
                rename(element);
        for (auto& exception: observation.exceptions)
            renameAll(exception.payload);
        if (observation.thrown)
            renameAll(observation.thrown->payload);
        if (naming == ExceptionNaming::ByContent)
            nameExceptionsByContent(observation);
    }

    /// The memories of every one of @p instances, in the order readState() reads them.
    [[nodiscard]] std::vector<runtime::MemAddr> memoriesOf(runtime::Store const& store,
                                                           std::span<LinkedInstance const> instances)
    {
        auto memories = std::vector<runtime::MemAddr> {};
        for (auto const& linked: instances)
            std::ranges::copy(store.moduleInstance(linked.instance).memories, std::back_inserter(memories));
        return memories;
    }

    /// Each of @p memories, copied.
    [[nodiscard]] MemoryBytes memoryBytesOf(runtime::Store const& store,
                                            std::span<runtime::MemAddr const> memories)
    {
        auto bytes = MemoryBytes {};
        for (auto const memory: memories)
        {
            auto const view = store.memory(memory).bytes();
            bytes.emplace_back(view.begin(), view.end());
        }
        return bytes;
    }

    /// The size of the instance's memory 0, which the arguments aim near.
    [[nodiscard]] ArgumentContext contextOf(runtime::Store const& store, uint32_t instance)
    {
        auto const& module = store.moduleInstance(instance);
        if (module.memories.empty())
            return {};
        return ArgumentContext { .memoryBytes = store.memory(module.memories.front()).bytes().size() };
    }

    /// What observing a participant may also keep: the memories after one call (FieldDifference::call's
    /// numbering), for diffing a memory divergence.
    struct Capture
    {
        std::size_t call = 0; ///< The call.
        MemoryBytes bytes;    ///< Its memories, once observed.
        /// What the participant's executor told of float stores, when it tells (a reference interpreter
        /// observed by it); null otherwise.
        FloatStoreWords const* floatStores = nullptr;
        /// Told of every stop in place of the participant's own trace, when it is traced; null otherwise.
        spectest::IStopObserver* stops = nullptr;
        FloatWordTags
            floatWords {}; ///< Which bytes of its memories float stores wrote last, from floatStores.
    };

    /// Keeps what @p capture asks for of @p store's @p instances: their memories, and which of their bytes
    /// float stores wrote last.
    void keep(Capture& capture, runtime::Store const& store, std::span<LinkedInstance const> instances)
    {
        auto const memories = memoriesOf(store, instances);
        capture.bytes = memoryBytesOf(store, memories);
        if (capture.floatStores == nullptr)
            return;
        auto sizes = std::vector<std::size_t> {};
        for (auto const& bytes: capture.bytes)
            sizes.push_back(bytes.size());
        capture.floatWords = capture.floatStores->tagsOf(memories, sizes);
    }

    /// What one participant observed of a run's modules, or why it did not lower them.
    using ObservationOutcome = std::expected<ModuleObservation, LoweringRefusal>;

    /// Which states of a traced participant are compared: every one of the first of a run, and every 64th
    /// from there on, as a generated module may run FuzzInstructionBudget's millions of instructions a call.
    constexpr auto ParticipantTraceOptions = spectest::TraceOptions { .sample = 64, .whole = 4'096 };

    /// A participant's store, and what traces its guest where it is traced.
    struct ParticipantStore
    {
        /// @param limits The store's limits.
        /// @param services Its services, but for the debug hook.
        /// @param stops Told of every stop; null for a participant that is not traced.
        ParticipantStore(runtime::StoreLimits const& limits,
                         runtime::StoreServices services,
                         spectest::IStopObserver* stops):
            relay { stops == nullptr ? nullptr : std::make_unique<spectest::StopRelay>(*stops, store) },
            store { limits, withHook(std::move(services), relay.get()) }
        {
        }

        std::unique_ptr<spectest::StopRelay> relay; ///< Null for one that is not traced.
        runtime::Store store;                       ///< The store.

      private:
        [[nodiscard]] static runtime::StoreServices withHook(runtime::StoreServices services,
                                                             runtime::IDebugHook* hook) noexcept
        {
            services.debugHook = hook;
            return services;
        }
    };

    /// Whether an observed run of @p modules would count other polls for one of @p participants than for the
    /// others: debug code, whose participants are the traced ones, takes no Atomic poll. No participant is
    /// observed then, so that they all make the same calls.
    [[nodiscard]] bool lacksPolls(std::span<Participant const> participants,
                                  std::span<LoadedModule const> modules)
    {
        auto const isTraced = [](Participant const& participant) {
            return static_cast<bool>(participant.makeTracedExecutor);
        };
        return std::ranges::any_of(participants, isTraced)
               && std::ranges::any_of(modules, [](LoadedModule const& loaded) {
                      return std::ranges::any_of(
                          loaded.module->module().code, [](binary::Function const& function) {
                              return std::ranges::any_of(
                                  function.body, &binary::pollsAtomic, &binary::Instruction::opcode);
                          });
                  });
    }

    /// The code a participant runs a run's modules with, one per module; or why it did not lower one.
    using LoweredModules =
        std::expected<std::vector<std::shared_ptr<runtime::ModuleCode const>>, LoweringRefusal>;

    /// @p modules as @p participant lowers each for @p lane. A module it refuses is a finding whatever it
    /// defers of another, so LoweringRefusal::Refused of any is the run's.
    [[nodiscard]] LoweredModules lowerModules(Participant const& participant,
                                              std::span<LoadedModule const> modules,
                                              Lane lane)
    {
        auto lowered = LoweredModules {};
        for (auto const& linked: modules)
        {
            auto code = participant.lowerModule(linked.module, modeOf(lane));
            if (code && lowered)
                lowered->push_back(std::move(*code));
            else if (!code && (lowered || code.error() == LoweringRefusal::Refused))
                lowered = std::unexpected { code.error() };
        }
        return lowered;
    }

    /// How an observation names @p entry of the module @p module: by its own name where the module runs
    /// alone, `<module>.<entry>` where it is linked.
    [[nodiscard]] std::string qualifiedName(std::string_view module, std::string_view entry)
    {
        return module.empty() ? std::string { entry } : std::format("{}.{}", module, entry);
    }

    /// How a RecordingHost makes the imports of @p modules: typed for one run in two
    /// (docs/design/typed-host-functions.md), by the modules' shape, so that both host-call paths are fuzzed;
    /// every participant of a run makes them alike.
    [[nodiscard]] ImportForm importFormOf(std::span<LoadedModule const> modules)
    {
        auto entities = std::size_t { 0 };
        for (auto const& linked: modules)
            entities += linked.module->module().types.size() + linked.module->module().functions.size();
        return entities % 2 == 0 ? ImportForm::Typed : ImportForm::Generic;
    }

    /// A function export of a run's instances.
    struct ExportedFunction
    {
        std::string name;               ///< Its qualifiedName().
        runtime::FuncAddr function = 0; ///< The function.
        uint32_t instance = 0;          ///< The instance that exports it.
    };

    /// Every function @p instances export, in instantiation and export order.
    [[nodiscard]] std::vector<ExportedFunction> exportedFunctions(runtime::Store const& store,
                                                                  std::span<LinkedInstance const> instances)
    {
        auto functions = std::vector<ExportedFunction> {};
        for (auto const& linked: instances)
            for (auto const& [name, value]: store.moduleInstance(linked.instance).exports)
                if (value.kind == binary::ExternKind::Func)
                    functions.push_back(ExportedFunction { .name = qualifiedName(linked.name, name),
                                                           .function = value.address,
                                                           .instance = linked.instance });
        return functions;
    }

    /// Everything one participant does with the modules of a run, @p lowered as the participant lowered them
    /// for the lane, in one observation mode, on the calling thread. The modules are instantiated in their
    /// order, up to the first that does not instantiate; then the exports of every instance there is are
    /// called: those of a module before one that failed too, which the failed one may have written functions
    /// into the table of.
    [[nodiscard]] ObservationOutcome observeHere(Participant const& participant,
                                                 std::span<LoadedModule const> modules,
                                                 LoweredModules const& lowered,
                                                 ObservationMode mode,
                                                 runtime::StoreLimits const& limits,
                                                 InterruptionPlan const& interruptions,
                                                 std::span<std::byte const> argumentSeed,
                                                 ArgumentFloats floats,
                                                 Capture* capture)
    {
        if (!lowered)
            return std::unexpected { lowered.error() };
        auto const isTraced = static_cast<bool>(participant.makeTracedExecutor);

        // A guard-page participant's memories reserved with its layout, which its code relies on; every other
        // one's on the heap. The Capped layout reserves the memory cap it was laid out for, so a store may
        // not hold more.
        auto heap = runtime::HeapMemoryAllocator {};
        auto virtualMemory = platform::SystemVirtualMemory {};
        auto reserved = std::optional<runtime::ReservedMemoryAllocator> {};
        if (participant.guardPageLayout)
        {
            Require(limits.maxMemoryBytes <= participant.guardPageLayout->reservationBytes);
            reserved.emplace(virtualMemory, *participant.guardPageLayout);
        }
        auto& allocator = reserved ? static_cast<runtime::IMemoryAllocator&>(*reserved) : heap;
        auto observer = CallObserver { interruptions };
        auto trace = spectest::StateTrace { ParticipantTraceOptions };
        auto* const stops = capture != nullptr && capture->stops != nullptr ? capture->stops : &trace;
        auto ownStore = ParticipantStore {
            limits,
            runtime::StoreServices {
                .allocator = allocator,
                .guardPageLayout = participant.guardPageLayout,
                .pollObserver = mode == ObservationMode::Observed ? &observer : nullptr,
                .dispatchRows =
                    runtime::testing::dispatchRowsOf(participant.dispatchRows, limits.maxFunctionInstances),
                .collector = ParticipantCollectors[std::to_underlying(participant.collector)].factory },
            isTraced ? stops : nullptr
        };
        auto& store = ownStore.store;
        auto executor = isTraced ? participant.makeTracedExecutor(limits, *ownStore.relay)
                                 : participant.makeExecutor(limits);
        auto const statesNow = [&]() -> std::optional<TracedStates> {
            if (!isTraced)
                return std::nullopt;
            return TracedStates { .count = trace.stops(), .digest = trace.total() };
        };
        observer.attach(store.interrupter());
        auto host = RecordingHost { importFormOf(modules) };
        auto result = ModuleObservation {};
        auto instances = std::vector<LinkedInstance> {};
        // What a call left, read into its observation: every instance's state, whichever ran.
        auto const observeState = [&](runtime::GrowthRecord const& growth, Observation& observation) {
            readState(store, instances, growth, observation);
            observeHeap(store, observation, participant.exceptionNaming);
            observation.states = statesNow();
            if (capture != nullptr && capture->call == result.calls.size())
                keep(*capture, store, instances);
        };
        for (auto const& [linked, code]: std::views::zip(modules, *lowered))
        {
            auto const isFirst = &linked == modules.data();
            auto& observation = isFirst ? result.instantiated : result.calls.emplace_back();
            observation.exportName = qualifiedName(linked.name, InstantiationName);
            auto const imports = host.bind(store, linked.module->module(), instances);
            if (!imports)
            {
                result.instantiation = std::visit(
                    [](auto const& refusal) {
                        return "imports: " + describe(runtime::InstantiationError { refusal });
                    },
                    imports.error());
                break;
            }
            observer.beginCall(CallKind::Complete);
            auto const collectionsBefore = store.completedCollections();
            auto const instantiated =
                runtime::instantiateReporting(store, *executor, linked.module, code, *imports);
            observation.hostTrace = host.takeTrace();
            observation.polls = observer.polls();
            observation.collections = store.completedCollections() - collectionsBefore;
            if (instantiated.instance)
                instances.push_back(
                    LinkedInstance { .name = linked.name, .instance = *instantiated.instance });
            else
            {
                result.instantiation = describe(instantiated.instance.error());
                std::visit(
                    [&observation]<typename T>(T const& error) {
                        if constexpr (std::is_constructible_v<runtime::Abrupt, T>)
                            observation.outcome = runtime::Abrupt { error };
                    },
                    instantiated.instance.error());
            }
            observeState(instantiated.refusedGrowth, observation);
            if (!instantiated.instance)
                break;
        }

        auto const functions = exportedFunctions(store, instances);
        // Every function export CallRounds times, then the planned call, when it is observed and there is
        // one.
        auto schedule = std::vector<std::pair<std::size_t, CallKind>> {};
        for ([[maybe_unused]] auto const round:
             std::views::iota(uint32_t { 0 }, DifferentialRunner::CallRounds))
        {
            for (auto const index: std::views::iota(std::size_t { 0 }, functions.size()))
                schedule.emplace_back(index, CallKind::Complete);
        }
        if (mode == ObservationMode::Observed && interruptions.interruptAtPoll && !functions.empty())
            schedule.emplace_back(interruptions.exportPick % functions.size(), CallKind::Interrupted);

        auto ordinal = uint64_t { 0 };
        for (auto const& [index, kind]: schedule)
        {
            auto const& [name, function, instance] = functions[index];
            auto stream = ArgumentStream { argumentSeed, ordinal++ };
            auto const& type = store.functionType(function);
            auto const args = argumentsFor(stream, type.params, contextOf(store, instance), floats);
            auto results = std::vector<runtime::Value>(type.results.size());
            auto& call = result.calls.emplace_back();
            call.exportName = name;
            observer.beginCall(kind);
            auto const collectionsBefore = store.completedCollections();
            auto const invoked = participant.invoke(store, *executor, function, args, results);
            call.hostTrace = host.takeTrace();
            call.polls = observer.polls();
            call.collections = store.completedCollections() - collectionsBefore;
            if (invoked.outcome)
                call.outcome = std::move(results);
            else
                call.outcome = invoked.outcome.error();
            observeState(invoked.refusedGrowth, call);
        }
        return result;
    }

    /// observeHere() of the modules @p lowered is the participant's code of, on a thread of the participant's
    /// stack when it names one.
    [[nodiscard]] ObservationOutcome observeLowered(Participant const& participant,
                                                    std::span<LoadedModule const> modules,
                                                    LoweredModules const& lowered,
                                                    ObservationMode mode,
                                                    runtime::StoreLimits const& limits,
                                                    InterruptionPlan const& interruptions,
                                                    std::span<std::byte const> argumentSeed,
                                                    ArgumentFloats floats,
                                                    Capture* capture = nullptr)
    {
        auto const here = [&] {
            return observeHere(
                participant, modules, lowered, mode, limits, interruptions, argumentSeed, floats, capture);
        };
        if (!participant.threadStackBytes)
            return here();
        auto outcome = ObservationOutcome { std::unexpected { LoweringRefusal::Refused } };
        auto const ran =
            runtime::testing::runOnSmallStack(*participant.threadStackBytes, [&] { outcome = here(); });
        // A harness fault, never the engine's: no thread of the stack the participant needs.
        Guarantee(ran.has_value());
        return outcome;
    }

    /// observeLowered() of @p modules, lowered by the participant first.
    [[nodiscard]] ObservationOutcome observeParticipant(Participant const& participant,
                                                        std::span<LoadedModule const> modules,
                                                        Lane lane,
                                                        ObservationMode mode,
                                                        runtime::StoreLimits const& limits,
                                                        InterruptionPlan const& interruptions,
                                                        std::span<std::byte const> argumentSeed,
                                                        ArgumentFloats floats,
                                                        Capture* capture = nullptr)
    {
        return observeLowered(participant,
                              modules,
                              lowerModules(participant, modules, lane),
                              mode,
                              limits,
                              interruptions,
                              argumentSeed,
                              floats,
                              capture);
    }

    /// Where two memories' bytes first differ, as text for both sides; empty when they do not.
    [[nodiscard]] std::pair<std::string, std::string> firstDifference(MemoryBytes const& expected,
                                                                      MemoryBytes const& actual)
    {
        for (auto const memory: std::views::iota(std::size_t { 0 }, std::min(expected.size(), actual.size())))
        {
            auto const& left = expected[memory];
            auto const& right = actual[memory];
            auto const [at, other] = std::ranges::mismatch(left, right);
            if (at == left.end() && other == right.end())
                continue;
            auto const offset = static_cast<std::size_t>(at - left.begin());
            auto const show = [memory, offset](std::vector<std::byte> const& bytes) {
                if (offset >= bytes.size())
                    return std::format(
                        "memory {} offset {:#x}: past its end ({} bytes)", memory, offset, bytes.size());
                return std::format("memory {} offset {:#x}: {:#04x}",
                                   memory,
                                   offset,
                                   std::to_integer<unsigned>(bytes[offset]));
            };
            return { show(left), show(right) };
        }
        return {};
    }

    /// Whether a function body of @p module holds an instruction of a proposal the fast interpreter does not
    /// run yet (its engine row's unrunnable proposals: garbage collection until P20 Task 17), which its
    /// engine refuses at validation, before any lowering.
    [[nodiscard]] bool holdsUnrunnableInstruction(binary::Module const& module) noexcept
    {
        auto const unrunnable = api::engines::rowOf(runtime::ExecutionEngine::Interpreter)->unrunnable;
        return std::ranges::any_of(module.code, [&](binary::Function const& function) {
            return std::ranges::any_of(function.body, [&](binary::Instruction const& instruction) {
                auto const proposal = binary::opcodeInfo(instruction.opcode).proposal;
                return proposal && unrunnable.has(*proposal);
            });
        });
    }

    [[nodiscard]] LoweredCode lowerForInterpreter(
        interpreter::Dispatch dispatch,
        std::shared_ptr<validate::ValidatedModule const> const& module,
        runtime::ExecutionMode mode,
        runtime::DebugCode debugCode)
    {
        // The comparison loads a module with every proposal runnable (loadForComparison()): one the fast
        // interpreter's engine would refuse is a feature it defers.
        if (holdsUnrunnableInstruction(module->module()))
            return std::unexpected { LoweringRefusal::DeferredFeature };
        auto lowered = interpreter::lower(
            *module,
            interpreter::LoweringConfig { .mode = mode, .dispatch = dispatch, .debugCode = debugCode },
            std::make_shared<runtime::CountingArena>(LoweringBudget, *std::pmr::new_delete_resource()));
        if (!lowered)
            return std::unexpected { LoweringRefusal::Refused };
        return *lowered;
    }

    /// How a compiled participant's code checks its accesses: explicitly (no layout, no handler), or on
    /// guard pages of the layout, registered with the handler.
    struct CompiledBounds
    {
        std::optional<runtime::MemoryLayout> layout;      ///< The layout guard-page code relies on.
        std::shared_ptr<execution::FaultHandler> handler; ///< The process's handler, for guard-page code.
    };

    /// @p module compiled for @p target in @p mode within LoweringBudget, checking its accesses as @p bounds
    /// says, and sealed (and, as guard-page code, registered).
    [[nodiscard]] LoweredCode compileFor(compiler::machine::ITarget const& target,
                                         runtime::ExecutionMode mode,
                                         CompiledBounds const& bounds,
                                         validate::ValidatedModule const& module)
    {
        auto arena = runtime::CountingArena { LoweringBudget, *std::pmr::new_delete_resource() };
        auto const cancellation = compiler::CompileCancellation {};
        auto const config = compiler::CompileConfig {
            target.description(),
            mode,
            compiler::SpectreGuard::Enabled,
            compiler::CompileLimits {},
            bounds.layout ? compiler::BoundsMode::GuardPages : compiler::BoundsMode::Explicit,
            bounds.layout.value_or(runtime::MemoryLayout {}),
        };
        auto const compiler = compiler::Compiler { config, target, arena, cancellation };
        auto compiled = compiler.compile(module);
        if (!compiled)
            return std::unexpected { refusalOf(compiled.error(), config.target.architecture) };
        auto sealed = execution::CompiledModuleCode::create(
            std::make_shared<compiler::CompiledCode const>(std::move(*compiled)),
            execution::testing::systemCodeMemory(),
            bounds.handler,
            execution::memorySharingOf(module.module()));
        if (!sealed)
            return std::unexpected { LoweringRefusal::Refused };
        return std::shared_ptr<runtime::ModuleCode const> { std::move(*sealed) };
    }

    /// The stack bounds every compiled participant's executors read: stateless, each asks for its own
    /// thread.
    [[nodiscard]] execution::IStackBounds const& threadStackBounds() noexcept
    {
        static auto const bounds = execution::ThreadStackBounds {};
        return bounds;
    }

    /// The name of the guard-page participant in @p mode on @p layout.
    [[nodiscard]] std::string_view nameOf(runtime::ExecutionMode mode, runtime::LayoutRow layout) noexcept
    {
        auto const row = std::ranges::find_if(CompiledGuardParticipantNames, [&](auto const& candidate) {
            return candidate.mode == mode && candidate.layout == layout;
        });
        Require(row != CompiledGuardParticipantNames.end());
        return row->name;
    }

    /// This host's code generator with @p features. Precondition (checked): the host runs compiled code.
    [[nodiscard]] std::shared_ptr<compiler::machine::ITarget const> hostTargetOf(
        compiler::machine::CpuFeatures features)
    {
        Require(hasCompiledEngine());
        auto target = compiler::machine::createTarget(compiler::machine::TargetDescription {
            .architecture = *HostArchitecture, .abi = HostOperatingSystemAbi, .features = features });
        Require(target.has_value());
        return std::move(*target);
    }

    /// The compiled participant of @p target in @p mode, named @p name, its accesses checked as @p bounds
    /// says: compiledParticipant() and compiledGuardParticipant().
    [[nodiscard]] Participant compiledParticipantOf(runtime::ExecutionMode mode,
                                                    std::shared_ptr<compiler::machine::ITarget const> target,
                                                    std::string_view name,
                                                    CompiledBounds bounds)
    {
        Require(hasCompiledEngine());
        Require(target != nullptr && target->description().architecture == HostArchitecture);
        auto const grant = compiledNativeStackBytes();
        auto const layout = bounds.layout;
        auto const relaxed = compiledRelaxedPolicyOf(target->description(), mode);
        return Participant {
            .name = name,
            .makeExecutor = [mode, grant, layout](runtime::StoreLimits const& limits)
                -> std::unique_ptr<runtime::ICodeExecutor> {
                auto executor = execution::CompiledExecutor::create(
                    execution::CompiledExecutorConfig { mode, grant, layout }, limits, threadStackBounds());
                // A harness fault: the limits exceed FuzzLimits' grant, or the thread reports no bounds.
                Guarantee(executor.has_value());
                return std::move(*executor);
            },
            .lowerModule =
                [mode, target = std::move(target), bounds = std::move(bounds)](
                    std::shared_ptr<validate::ValidatedModule const> const& module,
                    runtime::ExecutionMode /*lane*/) { return compileFor(*target, mode, bounds, *module); },
            .dispatchRows = runtime::DispatchRows::Kept,
            .threadStackBytes = compiledThreadStackBytes(),
            .guardPageLayout = layout,
            .relaxed = relaxed,
        };
    }

    /// Adds to @p participants the first one at each of addedReferenceChoices(), in their order. Precondition
    /// (checked): the first computes any choices where there are such (Participant::atRelaxedChoices).
    /// @param participants A runner's participants, the expected one first.
    /// @return For each participant, the added ones too, the index of the one it is compared with: the first,
    ///         or the one added at its choices; its own for those.
    [[nodiscard]] std::vector<std::size_t> withFirstAtEachRelaxedChoices(
        std::vector<Participant>& participants)
    {
        auto const given = participants.size();
        for (auto const& relaxed: addedReferenceChoices(participants))
        {
            // A harness fault: a participant of other choices beside a first one that computes only its own.
            Require(participants.front().atRelaxedChoices != nullptr);
            auto atChoices = participants.front().atRelaxedChoices(relaxed);
            // It stands in for the first, so it takes the lane's settings the first was given: on the stress
            // lane, its collector and its naming of exceptions by content (underStressCollector()), without
            // which it names them by address where the one compared with it names them by position.
            atChoices.collector = participants.front().collector;
            atChoices.exceptionNaming = participants.front().exceptionNaming;
            participants.push_back(std::move(atChoices));
        }
        auto expectedOf = std::vector<std::size_t>(participants.size(), 0);
        for (auto const index: std::views::iota(std::size_t { 1 }, participants.size()))
        {
            auto const& relaxed = participants[index].relaxed;
            if (relaxed == participants.front().relaxed)
                continue;
            auto const added = std::ranges::find(participants.begin() + static_cast<std::ptrdiff_t>(given),
                                                 participants.end(),
                                                 relaxed,
                                                 &Participant::relaxed);
            // A harness fault: atRelaxedChoices() made a participant of other choices than it was given.
            Require(added != participants.end());
            expectedOf[index] = static_cast<std::size_t>(added - participants.begin());
        }
        return expectedOf;
    }

} // namespace

std::vector<numerics::RelaxedChoicePolicy> addedReferenceChoices(std::span<Participant const> participants)
{
    auto added = std::vector<numerics::RelaxedChoicePolicy> {};
    for (auto const& participant: participants)
        if (participant.relaxed != participants.front().relaxed
            && std::ranges::find(added, participant.relaxed) == added.end())
            added.push_back(participant.relaxed);
    return added;
}

Participant referenceParticipant(numerics::RelaxedChoicePolicy const& relaxed)
{
    return Participant {
        .name = relaxed == numerics::RelaxedChoicePolicy::deterministic() ? "reference" : "reference.relaxed",
        .makeExecutor =
            [relaxed](runtime::StoreLimits const& /*limits*/) {
                return std::make_unique<reference::ReferenceInterpreter>(relaxed);
            },
        .lowerModule = [](std::shared_ptr<validate::ValidatedModule const> const& /*module*/,
                          runtime::ExecutionMode /*mode*/) { return LoweredCode { nullptr }; },
        .relaxed = relaxed,
        .atRelaxedChoices =
            [](numerics::RelaxedChoicePolicy const& other) { return referenceParticipant(other); },
    };
}

std::vector<Participant> underStressCollector(std::span<Participant const> participants)
{
    // Each stressed name lives as long as the process, as a Participant's name must outlive it.
    static auto mutex = std::mutex {};
    static auto names = std::deque<std::string> {};
    auto lane = std::vector<Participant> {};
    if (participants.empty())
        return lane;
    lane.push_back(participants.front());
    lane.front().exceptionNaming = ExceptionNaming::ByContent;
    auto const lock = std::scoped_lock { mutex };
    auto const stressedName = [](std::string_view name) -> std::string_view {
        auto const spelled = std::format(
            "{}.{}", name, ParticipantCollectors[std::to_underlying(ParticipantCollector::Stress)].name);
        auto const known = std::ranges::find(names, spelled);
        return known != names.end() ? *known : names.emplace_back(spelled);
    };
    for (auto const& participant: participants)
    {
        auto stressed = participant;
        stressed.name = stressedName(participant.name);
        // Its exact peer runs in the lane stressed too, under its stressed name: the unstressed one does not
        // run in it (a guard-page participant's, the compiled engine checking explicitly).
        if (participant.exactPeer)
            stressed.exactPeer = stressedName(*participant.exactPeer);
        stressed.collector = ParticipantCollector::Stress;
        stressed.exceptionNaming = ExceptionNaming::ByContent;
        lane.push_back(std::move(stressed));
    }
    return lane;
}

Participant interpreterParticipant(interpreter::Dispatch dispatch)
{
    auto const row =
        std::ranges::find(InterpreterParticipantNames, dispatch, &InterpreterParticipantName::dispatch);
    return Participant {
        .name = row->name,
        .makeExecutor =
            [dispatch](runtime::StoreLimits const& /*limits*/) {
                return std::make_unique<interpreter::Interpreter>(dispatch);
            },
        .lowerModule =
            [dispatch](std::shared_ptr<validate::ValidatedModule const> const& module,
                       runtime::ExecutionMode mode) {
                return lowerForInterpreter(dispatch, module, mode, runtime::DebugCode::Omitted);
            },
    };
}

std::vector<Participant> debugCodeParticipants(Lane /*lane*/)
{
    auto reference = referenceParticipant();
    reference.name = "reference.traced";
    reference.makeTracedExecutor = [](runtime::StoreLimits const& /*limits*/,
                                      reference::IInstructionObserver& observer) {
        return std::make_unique<reference::ReferenceInterpreter>(observer);
    };
    // It computes the deterministic choices alone, as the interpreter does.
    reference.atRelaxedChoices = nullptr;
    auto participants = std::vector<Participant> { std::move(reference) };
    for (auto const dispatch: interpreter::availableDispatches())
    {
        auto participant = interpreterParticipant(dispatch);
        participant.name =
            std::ranges::find(DebugCodeParticipantNames, dispatch, &InterpreterParticipantName::dispatch)
                ->name;
        participant.makeTracedExecutor = [dispatch](runtime::StoreLimits const& /*limits*/,
                                                    reference::IInstructionObserver& /*observer*/) {
            return std::make_unique<interpreter::Interpreter>(dispatch, runtime::DebugCode::Emitted);
        };
        participant.lowerModule = [dispatch](std::shared_ptr<validate::ValidatedModule const> const& module,
                                             runtime::ExecutionMode mode) {
            return lowerForInterpreter(dispatch, module, mode, runtime::DebugCode::Emitted);
        };
        // Whatever the first participant of a run is, its states are the traced reference's.
        participant.exactPeer = participants.front().name;
        participants.push_back(std::move(participant));
    }
    return participants;
}

LoweringRefusal refusalOf(compiler::CompileError const& error,
                          compiler::machine::Architecture target) noexcept
{
    if (error.code != compiler::CompileErrorCode::UnsupportedFeature || !error.feature)
        return LoweringRefusal::Refused;
    return compiler::refusesModules(*error.feature, target) ? LoweringRefusal::DeferredFeature
                                                            : LoweringRefusal::Refused;
}

numerics::RelaxedChoicePolicy compiledRelaxedPolicy() noexcept
{
    if (!HostArchitecture)
        return numerics::RelaxedChoicePolicy::deterministic();
    return compiledRelaxedPolicyOf(
        compiler::machine::TargetDescription { .architecture = *HostArchitecture,
                                               .abi = HostOperatingSystemAbi,
                                               .features = execution::HostCpuFeatureProbe {}.features() },
        runtime::ExecutionMode::Production);
}

numerics::RelaxedChoicePolicy compiledRelaxedPolicyOf(compiler::machine::TargetDescription const& target,
                                                      runtime::ExecutionMode mode) noexcept
{
    if (mode == runtime::ExecutionMode::Deterministic)
        return numerics::RelaxedChoicePolicy::deterministic();
    switch (target.architecture)
    {
        case compiler::machine::Architecture::Arm64: return compiler::arm64::arm64RelaxedPolicy();
        case compiler::machine::Architecture::X64: return compiler::x86_64::x64RelaxedPolicy(target.features);
    }
    return numerics::RelaxedChoicePolicy::deterministic();
}

bool hasCompiledEngine() noexcept
{
    return execution::hostFrameRule().has_value();
}

uint64_t compiledNativeStackBytes() noexcept
{
    auto const rule = execution::hostFrameRule();
    Require(rule.has_value());
    // The wide rate (P5b Decision D5): a module of v128 values is refused a narrower grant in Deterministic
    // mode (admitModule()), and the generator's vector lanes reach the compiled participants once SIMD
    // compiles.
    return execution::requiredNativeStack(*rule, FuzzLimits, compiler::machine::WideValues::Yes);
}

std::size_t compiledThreadStackBytes() noexcept
{
    return static_cast<std::size_t>(compiledNativeStackBytes()) + CompiledThreadMarginBytes;
}

Participant compiledParticipant(runtime::ExecutionMode mode, compiler::machine::CpuFeatures features)
{
    auto const row = std::ranges::find(CompiledParticipantNames, mode, &CompiledParticipantName::mode);
    return compiledParticipant(mode, hostTargetOf(features), row->name);
}

Participant compiledParticipant(runtime::ExecutionMode mode,
                                std::shared_ptr<compiler::machine::ITarget const> target,
                                std::string_view name)
{
    return compiledParticipantOf(mode, std::move(target), name, CompiledBounds {});
}

Participant typedParticipant(runtime::ExecutionMode mode,
                             compiler::machine::CpuFeatures features,
                             std::shared_ptr<std::atomic<uint64_t>> typedCalls)
{
    Require(typedCalls != nullptr);
    auto participant = compiledParticipant(mode, features);
    participant.name = std::ranges::find(TypedParticipantNames, mode, &CompiledParticipantName::mode)->name;
    participant.invoke = [typedCalls = std::move(typedCalls)](runtime::Store& store,
                                                              runtime::ICodeExecutor& executor,
                                                              runtime::FuncAddr function,
                                                              std::span<runtime::Value const> args,
                                                              std::span<runtime::Value> results) {
        return invokeTyped(store, executor, function, args, results, *typedCalls);
    };
    return participant;
}

std::shared_ptr<execution::FaultHandler> harnessFaultHandler()
{
    static auto mutex = std::mutex {};
    static auto shared = std::weak_ptr<execution::FaultHandler> {};
    auto const lock = std::scoped_lock { mutex };
    if (auto live = shared.lock())
        return live;
    auto installed = execution::FaultHandler::install(execution::FaultHandlerConfig {},
                                                      platform::systemFaultInterception());
    // A harness fault: a handler of another owner is installed in this process.
    Guarantee(installed.has_value());
    shared = *installed;
    return std::move(*installed);
}

runtime::MemoryLayout harnessLayoutOf(runtime::LayoutRow layout)
{
    return runtime::layoutOf(layout, FuzzLimits.maxMemoryBytes, platform::SystemVirtualMemory {}.pageSize());
}

Participant compiledGuardParticipant(runtime::ExecutionMode mode,
                                     compiler::machine::CpuFeatures features,
                                     runtime::LayoutRow layout)
{
    auto participant = compiledGuardParticipant(mode, hostTargetOf(features), layout, nameOf(mode, layout));
    participant.exactPeer =
        std::ranges::find(CompiledParticipantNames, mode, &CompiledParticipantName::mode)->name;
    return participant;
}

Participant compiledGuardParticipant(runtime::ExecutionMode mode,
                                     std::shared_ptr<compiler::machine::ITarget const> target,
                                     runtime::LayoutRow layout,
                                     std::string_view name)
{
    return compiledParticipantOf(
        mode,
        std::move(target),
        name,
        CompiledBounds { .layout = harnessLayoutOf(layout), .handler = harnessFaultHandler() });
}

namespace
{
    /// An executor that counts the faults the harness's handler converts while its outermost invoke runs.
    class FaultCountingExecutor final: public runtime::ICodeExecutor
    {
      public:
        FaultCountingExecutor(std::unique_ptr<runtime::ICodeExecutor> inner,
                              std::shared_ptr<std::atomic<uint64_t>> converted):
            _inner { std::move(inner) }, _converted { std::move(converted) }
        {
        }

        [[nodiscard]] runtime::ExecutionEngine engine() const noexcept override { return _inner->engine(); }

        [[nodiscard]] std::expected<void, runtime::Abrupt> invoke(
            runtime::Store& store,
            runtime::FuncAddr function,
            std::span<runtime::Value const> const& args,
            std::span<runtime::Value> const& results) override
        {
            if (_depth++ != 0)
            {
                auto outcome = _inner->invoke(store, function, args, results);
                --_depth;
                return outcome;
            }
            auto const handler = harnessFaultHandler();
            auto const before = execution::testing::FaultHandlerAccess::convertedFaults(*handler);
            auto outcome = _inner->invoke(store, function, args, results);
            _converted->fetch_add(execution::testing::FaultHandlerAccess::convertedFaults(*handler) - before);
            --_depth;
            return outcome;
        }

        void prepareInstance(runtime::Store& store, uint32_t moduleInstance) noexcept override
        {
            _inner->prepareInstance(store, moduleInstance);
        }

      private:
        std::unique_ptr<runtime::ICodeExecutor> _inner;
        std::shared_ptr<std::atomic<uint64_t>> _converted;
        uint32_t _depth =
            0; ///< The invokes in progress: a host function's re-entry is counted by the outermost.
    };
} // namespace

Participant countingConvertedFaults(Participant participant, std::shared_ptr<std::atomic<uint64_t>> converted)
{
    participant.makeExecutor =
        [makeExecutor = std::move(participant.makeExecutor), converted = std::move(converted)](
            runtime::StoreLimits const& limits) -> std::unique_ptr<runtime::ICodeExecutor> {
        return std::make_unique<FaultCountingExecutor>(makeExecutor(limits), converted);
    };
    return participant;
}

std::vector<Participant> everyEngine(Lane lane)
{
    auto participants = std::vector<Participant> { referenceParticipant() };
    for (auto const dispatch: interpreter::availableDispatches())
        participants.push_back(interpreterParticipant(dispatch));
    if (hasCompiledEngine())
        participants.push_back(
            compiledParticipant(modeOf(lane), execution::HostCpuFeatureProbe {}.features()));
    return participants;
}

std::vector<Participant> everyEngineWithGuardPages(Lane lane)
{
    auto participants = everyEngine(lane);
    if (!hasCompiledEngine())
        return participants;
    auto const features = execution::HostCpuFeatureProbe {}.features();
    for (auto const& layout: runtime::MemoryLayoutTable)
        participants.push_back(compiledGuardParticipant(modeOf(lane), features, layout.row));
    return participants;
}

std::optional<EngineSet> engineSetNamed(std::string_view name) noexcept
{
    auto const row = std::ranges::find(EngineSets, name, &EngineSetRow::name);
    if (row == EngineSets.end())
        return std::nullopt;
    return row->set;
}

bool isObserved(ObserverPlan plan, std::span<std::byte const> argumentSeed) noexcept
{
    if (plan.observedOneIn == 0)
        return false;
    // A stream of its own: interruptionFor() reads the one of ordinal ~0.
    auto stream = ArgumentStream { argumentSeed, ~uint64_t { 0 } - 1 };
    return stream.next() % plan.observedOneIn == 0;
}

Verdict verdictOf(std::expected<Verdict, Divergence> const& outcome) noexcept
{
    return outcome ? *outcome : Verdict::Finding;
}

std::expected<std::shared_ptr<validate::ValidatedModule const>, Applicability> loadForComparison(
    std::span<std::byte const> module, std::span<LoadedModule const> earlier)
{
    // GC bodies load (P20 Task 14): the reference, the fast interpreter and the compiled engine run them (P20
    // Tasks 12 and 16, P20b Task 26), and a lane of GC modules names only the participants that do
    // (fuzz::ParticipantNameRow::garbageCollection).
    auto loaded = validate::ValidatedModule::load(module,
                                                  FeatureSet::all(),
                                                  binary::DecodeLimits {},
                                                  validate::BodyOrder::InSectionOrder,
                                                  ComparedUnrunnableProposals);
    if (!loaded)
        return std::unexpected { Applicability::Invalid };
    if (!checkImports((*loaded)->module(), earlier))
        return std::unexpected { Applicability::UnsupportedImport };
    return *loaded;
}

std::expected<std::vector<LoadedModule>, Applicability> loadForComparison(
    std::span<LinkedModule const> modules)
{
    auto run = std::vector<LoadedModule> {};
    for (auto const& linked: modules)
    {
        auto loaded = loadForComparison(linked.bytes, run);
        if (!loaded)
            return std::unexpected { loaded.error() };
        run.push_back(LoadedModule { .name = linked.name, .module = std::move(*loaded) });
    }
    return run;
}

runtime::StoreLimits fuzzLimitsFor(std::span<std::byte const> module)
{
    auto const loaded = loadForComparison(module);
    return loaded ? fuzzLimitsFor(**loaded) : FuzzLimits;
}

runtime::StoreLimits fuzzLimitsFor(validate::ValidatedModule const& module)
{
    auto limits = FuzzLimits;
    auto const throws = [](binary::Instruction const& instruction) {
        return instruction.opcode == binary::Opcode::Throw || instruction.opcode == binary::Opcode::ThrowRef;
    };
    if (std::ranges::any_of(module.module().code, [&](binary::Function const& function) {
            return std::ranges::any_of(function.body, throws);
        }))
        limits.maxSteps = std::min(limits.maxSteps, ThrowingModuleSteps);
    auto longest = std::size_t { 1 };
    for (auto const& function: module.module().code)
        longest = std::max(longest, function.body.size());
    limits.maxSteps = std::min(limits.maxSteps, FuzzInstructionBudget / longest);
    return limits;
}

DifferentialRunner::DifferentialRunner(std::vector<Participant> participants,
                                       Lane lane,
                                       runtime::StoreLimits limits,
                                       InterruptionPlan interruptions,
                                       ObserverPlan observers,
                                       ArgumentFloats floats):
    _participants { std::move(participants) },
    _expectedOf { withFirstAtEachRelaxedChoices(_participants) },
    _lane { lane },
    _limits { limits },
    _interruptions { interruptions },
    _observers { observers },
    _floats { floats }
{
}

std::expected<std::vector<ParticipantObservation>, Applicability> DifferentialRunner::observe(
    std::span<std::byte const> module, std::span<std::byte const> argumentSeed) const
{
    return observe(module, argumentSeed, {});
}

std::expected<std::vector<ParticipantObservation>, Applicability> DifferentialRunner::observe(
    std::span<std::byte const> module,
    std::span<std::byte const> argumentSeed,
    std::span<ParticipantObservation const> first) const
{
    auto const validated = loadForComparison(module);
    if (!validated)
        return std::unexpected { validated.error() };
    return observe(*validated, argumentSeed, first);
}

std::vector<ParticipantObservation> DifferentialRunner::observe(
    std::shared_ptr<validate::ValidatedModule const> const& module,
    std::span<std::byte const> argumentSeed,
    std::span<ParticipantObservation const> first) const
{
    return observe(std::array { LoadedModule { .name = {}, .module = module } }, argumentSeed, first);
}

std::vector<ParticipantObservation> DifferentialRunner::observe(
    std::span<LoadedModule const> modules,
    std::span<std::byte const> argumentSeed,
    std::span<ParticipantObservation const> first) const
{
    auto observations = std::vector<ParticipantObservation> {};
    // Each participant lowers the modules once, on its first observation: both modes run the same code.
    auto lowered = std::vector<std::optional<LoweredModules>>(_participants.size());
    for (auto const mode: { ObservationMode::Unobserved, ObservationMode::Observed })
    {
        if (mode == ObservationMode::Observed
            && (!isObserved(_observers, argumentSeed) || lacksPolls(_participants, modules)))
            continue;
        for (auto const [index, participant]: core::views::enumerate(_participants))
        {
            auto const reused = std::ranges::find_if(first, [&](ParticipantObservation const& observation) {
                return observation.mode == mode && observation.participant == participant.name;
            });
            if (index == 0 && reused != first.end())
            {
                observations.push_back(*reused);
                continue;
            }
            auto& code = lowered[static_cast<std::size_t>(index)];
            if (!code)
                code = lowerModules(participant, modules, _lane);
            observations.push_back(ParticipantObservation {
                .participant = participant.name,
                .mode = mode,
                .collector = participant.collector,
                .observation = observeLowered(
                    participant, modules, *code, mode, _limits, _interruptions, argumentSeed, _floats) });
        }
    }
    return observations;
}

std::expected<Verdict, Divergence> DifferentialRunner::run(std::span<std::byte const> module,
                                                           std::span<std::byte const> argumentSeed,
                                                           ModuleNans nans) const
{
    // A module not compared (invalid, or past what the lanes compare) agrees with nothing.
    auto const observations = observe(module, argumentSeed);
    if (!observations)
        return Verdict::Inconclusive;
    return compare(module, argumentSeed, *observations, nans);
}

std::expected<Verdict, Divergence> DifferentialRunner::compare(
    std::span<std::byte const> module,
    std::span<std::byte const> argumentSeed,
    std::span<ParticipantObservation const> observations,
    ModuleNans nans) const
{
    return compare(
        std::array { LinkedModule { .name = {}, .bytes = module } }, argumentSeed, observations, nans);
}

std::expected<Verdict, Divergence> DifferentialRunner::run(std::span<LinkedModule const> modules,
                                                           std::span<std::byte const> argumentSeed,
                                                           ModuleNans nans) const
{
    auto const loaded = loadForComparison(modules);
    if (!loaded)
        return Verdict::Inconclusive;
    return compare(modules, argumentSeed, observe(*loaded, argumentSeed), nans);
}

std::expected<Verdict, Divergence> DifferentialRunner::compare(
    std::span<LinkedModule const> modules,
    std::span<std::byte const> argumentSeed,
    std::span<ParticipantObservation const> observations,
    ModuleNans nans) const
{
    auto const rule = ruleOf(_lane, nans);
    auto verdict = Verdict::Agree;
    auto const atLeast = [&verdict](Verdict other) {
        verdict = std::max(verdict, other);
    };
    // The modules are loaded once, and only for a memory divergence: what the runs once more need.
    auto loaded = LoadedModules {};
    // observe() returns each mode's observations in the participants' order: one's expected observation is
    // the one at its expected participant's place (_expectedOf).
    auto modeBegins = std::size_t { 0 };
    for (auto const [position, actual]: core::views::enumerate(observations))
    {
        auto const index = static_cast<std::size_t>(position);
        if (index == 0 || observations[index - 1].mode != actual.mode)
            modeBegins = index;
        auto const place = index - modeBegins;
        auto const expectedPlace = place < _expectedOf.size() ? _expectedOf[place] : 0;
        if (expectedPlace == place)
            continue;
        // A harness fault: observations of another shape than observe()'s.
        Require(modeBegins + expectedPlace < observations.size()
                && observations[modeBegins + expectedPlace].mode == actual.mode);
        auto const& expected = observations[modeBegins + expectedPlace];
        auto const compared = comparePair(loaded, modules, argumentSeed, expected, actual, rule);
        if (!compared)
            return std::unexpected { compared.error() };
        atLeast(*compared);
        auto const participant = std::ranges::find(_participants, actual.participant, &Participant::name);
        if (participant == _participants.end() || !participant->exactPeer)
            continue;
        auto const peer = std::ranges::find_if(observations, [&](ParticipantObservation const& candidate) {
            return candidate.mode == actual.mode && candidate.participant == *participant->exactPeer;
        });
        // A harness fault: a participant with an exact peer runs only beside it (compiledGuardParticipant()).
        Require(peer != observations.end());
        auto const exact = comparePair(loaded, modules, argumentSeed, *peer, actual, NanRule::Exact);
        if (!exact)
            return std::unexpected { exact.error() };
        atLeast(*exact);
    }
    return verdict;
}

DifferentialRunner::LoadedModules::value_type const& DifferentialRunner::loadedModules(
    LoadedModules& loaded, std::span<LinkedModule const> modules)
{
    if (!loaded)
        loaded = loadForComparison(modules);
    return *loaded;
}

std::expected<Verdict, Divergence> DifferentialRunner::comparePair(LoadedModules& loaded,
                                                                   std::span<LinkedModule const> modules,
                                                                   std::span<std::byte const> argumentSeed,
                                                                   ParticipantObservation const& expected,
                                                                   ParticipantObservation const& actual,
                                                                   NanRule rule) const
{
    auto const who = std::format("{} ({} lane, {})", actual.participant, nameOf(_lane), nameOf(actual.mode));
    auto const isDeferred = [](ParticipantObservation const& observation) {
        return !observation.observation
               && observation.observation.error() == LoweringRefusal::DeferredFeature;
    };
    if (isDeferred(expected) || isDeferred(actual))
        return Verdict::Inconclusive;
    if (expected.observation.has_value() != actual.observation.has_value())
    {
        auto const shown = [](ParticipantObservation const& observation) {
            return observation.observation ? std::string { "lowered" } : std::string { "refused to lower" };
        };
        return std::unexpected { Divergence {
            .participant = who, .field = "lowering", .expected = shown(expected), .actual = shown(actual) } };
    }
    if (!actual.observation)
        return Verdict::Agree;
    // A memory differing solely in NaN-valued words is what the rule tolerates of results and globals,
    // stored: each such call's digest is taken as agreeing, and the comparison goes on past it.
    auto pairVerdict = Verdict::Agree;
    auto tolerated = *actual.observation;
    auto const collectors = expected.collector == actual.collector ? CollectorComparison::SameCollector
                                                                   : CollectorComparison::DifferentCollector;
    auto compared =
        differential::compare(*expected.observation, tolerated, rule, rootRuleOf(_lane), collectors);
    auto const participantNamed = [this](std::string_view name) {
        return std::ranges::find(_participants, name, &Participant::name);
    };
    auto const capture = [&](ParticipantObservation const& observation, std::size_t call) {
        auto captured = Capture { .call = call, .bytes = {} };
        if (auto const& validated = loadedModules(loaded, modules); validated) [[maybe_unused]]
            auto const again = observeParticipant(*participantNamed(observation.participant),
                                                  *validated,
                                                  _lane,
                                                  actual.mode,
                                                  _limits,
                                                  _interruptions,
                                                  argumentSeed,
                                                  _floats,
                                                  &captured);
        return std::move(captured.bytes);
    };
    // Which bytes float stores wrote by that call: the reference interpreter's run once more, observed.
    auto const floatWordsAt = [&](std::size_t call) {
        auto stores = FloatStoreWords {};
        auto const witness = Participant {
            .name = "reference",
            .makeExecutor =
                [&stores](runtime::StoreLimits const& /*limits*/) {
                    return std::make_unique<reference::ReferenceInterpreter>(stores);
                },
            .lowerModule = referenceParticipant().lowerModule,
        };
        auto captured = Capture { .call = call, .bytes = {}, .floatStores = &stores };
        if (auto const& validated = loadedModules(loaded, modules); validated) [[maybe_unused]]
            auto const again = observeParticipant(witness,
                                                  *validated,
                                                  _lane,
                                                  actual.mode,
                                                  _limits,
                                                  _interruptions,
                                                  argumentSeed,
                                                  _floats,
                                                  &captured);
        return std::move(captured.floatWords);
    };
    while (!compared && compared.error().field == "memoryHashes" && rule == NanRule::NanValuesTolerated)
    {
        auto const call = compared.error().call;
        if (!differsOnlyInNanWords(capture(expected, call), capture(actual, call), floatWordsAt(call)))
            break;
        auto& toleratedCall = call == 0 ? tolerated.instantiated : tolerated.calls[call - 1];
        toleratedCall.memoryHashes = call == 0 ? expected.observation->instantiated.memoryHashes
                                               : expected.observation->calls[call - 1].memoryHashes;
        pairVerdict = std::max(pairVerdict, Verdict::NanPayload);
        compared =
            differential::compare(*expected.observation, tolerated, rule, rootRuleOf(_lane), collectors);
    }
    if (compared)
        return std::max(pairVerdict, *compared);
    auto difference = std::move(compared.error());
    if (difference.field == "memoryHashes")
    {
        // A digest says that a memory differs, not where: both participants once more, keeping the
        // memories of that call.
        auto [expectedAt, actualAt] =
            firstDifference(capture(expected, difference.call), capture(actual, difference.call));
        if (!expectedAt.empty())
        {
            difference.expected += std::format(" ({})", expectedAt);
            difference.actual += std::format(" ({})", actualAt);
        }
    }
    if (difference.field == "states")
    {
        // A digest says that the states differ, not where: both participants again, up to that call and past
        // it, for the first state that does.
        auto const running = [&](ParticipantObservation const& observation) -> spectest::TracedRun {
            return [&](spectest::IStopObserver& stops) {
                auto captured = Capture { .call = 0, .bytes = {}, .stops = &stops };
                if (auto const& validated = loadedModules(loaded, modules); validated) [[maybe_unused]]
                    auto const again = observeParticipant(*participantNamed(observation.participant),
                                                          *validated,
                                                          _lane,
                                                          actual.mode,
                                                          _limits,
                                                          _interruptions,
                                                          argumentSeed,
                                                          _floats,
                                                          &captured);
            };
        };
        auto const states =
            spectest::compareStates(running(expected), running(actual), ParticipantTraceOptions);
        if (!states)
        {
            difference.expected += std::format("; stop {}: {}", states.error().stop, states.error().expected);
            difference.actual += std::format("; stop {}: {}", states.error().stop, states.error().actual);
        }
    }
    return std::unexpected { Divergence { .participant = who,
                                          .field = std::move(difference.field),
                                          .expected = std::move(difference.expected),
                                          .actual = std::move(difference.actual) } };
}

DifferentialRunner replayRunner(std::span<std::byte const> module,
                                Lane lane,
                                EngineSet engines,
                                InterruptionPlan interruptions)
{
    auto participants = EngineSets[std::to_underlying(engines)].participants(lane);
    auto const limits = laneLimitsFor(module, participants, thisBuild().slowdown);
    return DifferentialRunner { std::move(participants), lane, limits, interruptions };
}

} // namespace isoline::differential
