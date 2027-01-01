// SPDX-License-Identifier: Apache-2.0
#include <isoline/execution/CompiledExecutor.hpp>

#include <core/Assert.hpp>
#include <core/Utils.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <utility>

#include <isoline/HostTarget.hpp>
#include <isoline/compiler/BoundsMode.hpp>
#include <isoline/compiler/HostScratch.hpp>
#include <isoline/compiler/machine/TargetTable.hpp>
#include <isoline/execution/FrameWalker.hpp>
#include <isoline/execution/InlineCells.hpp>
#include <isoline/execution/TypedLane.hpp>
#include <isoline/execution/Unwinder.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/runtime/FloatEnvironment.hpp>
#include <isoline/runtime/HostCall.hpp>
#include <isoline/runtime/RawValue.hpp>
#include <isoline/runtime/SharedBulk.hpp>
#include <isoline/runtime/ValueCheck.hpp>

namespace isoline::execution
{

namespace
{
    /// Whether @p stackAddress leaves at least @p bytes above @p floor.
    [[nodiscard]] constexpr bool hasRoom(std::uintptr_t stackAddress,
                                         std::uintptr_t floor,
                                         uint64_t bytes) noexcept
    {
        return stackAddress >= floor && stackAddress - floor >= bytes;
    }

    /// A refusal before anything ran, as the thread's stack bounds are unknown: no poll, no charge.
    [[nodiscard]] std::unexpected<runtime::Abrupt> unavailable() noexcept
    {
        return std::unexpected { runtime::Abrupt {
            runtime::Trap { runtime::TrapCode::StackBoundsUnavailable } } };
    }

    /// A refusal before anything ran: no poll, no charge.
    [[nodiscard]] std::unexpected<runtime::Abrupt> exhausted() noexcept
    {
        return std::unexpected { runtime::Abrupt {
            runtime::Trap { runtime::TrapCode::CallStackExhausted } } };
    }
} // namespace

/// What generated code left pending, as the invocation's Abrupt.
runtime::Abrupt abruptOf(compiler::PendingAbrupt const& pending, ExecutorRecord& record)
{
    if (pending.kind == compiler::PendingKind::Trap)
    {
        auto const subject = pending.subject == compiler::SubjectPresence::Present
                                 ? std::optional { static_cast<int64_t>(pending.subjectBits) }
                                 : std::nullopt;
        return runtime::Abrupt { runtime::Trap { pending.code, subject } };
    }
    Require(pending.kind == compiler::PendingKind::StubAbrupt && record.abrupt.has_value());
    auto const abrupt = *record.abrupt;
    record.abrupt.reset();
    return abrupt;
}

/// What is left of a store-wide count an entry started from with @p atEntry left, once other stacks
/// gained @p foreign of it (or gave it back, negative) while this one waited in host calls (P12 D6).
/// @param atEntry What was left at the entry.
/// @param foreign What other stacks gained since.
/// @param limit The count's limit: what is left never exceeds it.
/// @return What is left now.
uint64_t leftAfterOthers(uint64_t atEntry, int64_t foreign, uint64_t limit) noexcept
{
    auto const left = static_cast<int64_t>(atEntry) - foreign;
    ISOLINE_INVARIANT(left >= 0 && std::cmp_less_equal(left, limit));
    return static_cast<uint64_t>(left);
}

std::optional<compiler::machine::FrameRule> frameRuleOf(std::span<compiler::machine::TargetRow const> rows,
                                                        compiler::machine::Architecture architecture) noexcept
{
    auto const* const row = compiler::machine::offeredTargetRowOf(rows, architecture);
    if (row == nullptr)
        return std::nullopt;
    return row->frameRule;
}

std::optional<compiler::machine::FrameRule> frameRuleOf(compiler::machine::Architecture architecture) noexcept
{
    return frameRuleOf(compiler::machine::targetRows(), architecture);
}

std::optional<compiler::machine::FrameRule> hostFrameRule() noexcept
{
    // A host of an architecture the compiler does not describe has no backend either.
    return HostArchitecture.and_then(
        [](compiler::machine::Architecture architecture) { return frameRuleOf(architecture); });
}

bool runsCompiledCode(std::optional<compiler::machine::FrameRule> rule,
                      runtime::FloatEnvironmentPinning pinning) noexcept
{
    return rule.has_value() && pinning == runtime::FloatEnvironmentPinning::Pinned;
}

bool hostRunsCompiledCode() noexcept
{
    return runsCompiledCode(hostFrameRule(), HostFloatEnvironmentPinning);
}

bool hostRunsGuardPageCode() noexcept
{
    return hostRunsCompiledCode() && compiler::machine::offersGuardPages(HostArchitecture);
}

CompiledExecutor::StoreBinding::StoreBinding(runtime::Store& store, CompiledExecutor& executor):
    store { &store },
    gate { store },
    record { .store = &store,
             .executor = &executor,
             .gate = &gate,
             .codeIndex = &codeIndex,
             .preparedThreads = executor.config().preparedThreads.get(),
             .stackBounds = executor._stackBounds },
    state { lineAlignedState({ .interruptFlag = store.interrupter()->stepWordForGeneratedCode(),
                               .stubs = stubEntries().data(),
                               .dispatchRows = store.dispatchRows(),
                               .dispatchCapacity = store.dispatchCapacity(),
                               .executorState = &record,
                               .copyBytes = helperEntry<RuntimeHelper::CopyBytes>(),
                               .copyStored = helperEntry<RuntimeHelper::CopyStored>(),
                               .sharedCopyStored = helperEntry<RuntimeHelper::SharedCopyStored>(),
                               .sharedCopyBytes = runtime::hostSharedCopyEntry(),
                               .fillStored = helperEntry<RuntimeHelper::FillStored>(),
                               .sharedFillStored = helperEntry<RuntimeHelper::SharedFillStored>(),
                               .fillBytes = runtime::hostUnsharedFillEntry(),
                               .sharedFillBytes = runtime::hostSharedFillEntry(),
                               .typedHostFrame = { .abrupt = &record.abrupt, .runContext = &runTypedContext },
                               .gcHeap = &store.lendHeapViewToGeneratedCode(),
                               .shadowStackSave = shadowStackSaveOf(executor.config().shadowStacks) }) },
    contextSlots { store, state->contextSlots },
    stack { *executor._stackBounds }
{
    coverHostScratch(*state, record);
}

std::expected<std::unique_ptr<CompiledExecutor>, ExecutorError> CompiledExecutor::create(
    CompiledExecutorConfig config, runtime::StoreLimits const& limits, IStackBounds const& stackBounds)
{
    auto const rule = hostFrameRule();
    if (!rule)
        return std::unexpected { ExecutorError::NoBackendForHost }; // uncovered(no-backend-on-this-host)
    if (config.mode == runtime::ExecutionMode::Deterministic
        && config.nativeStackBytes < requiredNativeStack(*rule, limits, compiler::machine::WideValues::No))
        return std::unexpected { ExecutorError::GrantBelowRequired };
    if (!stackBounds.lowestUsableAddress())
        return std::unexpected { ExecutorError::StackBoundsUnavailable };
    return std::unique_ptr<CompiledExecutor> { new CompiledExecutor { std::move(config), stackBounds } };
}

CompiledExecutor::CompiledExecutor(CompiledExecutorConfig config, IStackBounds const& stackBounds) noexcept:
    _config { std::move(config) }, _stackBounds { &stackBounds }
{
}

CompiledExecutor::~CompiledExecutor() = default;

runtime::ExecutionEngine CompiledExecutor::engine() const noexcept
{
    return runtime::ExecutionEngine::Compiled;
}

CompiledExecutor::StoreBinding& CompiledExecutor::bindingOf(runtime::Store& store)
{
    if (_binding == nullptr)
        _binding = std::make_unique<StoreBinding>(store, *this);
    // One store's state: the depth count, the lease and the scratch are that store's.
    Require(_binding->store == &store);
    // The layout its guard-page code relies on is the one the store's memories provide.
    Require(store.guardPageLayout() == _config.guardPageLayout);
    return *_binding;
}

std::expected<void, runtime::InstantiationError> CompiledExecutor::admitModule(
    runtime::Store const& store, runtime::ModuleCode const* code) const
{
    // runtime::instantiate() checked the code's engine: the compiled engine's code is CompiledModuleCode.
    Require(code != nullptr && code->engine() == runtime::ExecutionEngine::Compiled);
    auto const* const compiled = static_cast<CompiledModuleCode const*>(code);
    if (_config.mode != runtime::ExecutionMode::Deterministic
        || compiled->compiled().wideValues == compiler::machine::WideValues::No)
        return {};
    // create() found the host's rule, and checked the narrow rate.
    auto const rule = hostFrameRule();
    Require(rule.has_value());
    auto const required = requiredNativeStack(*rule, store.limits(), compiler::machine::WideValues::Yes);
    if (_config.nativeStackBytes < required)
        return std::unexpected { runtime::InstantiationError { runtime::NativeGrantBelowRequired {
            .required = required, .granted = _config.nativeStackBytes } } };
    return {};
}

void CompiledExecutor::prepareInstance(runtime::Store& store, uint32_t moduleInstance) noexcept
{
    auto& binding = bindingOf(store);
    auto const& instance = store.moduleInstance(moduleInstance);
    // runtime::instantiate() checked the code's engine; the mode is the executor's to check.
    auto code = std::static_pointer_cast<CompiledModuleCode const>(instance.code);
    ISOLINE_INVARIANT(code != nullptr);
    auto const mode = code->mode();
    ISOLINE_INVARIANT(mode == _config.mode);
    // Guard-page code relies on the layout it was compiled for: the store's (bindingOf()), checked.
    auto const& compiled = code->compiled().config;
    ISOLINE_INVARIANT(compiled.boundsMode != compiler::BoundsMode::GuardPages
                      || std::optional { compiled.layout } == _config.guardPageLayout);
    auto prepared = std::make_unique<InstanceBinding>();
    for (auto const address: instance.memories)
        prepared->memories.push_back(&store.memory(address).view());
    for (auto const address: instance.tables)
        prepared->tables.push_back(&store.table(address).view());
    for (auto const address: instance.globals)
        prepared->globals.push_back(&store.global(address).cell);
    prepared->context =
        compiler::InstanceContext { .memory0 =
                                        prepared->memories.empty() ? nullptr : prepared->memories.front(),
                                    .memories = prepared->memories.data(),
                                    .tables = prepared->tables.data(),
                                    .globals = prepared->globals.data(),
                                    .typeIds = instance.types.data(),
                                    .functions = instance.functions.data(),
                                    .moduleInstance = moduleInstance,
                                    .tags = instance.tags.data(),
                                    .table0 = prepared->tables.empty() ? nullptr : prepared->tables.front() };
    // The instance's own functions, past its imports, run its code: their rows bound in one pass to the
    // entries the module's code computed once. A tail call through a row enters at the function's Dispatched
    // tail entry where the code has them.
    auto const entries = code->dispatchEntries();
    ISOLINE_INVARIANT(entries.size() <= instance.functions.size());
    if (!entries.empty())
        store.bindDispatch(instance.functions[instance.functions.size() - entries.size()],
                           moduleInstance,
                           entries,
                           &prepared->context);
    // A host function that instantiates mid-call reaches the new code through a shared table without
    // re-entering the trampoline (and its isb): this thread synchronizes here instead.
    code->synchronizeThisThread();
    // Its frames are walked by their return addresses (FrameWalker): the code is indexed where it is sealed.
    binding.codeIndex.add(code->compiled(), reinterpret_cast<std::uintptr_t>(code->at(0)));
    prepared->code = std::move(code);
    if (binding.instances.size() <= moduleInstance)
    {
        binding.instances.resize(std::size_t { moduleInstance } + 1);
        binding.record.instanceCode.resize(std::size_t { moduleInstance } + 1);
    }
    binding.record.instanceCode[moduleInstance] = prepared->code.get();
    // Its GC instructions' operands cross the host scratch (P20b): the next entry covers them
    // (storeOutgrewHostScratch()).
    if (instance.module != nullptr)
        binding.record.aggregateCells = std::max<std::size_t>(
            binding.record.aggregateCells, compiler::aggregateScratchCellsOf(*instance.module));
    binding.instances[moduleInstance] = std::move(prepared);
}

TypedTarget* CompiledExecutor::typedTarget(runtime::Store& store, runtime::FuncAddr function)
{
    auto& binding = bindingOf(store);
    if (auto const made = binding.typedTargets.find(function); made != binding.typedTargets.end())
        return &made->second;
    auto const& callee = store.function(function);
    if (callee.isHost() || callee.moduleInstance >= binding.instances.size()
        || binding.instances[callee.moduleInstance] == nullptr)
        return nullptr;
    auto const& instance = *binding.instances[callee.moduleInstance];
    auto const offset = instance.code->compiled().typedEntryOffsets.at(callee.codeIndex);
    if (offset == 0)
        return nullptr;
    if (binding.lane == nullptr)
        binding.lane = std::make_unique<TypedLane>(store,
                                                   *binding.state,
                                                   binding.record,
                                                   binding.invocations,
                                                   binding.stack,
                                                   *_stackBounds,
                                                   binding.codeIndex,
                                                   _config.nativeStackBytes,
                                                   _config.mode);
    if (binding.reentry == nullptr)
        binding.reentry =
            std::make_unique<ReentryLane>(store, *binding.state, binding.record, binding.codeIndex);
    auto const [made, isNew] = binding.typedTargets.emplace(
        function,
        TypedTarget { .lane = binding.lane.get(),
                      .reentry = binding.reentry.get(),
                      .record = { .state = binding.state.get(),
                                  .context = &instance.context,
                                  .function = instance.code->function(callee.codeIndex),
                                  .results = nullptr },
                      .entry = instance.code->at(offset),
                      .code = instance.code.get() });
    return &made->second;
}

std::expected<void, runtime::Abrupt> CompiledExecutor::invoke(runtime::Store& store,
                                                              runtime::FuncAddr function,
                                                              std::span<runtime::Value const> const& args,
                                                              std::span<runtime::Value> const& results)
{
    return enter(store, function, args, results, nullptr);
}

std::expected<void, runtime::Abrupt> CompiledExecutor::enter(runtime::Store& store,
                                                             runtime::FuncAddr function,
                                                             std::span<runtime::Value const> args,
                                                             std::span<runtime::Value> results,
                                                             compiler::EntryTrampoline trampoline)
{
    // The invocation's scope, its nesting limit and its step budget, is the entry's to open.
    Require(store.invocationDepth() > 0);
    auto& binding = bindingOf(store);
    auto const& callee = store.function(function);
    auto const& type = store.type(callee.typeId);
    // The caller's to check: arguments of the function's types, references in this store.
    Require(runtime::checkValues(store, args, type.params).has_value());
    Require(results.size() == type.results.size());
    auto& gate = binding.gate;
    if (auto const access = callee.contextSlot)
    {
        runtime::callContextSlot(store, *access, args, results);
        return {};
    }
    if (callee.isHost())
    {
        // The callee's entry in the reference's order: the FunctionEntry poll, then the host frame.
        auto steps = gate.reload();
        auto const polled = gate.poll(runtime::PollSite::FunctionEntry, steps);
        gate.commit(steps);
        if (!polled)
            return std::unexpected { runtime::Abrupt { polled.error() } };
        return runtime::callHostFunction(store, *this, callee, std::nullopt, args, results);
    }
    Require(callee.moduleInstance < binding.instances.size()
            && binding.instances[callee.moduleInstance] != nullptr);
    auto const& instance = *binding.instances[callee.moduleInstance];
    auto const& code = *instance.code;
    if constexpr (ThisBuildChecksContextThreads == ContextThreadCheck::Enforced)
        Require(code.contextSlots().empty() || store.contextSlots() != nullptr);
    auto cells = InlineCells<runtime::RawValue> { std::max(type.params.size(), type.results.size()) };
    auto const values = cells.cells();
    for (auto const [index, argument]: core::views::enumerate(args))
        values[static_cast<std::size_t>(index)] = runtime::encodeValue(argument);
    auto& state = *binding.state;
    auto& record = binding.record;
    if (storeOutgrewHostScratch(record))
        coverHostScratch(state, record);
    auto const stackAddress = currentStackAddress();
    // What the invocation saves on its own frame and both exits restore (Decision "Per-invocation state").
    auto const savedEntryStackPointer = state.entryStackPointer;
    auto const savedFaultResume = state.faultResume;
    auto const savedFloor = state.nativeStackFloor;
    auto const savedDepth = state.callDepthLeft;
    auto const savedPending = state.pending;
    auto const restore = [&] {
        state.entryStackPointer = savedEntryStackPointer;
        state.faultResume = savedFaultResume;
        state.nativeStackFloor = savedFloor;
        state.pending = savedPending;
    };
    // The stack this entry runs on (P12 D6): the thread's own, or a fiber's.
    auto& context = store.executionContext();
    auto& native = context.nativeStack();
    if (binding.invocations == 0)
    {
        // The first compiled invocation on any stack starts the depth count; every other one carries on
        // from it, so that the depth spans every invocation in progress, on every stack, suspended ones too.
        state.callDepthLeft = store.limits().maxCallDepth;
    }
    if (native.entries == 0)
    {
        // Only the outermost entry on this stack sets its limit; a nested one runs under the one its
        // outermost entry set, which the stack keeps (below). The range of a fiber stack Isoline placed is
        // the context's, never cached; the thread's own stack, and a fiber stack the system placed (no range:
        // WindowsFiber), are asked of the bounds through KnownStackBounds, which asks again for a stack
        // address outside the range it kept, as a fiber's is.
        auto const range = context.stackRange();
        Require(!range || range->contains(stackAddress));
        auto const lowest = range ? std::expected<std::uintptr_t, StackBoundsError> { range->lowest }
                                  : binding.stack.lowestUsableAddress(stackAddress, _config.nativeStackBytes);
        if (!lowest)
        {
            state.callDepthLeft = savedDepth;
            return unavailable(); // No limit can be set without the stack's end: nothing ran.
        }
        auto const floor = *lowest + static_cast<std::uintptr_t>(StubReserve);
        if (_config.mode == runtime::ExecutionMode::Deterministic
            && !hasRoom(stackAddress, floor, _config.nativeStackBytes))
        {
            state.callDepthLeft = savedDepth;
            return exhausted();
        }
        state.nativeStackFloor = nativeStackFloorOf(stackAddress, _config.nativeStackBytes, *lowest);
        native.stackFloor = state.nativeStackFloor;
    }
    else
    {
        // The state may hold another stack's floor: one whose compiled frames this stack's host call resumed,
        // and which suspended again before the call nested this entry.
        state.nativeStackFloor = native.stackFloor;
    }
    auto const& compiled = code.compiled();
    auto const codeIndex = callee.codeIndex;
    // The floor holds the stub reserve already: the entry and its adapter's area must fit above it.
    auto const entryBytes = EntryOverheadBytes + compiled.adapterAreaBytes.at(codeIndex);
    if (!hasRoom(stackAddress, state.nativeStackFloor, entryBytes))
    {
        restore();
        state.callDepthLeft = savedDepth;
        return exhausted();
    }
    auto const entryDepth = state.callDepthLeft;
    record.lent = gate.lend();
    auto const entryValues = record.lent.stackValues;
    state.stepsLeft = record.lent.steps;
    state.stackValuesLeft = entryValues;
    state.pending = {};
    // The invocation records its own exit frame, an outer one's restored however it ends (P5b D17, as
    // amended: here, not in the entry adapters, since every entry and every exit passes this frame), and
    // registers its frames' exception roots for its run (P5b D16), at the depth it runs at: counted first.
    auto const exitFrame = ExitFrameScope { state };
    // What other stacks gained while this one waited in its host calls (the CallHost stub's StackSwitch),
    // from here on: the share of the depth and the stack values that is not this entry's to give back.
    auto const entryForeignDepth = native.foreignCallDepth;
    auto const entryForeignValues = native.foreignStackValues;
    ++native.entries;
    ++binding.invocations;
    // The roots' depth is the stack's own: other stacks' invocations begin and end while this one waits in a
    // host call, never in LIFO order with it (P12 item 13). While it waits there, they walk from the exit
    // frame the call parked on the stack (P12 D6, #238).
    auto roots = CompiledRoots { binding.codeIndex, state, native };
    auto const registration = garbagecollection::RootSourceRegistration { store.rootSources(),
                                                                          roots,
                                                                          garbagecollection::InlineLink };
    auto const entry = trampoline != nullptr ? trampoline : code.trampoline();
    auto const status =
        entry(&state, &instance.context, code.adapter(codeIndex), code.function(codeIndex), values.data());
    --binding.invocations;
    --native.entries;
    // A host function that switched stacks switched back before it returned (StubCall).
    auto const& storeContext = std::as_const(store).executionContext();
    Require(&storeContext == &context);
    auto const foreignDepth = native.foreignCallDepth - entryForeignDepth;
    auto const foreignValues = native.foreignStackValues - entryForeignValues;
    if (status == std::to_underlying(compiler::EntryStatus::Pending))
    {
        // The frames the trap exit dropped gave nothing back: the entry's values are what is charged again,
        // and the depth is the entry's, each net of what other stacks gained meanwhile.
        state.stackValuesLeft = leftAfterOthers(entryValues, foreignValues, store.limits().maxStackValues);
        state.callDepthLeft =
            static_cast<uint32_t>(leftAfterOthers(entryDepth, foreignDepth, store.limits().maxCallDepth));
        gate.settle(record.lent,
                    runtime::Lease { .steps = state.stepsLeft, .stackValues = state.stackValuesLeft });
        auto const abrupt = abruptOf(state.pending, record);
        restore();
        return std::unexpected { abrupt };
    }
    Require(status == std::to_underlying(compiler::EntryStatus::Returned));
    Require(state.callDepthLeft == leftAfterOthers(entryDepth, foreignDepth, store.limits().maxCallDepth));
    gate.settle(record.lent,
                runtime::Lease { .steps = state.stepsLeft, .stackValues = state.stackValuesLeft });
    restore();
    for (auto const [index, result]: core::views::enumerate(type.results))
        results[static_cast<std::size_t>(index)] =
            runtime::decodeValue(values[static_cast<std::size_t>(index)], result);
    return {};
}

} // namespace isoline::execution
