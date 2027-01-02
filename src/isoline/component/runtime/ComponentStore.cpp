// SPDX-License-Identifier: Apache-2.0
#include <isoline/component/runtime/ComponentStore.hpp>

#include <core/Assert.hpp>
#include <core/Utils.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <new>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/api/Engine.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/runtime/AsyncBuiltins.hpp>
#include <isoline/component/runtime/Calls.hpp>
#include <isoline/component/runtime/RecordBytes.hpp>
#include <isoline/fiber/FiberBackend.hpp>
#include <isoline/fiber/FiberBackendChoice.hpp>
#include <isoline/fiber/FiberStackAllocator.hpp>
#include <isoline/fiber/ShadowStackAllocator.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/platform/ShadowStackStatus.hpp>
#include <isoline/platform/VirtualMemory.hpp>
#include <isoline/runtime/ExecutionContext.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/ListBlocks.hpp>
#include <isoline/runtime/Waiting.hpp>

namespace isoline::component::runtime
{

using canonical::Trap;
using canonical::TrapCode;
using canonical::trapOf;

namespace
{
    /// The index of @p sort in a frame's slots.
    [[nodiscard]] constexpr std::size_t sortIndex(binary::Sort sort) noexcept
    {
        return static_cast<std::size_t>(sort);
    }

    /// A failure of @p kind with @p detail.
    template <typename Detail = std::monostate>
    [[nodiscard]] std::unexpected<InstantiationFailure> fail(InstantiationFailureKind kind,
                                                             Detail detail = {})
    {
        return std::unexpected { InstantiationFailure { .kind = kind, .detail = std::move(detail) } };
    }

    /// What converting @p imports adds to a store, the root's code included: at most, as a code or a host
    /// resource type the store holds already is not added again.
    [[nodiscard]] ComponentRecords recordsOf(ResolvedImports const& imports)
    {
        auto records = ComponentRecords { .codes = 1 };
        for (auto const& value: imports.values)
        {
            if (auto const* const instance = std::get_if<HostInstanceImport>(&value))
            {
                records.instanceValues += 1;
                records.namedValues += instance->exports.size();
                records.hostNames += instance->exports.size();
            }
            else if (std::holds_alternative<HostResourceImport>(value))
                records.resourceTypes += 1;
            else if (std::holds_alternative<ComponentImport>(value))
                records.codes += 1;
        }
        return records;
    }

    /// The slot value an extern is.
    [[nodiscard]] SlotValue slotValueOf(isoline::api::Extern const& value)
    {
        return std::visit([](auto const& entity) { return SlotValue { entity }; }, value);
    }

    /// The entry named @p name of a list ordered by name.
    template <typename Entry>
    [[nodiscard]] Entry const* findByName(std::span<Entry const> entries, std::string_view name)
    {
        auto const found = std::ranges::lower_bound(
            entries, name, {}, [](Entry const& entry) { return std::string_view { entry.name }; });
        if (found == entries.end() || std::string_view { found->name } != name)
            return nullptr;
        return &*found;
    }

    /// A core export, by name.
    struct CoreExport
    {
        std::string_view name;      ///< Its name.
        isoline::api::Extern value; ///< The entity.
    };

    /// The store limits a component store's core store keeps to: its engine's, nesting at most
    /// maxNestedCalls invocations, which only ever tightens the engine's maxNestedInvocations: an
    /// embedder that chose a lower one for a small stack keeps it.
    /// Its waits suspend the current component thread's fiber (WaitPolicy::Suspend), through @p waits, so
    /// that the store's thread runs its other threads meanwhile, and never blocks.
    [[nodiscard]] isoline::api::StoreOptions storeOptions(isoline::api::Engine const& engine,
                                                          ComponentLimits const& limits,
                                                          ComponentStoreConfig const& config,
                                                          FiberWaitEnvironment& waits,
                                                          isoline::api::IDebuggerStops& stops) noexcept
    {
        auto store = engine.config().store;
        store.maxNestedInvocations = std::min(store.maxNestedInvocations, limits.maxNestedCalls);
        return isoline::api::StoreOptions { .limits = store,
                                            .observer = config.observer,
                                            .debugger = config.debugger,
                                            .debuggerStops = &stops,
                                            .waitPolicy = isoline::api::WaitPolicy::Suspend,
                                            .waitEnvironment = &waits };
    }

    /// A component store's core store, under @p options, collected by @p config's collector (CoreCollector).
    /// @param engine The engine.
    /// @param allocator Allocates every linear memory.
    /// @param options Its options (storeOptions()).
    /// @param config The component store's configuration.
    /// @param key The key to the constructor that takes a collector (ComponentRuntimeAccess::collectorKey()).
    /// @return The store.
    [[nodiscard]] std::unique_ptr<isoline::api::Store> coreStoreOf(isoline::api::Engine const& engine,
                                                                   isoline::api::IMemoryAllocator& allocator,
                                                                   isoline::api::StoreOptions const& options,
                                                                   ComponentStoreConfig const& config,
                                                                   isoline::api::CollectorKey key)
    {
        if (auto const factory = config.collector.factory(); factory != nullptr)
            return std::make_unique<isoline::api::Store>(engine, allocator, options, factory, key);
        return std::make_unique<isoline::api::Store>(engine, allocator, options);
    }

    /// The futex environment of a store's loop where @p engine runs threads, as an api::Store makes for
    /// itself (SystemWaitEnvironment::futexForOneStore()): an interrupt then ends the loop's park at once.
    /// @return It; null where the engine runs no threads or the host lacks the futex row.
    [[nodiscard]] std::unique_ptr<isoline::runtime::SystemWaitEnvironment> futexWaitOf(
        isoline::api::Engine const& engine) noexcept
    {
        auto const& config = engine.config();
        if (!config.features.has(isoline::Feature::Threads))
            return nullptr;
        return isoline::runtime::SystemWaitEnvironment::futexForOneStore(config.parkSpin);
    }

    /// The environment a store's loop parks through: its futex one, else its sliced one.
    [[nodiscard]] isoline::runtime::IWaitEnvironment& loopWaitOf(
        std::unique_ptr<isoline::runtime::SystemWaitEnvironment> const& futex,
        isoline::runtime::SystemWaitEnvironment& sliced) noexcept
    {
        if (futex != nullptr)
            return *futex;
        return sliced;
    }

    /// How a store of @p engine sizes and caps its threads (D4).
    [[nodiscard]] SchedulerConfig schedulerConfigOf(isoline::api::Engine const& engine,
                                                    ComponentLimits const& limits,
                                                    ConcurrencyConfig const& concurrency) noexcept
    {
        auto const& config = engine.config();
        return SchedulerConfig { .maxThreads = limits.maxThreads,
                                 .stackBytes = fiberStackBytesOf(config, limits),
                                 .stackBudgetBytes = limits.maxFiberStackBytes,
                                 .nestingCap = fiberNestingOf(config, limits).nesting,
                                 .concurrency = concurrency };
    }

    /// @p limits, which checkStoreLimits() must accept (checked): limits that refuse every thread refuse the
    /// store instead, before anything of it is made.
    /// @param limits The store's caps.
    /// @return A copy of them.
    [[nodiscard]] ComponentLimits checkedLimits(ComponentLimits const& limits)
    {
        Require(checkStoreLimits(limits).has_value());
        return limits;
    }

    /// The failure of an instantiation whose guest code, or whose poll, ended as @p error: a trap, or the
    /// host's failure.
    [[nodiscard]] std::unexpected<InstantiationFailure> failedAs(CallError error)
    {
        return std::visit(
            core::Overloaded {
                [](Trap& trap) { return fail(InstantiationFailureKind::Trap, std::move(trap)); },
                [](isoline::api::HostFailure failure) {
                    return fail(InstantiationFailureKind::HostFailure, failure);
                },
            },
            error);
    }

    /// The steps of identifying element types between two polls: a BulkPollBytes of their labels.
    constexpr auto IdentificationStepsPerPoll = uint64_t { isoline::api::BulkPollBytes / LabelBytesPerStep };

    /// The system's fiber stacks and what they are made of: systemFiberStacks()'s one instance.
    struct SystemFiberStackSource
    {
        isoline::platform::SystemVirtualMemory memory {}; ///< The address space the stacks are reserved in.
        /// The shadow stacks, where the process runs on one.
        fiber::SystemShadowStackAllocator shadowStacks {
            isoline::platform::makeSystemShadowStackStatus()->enforcement()
        };
        /// The stacks, placed as the host's fiber backend places them.
        fiber::SystemFiberStackAllocator stacks {
            memory, shadowStacks, fiber::fiberBackendRow(fiber::hostFiberBackend()).stackPlacement
        };
    };
} // namespace

isoline::runtime::FittedNesting fiberNestingOf(isoline::api::EngineConfig const& engine,
                                               ComponentLimits const& limits) noexcept
{
    return isoline::runtime::fittedNesting(engine.mode,
                                           limits.fiberHostReserveBytes,
                                           limits.maxNestedCalls,
                                           engine.store.maxNestedInvocations,
                                           isoline::runtime::buildHopCost());
}

uint64_t fiberStackBytesOf(isoline::api::EngineConfig const& engine, ComponentLimits const& limits) noexcept
{
    auto const guestBytes =
        engine.engine == isoline::api::ExecutionEngine::Compiled ? engine.nativeStackBytes : uint64_t { 0 };
    return guestBytes + fiberNestingOf(engine, limits).hostBytes;
}

fiber::IFiberStackAllocator& systemFiberStacks()
{
    // Made on first use, thread-safely: one shadow-stack probe per process, not one per store.
    static auto source = SystemFiberStackSource {};
    return source.stacks;
}

/// One instantiate() in progress: the explicit stack of frames (D1), the steps counted, and the root
/// imports converted to slot values.
struct ComponentStore::Instantiation
{
    /// A frame on the stack, with the step it runs next.
    struct Pending
    {
        Frame* frame = nullptr;  ///< The frame.
        std::size_t next = 0;    ///< Its next step.
        Frame* parent = nullptr; ///< The frame instantiating it; null for the root.
        InstantiateComponent const* instantiation = nullptr; ///< The parent's step; null for the root.
    };

    ComponentStore& store;
    std::vector<SlotValue> imports {}; ///< ResolvedImports::values, converted.
    std::vector<Pending> stack {};
    uint64_t steps = 0;               ///< Steps and slots charged against maxInstantiationSteps.
    uint64_t identificationSteps = 0; ///< Those of identifyEnds() since its last poll.

    /// Charges @p count steps, before what they count is done.
    [[nodiscard]] std::expected<void, InstantiationFailure> charge(uint64_t count)
    {
        if (count > store._limits.maxInstantiationSteps
                        - std::min<uint64_t>(steps, store._limits.maxInstantiationSteps))
            return fail(InstantiationFailureKind::LimitExceeded, ComponentLimit::InstantiationSteps);
        steps += count;
        return {};
    }

    /// Charges the identification of element types as steps, and polls the store as it goes.
    class IdentificationMeter final: public IIdentificationMeter
    {
      public:
        /// @param instantiation The instantiation it charges; outlives it.
        explicit IdentificationMeter(Instantiation& instantiation) noexcept: _in { &instantiation } {}

        [[nodiscard]] std::expected<void, InstantiationFailure> charge(uint64_t count) override
        {
            if (auto charged = _in->charge(count); !charged)
                return charged;
            _in->identificationSteps += count;
            while (_in->identificationSteps >= IdentificationStepsPerPoll)
            {
                _in->identificationSteps -= IdentificationStepsPerPoll;
                auto const polled = _in->store._store->poll(
                    isoline::api::BulkGranule { .bytes = isoline::api::BulkPollBytes });
                if (!polled)
                    return failedAs(fromCallError(polled.error(), _in->store._pendingTrap));
            }
            return {};
        }

      private:
        Instantiation* _in;
    };

    /// Identifies what the ends inside @p type carry, so that a call only compares identities.
    [[nodiscard]] std::expected<void, InstantiationFailure> identifyEnds(Frame& frame, types::TypeId type)
    {
        auto const& arena = frame.component.code->validated->types;
        if (!types::holds(arena[type].handles, types::HandleContent::End))
            return {};
        auto meter = IdentificationMeter { *this };
        return store._elementTypes.identify(arena, type, store._bindings[frame.instance], meter);
    }

    /// identifyEnds() of each parameter of @p type and its result; one test for a type that holds no end.
    [[nodiscard]] std::expected<void, InstantiationFailure> identifyEnds(Frame& frame,
                                                                         types::FunctionTypeId type)
    {
        auto const& function = frame.component.code->validated->types[type];
        if (!types::holds(function.handles, types::HandleContent::End))
            return {};
        // The walk over the parameters is a step each, one more for the result, before it begins: a function
        // type may have many parameters, and a component may lift it as often as it likes.
        auto meter = IdentificationMeter { *this };
        if (auto charged = meter.charge(function.params.size() + 1); !charged)
            return std::unexpected { std::move(charged.error()) };
        for (auto const& param: function.params)
            if (auto identified = identifyEnds(frame, param.second); !identified)
                return identified;
        return function.result ? identifyEnds(frame, *function.result)
                               : std::expected<void, InstantiationFailure> {};
    }

    /// identifyEnds() of every host function the root component exports, nested instances' included: one it
    /// re-exports is called in the types it exports it with, which no lift or lower identified (P12 Task 7b,
    /// carry 3). A lifted function's ends were identified by its lift, which charged their walk.
    /// @param frame The root's frame.
    /// @param instance Its instance value.
    [[nodiscard]] std::expected<void, InstantiationFailure> identifyExportedEnds(Frame& frame,
                                                                                 InstanceRef instance)
    {
        auto const& validated = *frame.component.code->validated;
        if (!validated.typeId)
            return {}; // uncovered(root-type-cap)
        auto const& arena = validated.types;
        auto pending = std::vector<std::pair<std::span<types::NamedExtern const>, InstanceRef>> {
            { arena[*validated.typeId].exports, instance }
        };
        while (!pending.empty())
        {
            auto const [exports, values] = pending.back();
            pending.pop_back();
            auto const named = store.exportsOf(values);
            for (auto const [position, entry]: core::views::enumerate(exports))
            {
                auto const* const value =
                    valueNamed(named, static_cast<std::size_t>(position), entry.name.str());
                if (value == nullptr)
                    continue; // uncovered(validated-slot)
                if (auto const* function = std::get_if<types::FunctionTypeId>(&entry.type))
                {
                    auto const* const callee = std::get_if<ComponentFunction>(value);
                    if (callee == nullptr || std::holds_alternative<LiftedRef>(*callee))
                        continue;
                    if (auto identified = identifyEnds(frame, *function); !identified)
                        return identified;
                }
                else if (auto const* nested = std::get_if<types::InstanceTypeId>(&entry.type))
                {
                    if (auto const* const ref = std::get_if<InstanceRef>(value))
                        pending.emplace_back(arena[*nested].exports, *ref);
                }
            }
        }
        return {};
    }

    /// The value @p named holds by @p name, looked for at @p position first: the plan exports in the order of
    /// the component's type, so the search is the exception.
    /// @return It; or null when none is named so.
    [[nodiscard]] static SlotValue const* valueNamed(std::span<NamedValue const> named,
                                                     std::size_t position,
                                                     std::string_view name) noexcept
    {
        if (position < named.size() && named[position].name == name)
            return &named[position].value;
        auto const found = std::ranges::find(named, name, &NamedValue::name);
        return found == named.end() ? nullptr : &found->value;
    }

    /// The plan @p frame runs.
    [[nodiscard]] static ComponentPlan const& planOf(Frame const& frame) noexcept
    {
        return frame.component.code->plans->plans[frame.component.plan];
    }

    /// The index spaces of the scope @p frame runs.
    [[nodiscard]] static validate::ScopeInfo const& scopeOf(Frame const& frame) noexcept
    {
        return frame.component.code->validated->scopes[frame.component.plan];
    }

    /// The slot of @p sort and @p index of @p frame.
    [[nodiscard]] static SlotValue& slot(Frame& frame, binary::Sort sort, uint32_t index) noexcept
    {
        auto& slots = frame.slots[sortIndex(sort)];
        ISOLINE_PRECONDITION(index < slots.size());
        return slots[index];
    }

    /// Creates a frame running @p component, counting its instance and charging its slots, and every record
    /// its plan is known to make, first.
    [[nodiscard]] std::expected<Frame*, InstantiationFailure> createFrame(ComponentRef component)
    {
        if (store._resources.instances().size() >= store._limits.maxComponentInstances)
            return fail(InstantiationFailureKind::LimitExceeded, ComponentLimit::ComponentInstances);
        auto const& plan = component.code->plans->plans[component.plan];
        auto slotCount = uint64_t { 0 };
        for (auto const count: plan.slots.bySort)
            slotCount += count;
        if (auto charged = charge(slotCount); !charged)
            return std::unexpected { std::move(charged.error()) };
        if (auto kept = store.chargeRecords(plan.fixedRecords); !kept)
            return std::unexpected { std::move(kept.error()) };
        auto& frame = store._frames.emplace_back();
        frame.component = component;
        for (auto const [index, count]: core::views::enumerate(plan.slots.bySort))
            frame.slots[index].resize(count);
        // D2: an instance runs its calls on fibers only where its plan may block, or where the store forces
        // it.
        frame.instance = store._resources.instances().add(
            store._fiberPolicy == FiberPolicy::Always ? CanBlock::Yes : plan.canBlock, plan.threadUse);
        store._bindings.emplace_back();
        store._roots.push_back(UnfinishedInstance);
        return &frame;
    }

    /// Binds @p resource to @p type in @p bindings, an entry of which is counted when it is a new one.
    [[nodiscard]] std::expected<void, InstantiationFailure> bindResource(ResourceBindings& bindings,
                                                                         types::ResourceTypeId resource,
                                                                         ResourceTypeIndex type)
    {
        if (!bindings.isBound(resource))
            if (auto kept = store.chargeRecords({ .bindings = 1 }); !kept)
                return kept;
        bindings.bind(resource, type);
        return {};
    }

    /// Binds the resources a filled slot names (D5): a resource type slot to its runtime type; an
    /// instance slot's resource exports, through every nested instance, each walk step charged.
    [[nodiscard]] std::expected<void, InstantiationFailure> bind(Frame& frame,
                                                                 binary::Sort sort,
                                                                 uint32_t index)
    {
        auto const& scope = scopeOf(frame);
        auto& bindings = store._bindings[frame.instance];
        auto const& value = slot(frame, sort, index);
        if (sort == binary::Sort::Type)
        {
            Require(index < scope.types.size());
            auto const* resource = std::get_if<types::ResourceTypeId>(&scope.types[index].type);
            if (resource == nullptr)
                return {};
            auto const* type = std::get_if<ResourceTypeIndex>(&value);
            if (type == nullptr)
                return fail(InstantiationFailureKind::ImportMismatch); // uncovered(validated-slot)
            return bindResource(bindings, *resource, *type);
        }
        if (sort != binary::Sort::Instance)
            return {};
        Require(index < scope.instances.size());
        auto const& arena = frame.component.code->validated->types;
        auto const* instance = std::get_if<InstanceRef>(&value);
        if (instance == nullptr)
        {
            // An instance of types only (D8) has no value: fine while none of its types is a resource.
            if (std::holds_alternative<std::monostate>(value)
                && arena[scope.instances[index]].resources == types::ResourceReference::None)
                return {};
            return fail(InstantiationFailureKind::ImportMismatch); // uncovered(validated-slot)
        }
        auto work = std::vector<std::pair<types::InstanceTypeId, InstanceRef>> { { scope.instances[index],
                                                                                   *instance } };
        while (!work.empty())
        {
            auto const [type, ref] = work.back();
            work.pop_back();
            auto const& info = arena[type];
            if (info.resources == types::ResourceReference::None)
                continue;
            if (auto charged = charge(info.exports.size()); !charged)
                return charged;
            auto const exports = store.exportsOf(ref);
            for (auto const& entry: info.exports)
            {
                auto const* found = findByName(exports, std::string_view { entry.name.str() });
                if (auto const* typeExtern = std::get_if<types::TypeExtern>(&entry.type))
                {
                    auto const* resource = std::get_if<types::ResourceTypeId>(&typeExtern->type);
                    if (resource == nullptr)
                        continue;
                    auto const* runtimeType =
                        found != nullptr ? std::get_if<ResourceTypeIndex>(&found->value) : nullptr;
                    if (runtimeType == nullptr)
                        return fail(InstantiationFailureKind::ImportMismatch);
                    if (auto bound = bindResource(bindings, *resource, *runtimeType); !bound)
                        return bound;
                }
                else if (auto const* nested = std::get_if<types::InstanceTypeId>(&entry.type))
                {
                    auto const* nestedRef =
                        found != nullptr ? std::get_if<InstanceRef>(&found->value) : nullptr;
                    if (nestedRef == nullptr)
                        return fail(InstantiationFailureKind::ImportMismatch);
                    work.emplace_back(*nested, *nestedRef);
                }
            }
        }
        return {};
    }

    /// Fills a slot and binds what it names.
    [[nodiscard]] std::expected<void, InstantiationFailure> fill(Frame& frame,
                                                                 binary::Sort sort,
                                                                 uint32_t index,
                                                                 SlotValue value)
    {
        slot(frame, sort, index) = std::move(value);
        return bind(frame, sort, index);
    }

    /// The canonical options @p options name in @p frame; the memory's pointer type its address type.
    [[nodiscard]] ResolvedOptions resolve(Frame& frame, std::span<binary::CanonOption const> options)
    {
        auto resolved = ResolvedOptions {};
        for (auto const& option: options)
        {
            switch (option.kind)
            {
                case binary::CanonOptionKind::Utf8:
                    resolved.encoding = canonical::StringEncoding::Utf8;
                    break;
                case binary::CanonOptionKind::Utf16:
                    resolved.encoding = canonical::StringEncoding::Utf16;
                    break;
                case binary::CanonOptionKind::Latin1Utf16:
                    resolved.encoding = canonical::StringEncoding::Latin1Utf16;
                    break;
                case binary::CanonOptionKind::Memory: {
                    resolved.memory =
                        std::get<isoline::api::Memory>(slot(frame, binary::Sort::CoreMemory, option.index));
                    auto const type = store._store->memoryType(*resolved.memory);
                    Require(type.has_value()); // the slot's memory is the store's
                    resolved.pointer = type->limits.addressType == isoline::binary::AddressType::I64
                                           ? canonical::PointerType::I64
                                           : canonical::PointerType::I32;
                }
                break;
                case binary::CanonOptionKind::Realloc:
                    resolved.realloc =
                        std::get<isoline::api::Function>(slot(frame, binary::Sort::CoreFunc, option.index));
                    break;
                case binary::CanonOptionKind::PostReturn:
                    resolved.postReturn =
                        std::get<isoline::api::Function>(slot(frame, binary::Sort::CoreFunc, option.index));
                    break;
                case binary::CanonOptionKind::Async: resolved.abi = canonical::AsyncOption::Async; break;
                case binary::CanonOptionKind::Callback:
                    resolved.callback =
                        std::get<isoline::api::Function>(slot(frame, binary::Sort::CoreFunc, option.index));
                    break;
            }
        }
        return resolved;
    }

    /// The side of a canonical definition of @p frame.
    [[nodiscard]] InstanceSide sideOf(Frame const& frame) const noexcept
    {
        auto const& validated = *frame.component.code->validated;
        return InstanceSide { .instance = frame.instance,
                              .arena = &validated.types,
                              .layouts = &validated.layouts,
                              .bindings = &store._bindings[frame.instance] };
    }

    /// Adds a core function to the core store.
    [[nodiscard]] std::expected<isoline::api::Function, InstantiationFailure> define(
        isoline::api::FuncType const& type, std::shared_ptr<isoline::api::IHostFunction> const& function)
    {
        auto defined = store._store->define(type, function);
        if (!defined)
            return fail(InstantiationFailureKind::CoreDefinition, defined.error());
        return *defined;
    }

    // One handler per PlanStep alternative.

    [[nodiscard]] std::expected<void, InstantiationFailure> run(Frame& frame, DefineCoreModule const& step)
    {
        auto const modules = frame.component.code->modules;
        Require(step.ordinal < modules.size());
        return fill(frame, binary::Sort::CoreModule, step.slot, modules[step.ordinal]);
    }

    [[nodiscard]] std::expected<void, InstantiationFailure> run(Frame& frame, DefineComponent const& step)
    {
        return fill(frame,
                    binary::Sort::Component,
                    step.slot,
                    ComponentRef { .code = frame.component.code, .plan = step.plan, .lexical = &frame });
    }

    [[nodiscard]] std::expected<void, InstantiationFailure> run(Frame& frame, ImportSlot const& step)
    {
        auto const& pending = stack.back();
        auto const& requirement = planOf(frame).imports[step.import];
        auto value = SlotValue {};
        if (pending.parent == nullptr)
            value = imports[step.import];
        else
        {
            // Arguments are ordered by name (ComponentPlan.hpp); an absent one is an instance of types only.
            auto const arguments = std::span<NamedSlot const> { pending.instantiation->arguments };
            if (auto const* argument = findByName(arguments, requirement.name))
                value = slot(*pending.parent, argument->item.sort, argument->item.index);
        }
        return fill(frame, step.sort, step.slot, std::move(value));
    }

    [[nodiscard]] std::expected<void, InstantiationFailure> run(Frame& frame, InstantiateCore const& step)
    {
        if (store._coreInstances >= store._limits.maxCoreInstances)
            return fail(InstantiationFailureKind::LimitExceeded, ComponentLimit::CoreInstances);
        auto const module =
            std::get<isoline::api::Module>(slot(frame, binary::Sort::CoreModule, step.module));
        if (auto kept = store.chargeRecords({ .coreInstances = 1, .coreExports = module.exports().size() });
            !kept)
            return kept;
        // The arguments by name, so each import finds its own in O(log n).
        auto arguments = std::vector<std::pair<std::string_view, uint32_t>> {};
        arguments.reserve(step.arguments.size());
        for (auto const& argument: step.arguments)
            arguments.emplace_back(argument.name, argument.coreInstance);
        std::ranges::sort(arguments);
        auto externs = std::vector<isoline::api::Extern> {};
        externs.reserve(module.imports().size());
        for (auto const& import: module.imports())
        {
            auto const argument = std::ranges::lower_bound(
                arguments, import.module, {}, [](auto const& entry) { return entry.first; });
            Require(argument != arguments.end() && argument->first == import.module);
            auto const instance =
                std::get<CoreInstanceRef>(slot(frame, binary::Sort::CoreInstance, argument->second));
            auto const& exports = store._coreInstanceExports[instance.index].exports;
            auto const found = std::ranges::lower_bound(
                exports, import.name, {}, &std::pair<std::string_view, isoline::api::Extern>::first);
            Require(found != exports.end() && found->first == import.name);
            externs.push_back(found->second);
        }
        ++store._coreInstances;
        // A start function is an implicitly sync call into its component instance (dont-block-start.wast;
        // Wasmtime 51's start_raw enters it as a sync-lifted call, with a GuestThread of its own, when the
        // module needs_startup): it runs under a task and seatless thread of its own, as
        // callGuestDestructor()'s call does, so its thread-reading built-ins read that thread, and its
        // blocking ones trap BlockSync. Its task, lent no borrow, resolves once it returned. A module without
        // one runs no code, and needs no room in the instance's thread table, which the threads of earlier
        // calls (a callback export a nested instance's start function called) may have filled.
        auto task = std::optional<TaskInProgress> {};
        if (isoline::api::ComponentRuntimeAccess::binaryOf(module).start)
        {
            auto begun = TaskInProgress::beginIn(
                task, store._resources.tasks(), store._scheduler, store.instanceState(frame.instance));
            if (!begun)
                return fail(InstantiationFailureKind::Trap, std::move(begun.error()));
        }
        auto instance = store._store->instantiateByPosition(module, externs);
        if (instance && task)
        {
            auto resolved = store._resources.tasks().resolve(task->id());
            Require(resolved.has_value());
        }
        if (!instance)
        {
            // A start function's failure is a component trap (or the host's failure), as a call's is.
            if (auto const* call = std::get_if<isoline::api::CallError>(&instance.error()))
                return failedAs(fromCallError(*call, store._pendingTrap));
            return fail(InstantiationFailureKind::CoreInstantiation, std::move(instance.error()));
        }
        // Defence in depth, as after a call's callee (Calls.cpp): a start function that succeeded left
        // nothing pending and the store live.
        if (auto pending = store._pendingTrap.take())
            return fail(InstantiationFailureKind::Trap, std::move(*pending)); // uncovered(defence)
        if (store._state == StoreState::LockedDown)
            return fail(InstantiationFailureKind::Trap, trapOf(TrapCode::CannotEnter)); // uncovered(defence)
        auto& value = store._coreInstanceExports.emplace_back();
        value.instance = *instance;
        value.exports.reserve(module.exports().size());
        for (auto const [index, description]: core::views::enumerate(module.exports()))
        {
            auto entity = instance->exportAt(static_cast<uint32_t>(index));
            Require(entity.has_value());
            value.exports.emplace_back(description.name, *entity);
        }
        std::ranges::sort(value.exports, {}, &std::pair<std::string_view, isoline::api::Extern>::first);
        return fill(frame,
                    binary::Sort::CoreInstance,
                    step.slot,
                    CoreInstanceRef { static_cast<uint32_t>(store._coreInstanceExports.size() - 1) });
    }

    [[nodiscard]] std::expected<void, InstantiationFailure> run(Frame& frame,
                                                                SynthesizeCoreInstance const& step)
    {
        auto& value = store._coreInstanceExports.emplace_back();
        value.exports.reserve(step.exports.size());
        for (auto const& entry: step.exports)
        {
            auto const& held = slot(frame, binary::sortOf(entry.sort), entry.slot);
            auto entity = std::visit(
                [](auto const& value) -> isoline::api::Extern {
                    if constexpr (std::is_constructible_v<isoline::api::Extern, decltype(value)>)
                        return isoline::api::Extern { value };
                    else
                    // uncovered-begin(validated-slot)
                    {
                        Require(false);
                        std::unreachable();
                    }
                    // uncovered-end(validated-slot)
                },
                held);
            value.exports.emplace_back(entry.name, std::move(entity));
        }
        std::ranges::sort(value.exports, {}, &std::pair<std::string_view, isoline::api::Extern>::first);
        return fill(frame,
                    binary::Sort::CoreInstance,
                    step.slot,
                    CoreInstanceRef { static_cast<uint32_t>(store._coreInstanceExports.size() - 1) });
    }

    [[nodiscard]] std::expected<void, InstantiationFailure> run(Frame& frame, LowerFunction const& step)
    {
        auto const* callee = std::get_if<ComponentFunction>(&slot(frame, binary::Sort::Func, step.function));
        if (callee == nullptr)
            return fail(InstantiationFailureKind::ImportMismatch); // uncovered(validated-slot)
        if (auto identified = identifyEnds(frame, step.type); !identified)
            return identified;
        auto const side = sideOf(frame);
        auto options = resolve(frame, step.options);
        auto const abi = options.abiOptions();
        auto function =
            std::make_shared<LoweredFunction>(store, side, step.type, std::move(options), *callee);
        auto defined = define(loweredCoreType(side, step.type, abi), function);
        if (!defined)
            return std::unexpected { std::move(defined.error()) };
        return fill(frame, binary::Sort::CoreFunc, step.slot, std::move(*defined));
    }

    [[nodiscard]] std::expected<void, InstantiationFailure> run(Frame& frame, LiftFunction const& step)
    {
        if (auto identified = identifyEnds(frame, step.type); !identified)
            return identified;
        auto core = std::get<isoline::api::Function>(slot(frame, binary::Sort::CoreFunc, step.coreFunction));
        store._lifted.push_back(LiftedFunction { .side = sideOf(frame),
                                                 .core = std::move(core),
                                                 .type = step.type,
                                                 .options = resolve(frame, step.options) });
        return fill(frame,
                    binary::Sort::Func,
                    step.slot,
                    ComponentFunction { LiftedRef { static_cast<uint32_t>(store._lifted.size() - 1) } });
    }

    [[nodiscard]] std::expected<void, InstantiationFailure> run(Frame& frame, DefineBuiltin const& step)
    {
        auto const& row = builtinHandlerRow(step.builtin);
        Require(row.support == BuiltinSupport::Implemented);
        auto type = ResourceTypeIndex {};
        if (row.operand == BuiltinOperand::ResourceType)
        {
            Require(!step.immediates.empty());
            auto const* resource =
                std::get_if<ResourceTypeIndex>(&slot(frame, binary::Sort::Type, step.immediates.front()));
            if (resource == nullptr)
                return fail(InstantiationFailureKind::ImportMismatch); // uncovered(validated-slot)
            type = *resource;
        }
        auto table = std::optional<isoline::api::Table> {};
        if (row.operand == BuiltinOperand::StartTable)
        {
            Require(step.immediates.size() == 2 && step.startType.has_value());
            auto const* found =
                std::get_if<isoline::api::Table>(&slot(frame, binary::Sort::CoreTable, step.immediates[1]));
            if (found == nullptr)
                return fail(InstantiationFailureKind::ImportMismatch); // uncovered(validated-slot)
            table = *found;
        }
        // An end's element type is identified once per store; a built-in's type no function passes is
        // identified here, before its factory asks for it (elementsOf()).
        if (row.operand == BuiltinOperand::EndType)
        {
            Require(step.valueType.has_value());
            if (auto identified = identifyEnds(frame, *step.valueType); !identified)
                return identified;
        }
        auto const builtin = row.factory(BuiltinBinding { .host = store,
                                                          .builtin = step.builtin,
                                                          .instance = frame.instance,
                                                          .type = type,
                                                          .side = sideOf(frame),
                                                          .options = resolve(frame, step.options),
                                                          .valueType = step.valueType,
                                                          .table = std::move(table),
                                                          .immediates = step.immediates,
                                                          .startType = step.startType,
                                                          .store = &store });
        auto defined = define(builtin.type, builtin.function);
        if (!defined)
            return std::unexpected { std::move(defined.error()) };
        return fill(frame, binary::Sort::CoreFunc, step.slot, std::move(*defined));
    }

    [[nodiscard]] std::expected<void, InstantiationFailure> run(Frame& frame, DefineResourceType const& step)
    {
        auto destructor = std::optional<isoline::api::Function> {};
        if (step.destructor)
            destructor =
                std::get<isoline::api::Function>(slot(frame, binary::Sort::CoreFunc, *step.destructor));
        auto type = store._resources.types().create(
            GuestImplementor { .componentInstance = frame.instance,
                               .destructor = std::move(destructor),
                               .rep = (*sideOf(frame).arena)[step.resource].rep });
        if (!type)
            return fail(InstantiationFailureKind::Trap, std::move(type.error()));
        return fill(frame, binary::Sort::Type, step.slot, *type);
    }

    [[nodiscard]] std::expected<void, InstantiationFailure> run(Frame& frame, AliasSlot const& step)
    {
        auto value = std::visit(
            core::Overloaded {
                [&](InstanceExport const& source) -> std::expected<SlotValue, InstantiationFailure> {
                    auto const& held = slot(frame, binary::Sort::Instance, source.instance);
                    // An instance of types only exports no value; fill() checks the type needs none.
                    if (std::holds_alternative<std::monostate>(held))
                        return SlotValue {};
                    auto const* instance = std::get_if<InstanceRef>(&held);
                    if (instance == nullptr)
                        return fail(InstantiationFailureKind::ImportMismatch); // uncovered(validated-slot)
                    auto const* found = findByName(store.exportsOf(*instance), source.name);
                    if (found == nullptr)
                        return fail(InstantiationFailureKind::ImportMismatch); // uncovered(validated-slot)
                    return found->value;
                },
                [&](CoreInstanceExport const& source) -> std::expected<SlotValue, InstantiationFailure> {
                    auto const instance = std::get<CoreInstanceRef>(
                        slot(frame, binary::Sort::CoreInstance, source.coreInstance));
                    auto const& exports = store._coreInstanceExports[instance.index].exports;
                    auto const found =
                        std::ranges::lower_bound(exports,
                                                 std::string_view { source.name },
                                                 {},
                                                 &std::pair<std::string_view, isoline::api::Extern>::first);
                    Require(found != exports.end() && found->first == source.name);
                    return slotValueOf(found->second);
                },
                [&](OuterSlot const& source) -> std::expected<SlotValue, InstantiationFailure> {
                    // The lexical chain: the frames the components were defined in, never the
                    // instantiating ones.
                    auto const* outer = &frame;
                    for ([[maybe_unused]] auto const level: std::views::iota(uint32_t { 0 }, source.count))
                    {
                        outer = outer->component.lexical;
                        Require(outer != nullptr);
                    }
                    auto const& slots = outer->slots[sortIndex(step.sort)];
                    Require(source.slot < slots.size());
                    return slots[source.slot];
                },
            },
            step.source);
        if (!value)
            return std::unexpected { std::move(value.error()) }; // uncovered(validated-slot)
        return fill(frame, step.sort, step.slot, std::move(*value));
    }

    [[nodiscard]] std::expected<void, InstantiationFailure> run(Frame& frame,
                                                                InstantiateComponent const& step)
    {
        auto const* component =
            std::get_if<ComponentRef>(&slot(frame, binary::Sort::Component, step.component));
        if (component == nullptr)
            return fail(InstantiationFailureKind::ImportMismatch); // uncovered(validated-slot)
        auto child = createFrame(*component);
        if (!child)
            return std::unexpected { std::move(child.error()) };
        stack.push_back(Pending { .frame = *child, .next = 0, .parent = &frame, .instantiation = &step });
        return {};
    }

    [[nodiscard]] std::expected<void, InstantiationFailure> run(Frame& frame, SynthesizeInstance const& step)
    {
        auto exports = std::vector<NamedValue> {};
        exports.reserve(step.exports.size());
        for (auto const& entry: step.exports)
            exports.push_back(
                NamedValue { .name = entry.name, .value = slot(frame, entry.item.sort, entry.item.index) });
        return fill(frame, binary::Sort::Instance, step.slot, store.addInstance(std::move(exports)));
    }

    [[nodiscard]] std::expected<void, InstantiationFailure> run(Frame& frame, ExportSlot const& step)
    {
        return fill(frame, step.sort, step.slot, slot(frame, step.sort, step.source));
    }

    /// Binds the forwarded imports of @p frame's plan (Forwarding.hpp), every core instance of the plan made,
    /// so every table its forwarders call through is filled for good.
    void bindForwardedImports(Frame& frame)
    {
        for (auto const& forwarded: frame.component.code->forwarding[frame.component.plan])
        {
            auto const instance =
                std::get<CoreInstanceRef>(slot(frame, binary::Sort::CoreInstance, forwarded.coreInstance));
            // An element the plan left empty, or filled with a function of another type, keeps its forwarder,
            // whose call traps as it always would have.
            std::ignore = store._store->bindForwarder(isoline::api::ComponentRuntimeAccess::forwarderKey(),
                                                      *store._coreInstanceExports[instance.index].instance,
                                                      forwarded.function);
        }
    }

    /// Ends the frame on top of the stack: its exports become an instance value, held by its parent's
    /// slot.
    [[nodiscard]] std::expected<void, InstantiationFailure> finish()
    {
        auto const pending = stack.back();
        stack.pop_back();
        auto& frame = *pending.frame;
        auto const& plan = planOf(frame);
        bindForwardedImports(frame);
        auto exports = std::vector<NamedValue> {};
        exports.reserve(plan.exports.size());
        for (auto const& binding: plan.exports)
            exports.push_back(NamedValue { .name = binding.name,
                                           .value = slot(frame, binding.item.sort, binding.item.index) });
        auto const instance = store.addInstance(std::move(exports));
        store._roots[frame.instance] = instance;
        if (pending.parent == nullptr)
            return identifyExportedEnds(frame, instance);
        return fill(*pending.parent, binary::Sort::Instance, pending.instantiation->slot, instance);
    }
};

std::expected<void, CallError> StoreCompletions::drain()
{
    if (!_store->completions().hasPosted())
        return recheckStore(*_store);
    // A work may call an export whose loop drains, and so on, with no guest frame between two drains: only
    // this counts them.
    auto const entered = _store->coreStore().enterHostWork(_key);
    if (!entered)
        return std::unexpected { CallError { canonical::fromCore(entered.error()) } };
    if (auto drained = _store->completions().drain(*_store); !drained)
        return std::unexpected { std::move(drained.error()) };
    // A work may have called a guest that trapped, and dropped the error: no thread may run after that.
    return recheckStore(*_store);
}

uint32_t StoreCompletions::outstanding() const noexcept
{
    // A host peer's record stays open for the end's life; only one that answered Pending awaits a wake (D11).
    // A closed queue counts none (its records released) while the ends may still be there.
    auto const open = _store->completions().outstanding();
    auto const idle = _store->ends().idleHostPeers();
    return open > idle ? open - idle : 0;
}

uint32_t StoreCompletions::outstandingOf(uint32_t instance) const noexcept
{
    return _store->hostCalls().outstandingOf(instance) + _store->ends().awaitedHostPeersOf(instance);
}

std::expected<void, CallError> StoreCompletions::wait(SuspendedWaits const& suspended)
{
    // The loop's own environment, never the core store's: that one suspends fibers, and the loop runs on
    // none.
    auto& environment = _store->loopWaitEnvironment();
    auto const& interrupter = *_store->coreStore().interrupter();
    auto record = isoline::runtime::WaitRecord { .waiter = &environment.waiter() };
    // Until the earliest suspended wait's deadline, on the clock that deadline was measured on.
    auto const deadline = suspended.earliestDeadline == isoline::runtime::MonotonicForever
                              ? isoline::runtime::ParkDeadline {}
                              : isoline::runtime::ParkDeadline { .until = suspended.earliestDeadline,
                                                                 .readAt = environment.clock().now() };
    auto const wakes = suspended.count != 0 ? LoopWakes::AlsoWake : LoopWakes::CompletionsOnly;
    {
        auto const attached = _store->completions().attach(record, wakes);
        environment.waiter().park(record, deadline, interrupter);
    }
    if (interrupter.state() == isoline::runtime::InterruptState::Interrupted)
        return std::unexpected { CallError { trapOf(TrapCode::Interrupted) } };
    return {};
}

isoline::runtime::MonotonicTime StoreCompletions::now() const noexcept
{
    return _store->loopWaitEnvironment().clock().now();
}

void StoreCompletions::wake() noexcept
{
    _store->completions().wake();
}

void ComponentStore::undeliver(std::span<canonical::ResourceValue const> owns, OwnHolder holder) noexcept
{
    if (owns.empty())
        return;
    if (holder == OwnHolder::Host && _hostOwns != nullptr)
        _hostOwns->returned(owns);
    else
        _resources.adoptOrphans(owns);
}

ComponentStore::ComponentStore(isoline::api::Engine const& engine,
                               isoline::api::IMemoryAllocator& allocator,
                               ComponentStoreConfig const& config):
    _limits { checkedLimits(config.limits) },
    _hostOwns { config.hostOwns },
    _identity { engine.identity() },
    _futexWait { futexWaitOf(engine) },
    _slicedWait { engine.config().waitInterruptSlice },
    _fiberWait { loopWaitOf(_futexWait, _slicedWait), _scheduler, _pendingTrap },
    _store { coreStoreOf(engine,
                         allocator,
                         storeOptions(engine, _limits, config, _fiberWait, *this),
                         config,
                         isoline::api::ComponentRuntimeAccess::collectorKey()) },
    _resources { _limits },
    _liveBytes { std::make_shared<canonical::LiveBytesBudget>(_limits.maxLiveValueBytes) },
    _waitables { *_liveBytes },
    _elementTypes { *_liveBytes },
    _ends { *_liveBytes },
    _fiberBudget { config.fiberStacks != nullptr ? *config.fiberStacks : systemFiberStacks(),
                   _limits.maxFiberStackBytes,
                   _limits.fiberHostReserveBytes },
    _fiberPool { _fiberBudget, fiber::FiberPoolConfig {} },
    _switcher { *_store, isoline::api::ComponentRuntimeAccess::executionContextKey(), _pendingTrap },
    _completions { CompletionQueue::create(_liveBytes, config.waker) },
    _hostCalls { *_completions },
    _hostCompletions { *this, isoline::api::ComponentRuntimeAccess::executionContextKey() },
    _scheduler { schedulerConfigOf(engine, _limits, config.concurrency),
                 _switcher,
                 fiber::backendOf(fiber::hostFiberBackend()),
                 _fiberPool,
                 _hostCompletions },
    _fiberPolicy { config.concurrency.fibers() }
{
}

ComponentStore::~ComponentStore()
{
    // D13 and reconciliation item 9: no guest code runs again, every suspended thread's frames end, and only
    // then go the records they may still name.
    lockDown();
    releaseRecords();
    // The host calls' records go with the tasks; a completion posting after this does nothing.
    _hostCalls.endAll();
    _completions->close();
    _liveBytes->release(_hostNameBytes);
}

uint64_t ComponentStore::listSlackBytesBound() noexcept
{
    // Every deque of the store, of its resources and of its completions.
    return isoline::runtime::Store::listSlackBytesBound()
           + isoline::runtime::listSlackBytes<ComponentCode,
                                              Frame,
                                              ResourceBindings,
                                              LiftedFunction,
                                              CoreInstanceExports,
                                              std::vector<NamedValue>,
                                              std::string,
                                              ComponentInstanceState,
                                              CompletionRecord>();
}

std::string_view ComponentStore::exportNameOf(LiftedFunction const* function) const noexcept
{
    if (function == nullptr)
        return {};
    // An instance is made after those it is made of: the outermost comes last.
    for (auto const& exports: _instanceValues | std::views::reverse)
        for (auto const& [name, value]: exports)
            if (auto const* const exported = std::get_if<ComponentFunction>(&value))
                if (auto const* const ref = std::get_if<LiftedRef>(exported);
                    ref != nullptr && &lifted(*ref) == function)
                    return name;
    return {};
}

std::vector<GuestThread> ComponentStore::guestThreads() const
{
    auto list = std::vector<GuestThread> {};
    if (_stop && _stop->hostStack)
    {
        auto const runs = _scheduler.currentThread() == nullptr;
        list.push_back(GuestThread { .id = HostStackThread,
                                     .state = runs ? GuestThreadState::Running : GuestThreadState::Waiting,
                                     .waitsFor = runs ? GuestWait::Nothing : GuestWait::Call,
                                     .stack = _stop->hostStack });
    }
    _scheduler.forEachThread([&](Thread const& thread, GuestThreadState state) {
        auto const waitsFor = [&] {
            switch (state)
            {
                case GuestThreadState::Running: return GuestWait::Nothing;
                case GuestThreadState::Ready: return GuestWait::Turn;
                case GuestThreadState::Waiting:
                case GuestThreadState::Suspended: break;
            }
            return thread.waitsFor();
        }();
        list.push_back(GuestThread { .id = thread.id(),
                                     .state = state,
                                     .waitsFor = waitsFor,
                                     .function = std::string { exportNameOf(thread.task().function()) },
                                     .index = thread.index(),
                                     .stack = thread.stack() });
    });
    return list;
}

void ComponentStore::stopBegan(std::optional<isoline::api::StackId> hostStack) noexcept
{
    _stop = Stop { .trap = _pendingTrap.take(), .state = _state, .hostStack = hostStack };
    _scheduler.hold();
}

void ComponentStore::callBegins() noexcept
{
    _ends.keepCopies();
    _waitables.keepAll();
    _hostCalls.keepAll();
}

isoline::api::DebuggerCallEnd ComponentStore::callEnded(isoline::api::DebuggerCallOutcome outcome) noexcept
{
    ISOLINE_PRECONDITION(_stop.has_value());
    std::ignore = _pendingTrap.take();
    if (outcome == isoline::api::DebuggerCallOutcome::Failed)
        _scheduler.unwindMadeSinceHold();
    else
        _scheduler.keepMadeSinceHold();
    _state = _stop->state;
    if (outcome == isoline::api::DebuggerCallOutcome::Failed)
    {
        // Once the threads that waited are gone. What the host completes from now on finds nobody.
        _ends.abandonNewCopies();
        _waitables.abandonNew();
        _hostCalls.abandonNew();
        std::ignore = _pendingTrap.take();
    }
    return _scheduler.takeRefusal() == WaitRefusal::Refused ? isoline::api::DebuggerCallEnd::WaitRefused
                                                            : isoline::api::DebuggerCallEnd::Ended;
}

void ComponentStore::stopEnded() noexcept
{
    ISOLINE_PRECONDITION(_stop.has_value());
    _scheduler.letGo();
    std::ignore = _pendingTrap.take();
    if (_stop->trap)
        _pendingTrap.raise(*std::move(_stop->trap));
    _stop.reset();
}

void ComponentStore::unwindIfLockedDown() noexcept
{
    if (_state != StoreState::LockedDown || _hostActiveCalls != 0 || _scheduler.currentThread() != nullptr)
        return;
    // The entry that saw the trap took it: the unwind runs no guest code, so nothing may raise another.
    ISOLINE_PRECONDITION(!_pendingTrap.isPending());
    // The store's end then finds nothing more to release.
    releaseRecords();
    ISOLINE_INVARIANT(!_pendingTrap.isPending());
}

void ComponentStore::releaseRecords() noexcept
{
    ISOLINE_PRECONDITION(_state == StoreState::LockedDown);
    // An entry of its own until everything is released: a host destructor it runs finds the store busy.
    auto const active = ActiveCall { *this };
    {
        // A thread blocked inside a guest call resumes on its fiber's context with invocations in progress,
        // which charge a running step budget (P12 D6): the unwind holds one, as a host entry would.
        auto const scope = _store->openInvocation();
        _scheduler.unwindAll();
    }
    // The calls of the unwound threads end with them, unresolved; then go the records they named.
    _resources.tasks().endAll();
    _hostCalls.endAll();
    _ends.endCopies();
    _resources.releaseHandles();
    _ends.destroyAll();
    _waitables.destroyAll();
}

std::expected<uint32_t, InstantiationFailure> ComponentStore::instantiate(
    ComponentCode const& code, ResolvedImports const& imports) noexcept
{
    // Every refusal before the first step changes nothing, so none locks down.
    if (_scheduler.currentThread() != nullptr || _hostActiveCalls > 0)
        return fail(InstantiationFailureKind::Reentrant);
    if (_state == StoreState::LockedDown)
        return fail(InstantiationFailureKind::LockedDown);
    if (code.engine != _identity)
        return fail(InstantiationFailureKind::EngineMismatch);
    if (auto checked = checkImports(code, imports); !checked)
        return std::unexpected { std::move(checked.error()) };
    if (_resources.instances().size() >= _limits.maxComponentInstances)
        return fail(InstantiationFailureKind::LimitExceeded, ComponentLimit::ComponentInstances);
    // The host's export names are copied for the store's life: charged last of the refusals, so a
    // refusal changes nothing.
    auto nameBytes = uint64_t { 0 };
    for (auto const& value: imports.values)
        if (auto const* instance = std::get_if<HostInstanceImport>(&value))
            for (auto const& entry: instance->exports)
                nameBytes += entry.first.size();
    if (!_liveBytes->charge(nameBytes))
        return fail(InstantiationFailureKind::LimitExceeded, ComponentLimit::LiveValueBytes);
    if (auto kept = chargeRecords(recordsOf(imports)); !kept)
    {
        _liveBytes->release(nameBytes);
        return std::unexpected { std::move(kept.error()) };
    }
    _hostNameBytes += nameBytes;
    _state = StoreState::Instantiating;
    auto result = std::expected<uint32_t, InstantiationFailure> {};
    try
    {
        // Its start functions' frames, and those of every call under them, are live on the host's stack.
        auto const active = ActiveCall { *this };
        result = run(code, imports);
    }
    catch (std::bad_alloc const&)
    {
        // uncovered-begin(host-memory)
        result = fail(InstantiationFailureKind::HostMemoryExhausted);
    }
    // uncovered-end(host-memory)
    catch (std::length_error const&)
    {
        // uncovered-begin(host-memory)
        // A container asked for more than its max_size(): a memory refusal, as std::bad_alloc is.
        result = fail(InstantiationFailureKind::HostMemoryExhausted);
    }
    // uncovered-end(host-memory)
    if (_state == StoreState::Instantiating)
        _state = StoreState::Live;
    if (!result)
    {
        lockDown();
        unwindIfLockedDown();
    }
    return result;
}

std::expected<void, InstantiationFailure> ComponentStore::checkImports(ComponentCode const& code,
                                                                       ResolvedImports const& imports) const
{
    auto const& plan = code.plans->plans.front();
    auto const& scope = code.validated->scopes.front();
    auto const mismatch = [](uint32_t import) {
        return fail(InstantiationFailureKind::ImportMismatch, import);
    };
    if (imports.imports.size() != plan.imports.size())
        return mismatch(static_cast<uint32_t>(std::min(imports.imports.size(), plan.imports.size())));
    // Each value names only values before it, so converting them in order never recurses.
    for (auto const [position, value]: core::views::enumerate(imports.values))
    {
        auto const index = static_cast<uint32_t>(position);
        if (auto const* instance = std::get_if<HostInstanceImport>(&value))
        {
            for (auto const& entry: instance->exports)
                if (entry.second >= index)
                    return mismatch(index);
        }
        else if (auto const* existing = std::get_if<InstanceRef>(&value))
        {
            if (existing->index >= _instanceValues.size())
                return mismatch(index);
        }
        else if (auto const* component = std::get_if<ComponentImport>(&value))
        {
            if (component->code.engine != _identity)
                return mismatch(index);
        }
    }
    // The host resource types the imports mint, each identity once, fit the cap: checked before any is.
    auto identities = std::vector<HostResourceIdentity const*> {};
    for (auto const& value: imports.values)
        if (auto const* resource = std::get_if<HostResourceImport>(&value);
            resource != nullptr && !_hostResources.contains(resource->identity.get()))
            identities.push_back(resource->identity.get());
    std::ranges::sort(identities);
    auto const fresh = static_cast<uint64_t>(
        std::ranges::distance(identities.begin(), std::ranges::unique(identities).begin()));
    if (fresh
        > _limits.maxResourceTypes - std::min<uint64_t>(_resources.types().size(), _limits.maxResourceTypes))
        return fail(InstantiationFailureKind::LimitExceeded, ComponentLimit::ResourceTypes);
    for (auto const [position, requirement]: core::views::enumerate(plan.imports))
    {
        auto const import = static_cast<uint32_t>(position);
        auto const valueIndex = imports.imports[position];
        if (valueIndex >= imports.values.size())
            return mismatch(import);
        auto const& value = imports.values[valueIndex];
        auto fits = false;
        switch (requirement.sort)
        {
            case binary::Sort::Func:
                fits = std::visit(
                    core::Overloaded {
                        [](std::shared_ptr<IHostCallee> const& callee) { return callee != nullptr; },
                        [](std::shared_ptr<IAsyncHostCallee> const& callee) { return callee != nullptr; },
                        [](auto const&) { return false; },
                    },
                    value);
                break;
            case binary::Sort::CoreModule: fits = std::holds_alternative<isoline::api::Module>(value); break;
            case binary::Sort::Component: fits = std::holds_alternative<ComponentImport>(value); break;
            case binary::Sort::Instance:
                fits = std::holds_alternative<HostInstanceImport>(value)
                       || std::holds_alternative<InstanceRef>(value)
                       || std::holds_alternative<std::monostate>(value);
                break;
            case binary::Sort::Type:
                fits = std::holds_alternative<types::ResourceTypeId>(scope.types[requirement.slot].type)
                           ? std::holds_alternative<HostResourceImport>(value)
                           : std::holds_alternative<std::monostate>(value);
                break;
            default: fits = false; break; // uncovered(validated-slot)
        }
        if (!fits)
            return mismatch(import);
    }
    return {};
}

std::expected<SlotValue, InstantiationFailure> ComponentStore::importValue(
    ResolvedValue const& value, std::span<SlotValue const> converted)
{
    return std::visit(
        core::Overloaded {
            [](std::monostate) -> std::expected<SlotValue, InstantiationFailure> { return SlotValue {}; },
            [](std::shared_ptr<IHostCallee> const& callee) -> std::expected<SlotValue, InstantiationFailure> {
                return SlotValue { ComponentFunction { callee } };
            },
            [](std::shared_ptr<IAsyncHostCallee> const& callee)
                -> std::expected<SlotValue, InstantiationFailure> {
                return SlotValue { ComponentFunction { callee } };
            },
            [this](HostResourceImport const& resource) -> std::expected<SlotValue, InstantiationFailure> {
                return hostResourceType(resource).transform(
                    [](ResourceTypeIndex type) { return SlotValue { type }; });
            },
            [](isoline::api::Module const& module) -> std::expected<SlotValue, InstantiationFailure> {
                return SlotValue { module };
            },
            [this](ComponentImport const& component) -> std::expected<SlotValue, InstantiationFailure> {
                return SlotValue { ComponentRef {
                    .code = &keep(component.code), .plan = 0, .lexical = nullptr } };
            },
            [&](HostInstanceImport const& instance) -> std::expected<SlotValue, InstantiationFailure> {
                // Its exports precede it (checkImports()), so they are converted already.
                auto exports = std::vector<NamedValue> {};
                exports.reserve(instance.exports.size());
                for (auto const& [name, index]: instance.exports)
                    exports.push_back(
                        NamedValue { .name = _hostNames.emplace_back(name), .value = converted[index] });
                return SlotValue { addInstance(std::move(exports)) };
            },
            [](InstanceRef instance) -> std::expected<SlotValue, InstantiationFailure> {
                return SlotValue { instance };
            },
        },
        value);
}

std::expected<ResourceTypeIndex, InstantiationFailure> ComponentStore::hostResourceType(
    HostResourceImport const& resource)
{
    // One runtime type per identity token: copies of one host type are one type (D8).
    if (auto const found = _hostResources.find(resource.identity.get()); found != _hostResources.end())
        return found->second;
    auto type = _resources.types().create(
        HostImplementor { .identity = resource.identity, .destructor = resource.destructor });
    if (!type)
        return fail(InstantiationFailureKind::Trap, std::move(type.error())); // uncovered(prechecked)
    _hostIdentities.push_back(resource.identity);
    _hostResources.emplace(resource.identity.get(), *type);
    return *type;
}

std::expected<void, InstantiationFailure> ComponentStore::chargeRecords(ComponentRecords const& records)
{
    auto const charged = _store->chargeInstanceBytes(isoline::api::ComponentRuntimeAccess::instanceBytesKey(),
                                                     componentRecordBytes(records));
    if (!charged)
        // As the core store reports the same limit for a module instance.
        return fail(InstantiationFailureKind::CoreInstantiation,
                    isoline::api::InstantiateError { charged.error() });
    return {};
}

ComponentCode const& ComponentStore::keep(ComponentCode const& code)
{
    auto const key = std::pair { code.owner.get(), code.plans };
    if (auto const found = _codeIndex.find(key); found != _codeIndex.end())
        return _codes[found->second];
    auto const& kept = _codes.emplace_back(code);
    _codeIndex.emplace(key, _codes.size() - 1);
    return kept;
}

InstanceRef ComponentStore::addInstance(std::vector<NamedValue> exports)
{
    std::ranges::sort(exports, {}, &NamedValue::name);
    _instanceValues.push_back(std::move(exports));
    return InstanceRef { static_cast<uint32_t>(_instanceValues.size() - 1) };
}

std::expected<uint32_t, InstantiationFailure> ComponentStore::run(ComponentCode const& code,
                                                                  ResolvedImports const& imports)
{
    // One invocation for every core instantiation: their start functions share one step budget, the
    // budget of the scope an embedder opened around this, if any.
    auto const scope = _store->openInvocation();
    auto instantiation = Instantiation { .store = *this };

    // The imports first, in order, so an instance's exports are converted before it.
    instantiation.imports.reserve(imports.values.size());
    for (auto const& value: imports.values)
    {
        auto converted = importValue(value, instantiation.imports);
        if (!converted)
            return std::unexpected { std::move(converted.error()) }; // uncovered(prechecked)
        instantiation.imports.push_back(std::move(*converted));
    }
    // ImportSlot reads the root's imports by import index.
    auto rootImports = std::vector<SlotValue> {};
    rootImports.reserve(imports.imports.size());
    for (auto const index: imports.imports)
        rootImports.push_back(instantiation.imports[index]);
    instantiation.imports = std::move(rootImports);

    auto const& kept = keep(code);
    auto root = instantiation.createFrame(ComponentRef { .code = &kept, .plan = 0, .lexical = nullptr });
    if (!root)
        return std::unexpected { std::move(root.error()) };
    auto const rootInstance = (*root)->instance;
    instantiation.stack.push_back(Instantiation::Pending { .frame = *root });
    while (!instantiation.stack.empty())
    {
        auto& top = instantiation.stack.back();
        auto& frame = *top.frame;
        auto const& plan = Instantiation::planOf(frame);
        if (top.next == plan.steps.size())
        {
            if (auto finished = instantiation.finish(); !finished)
                return std::unexpected { std::move(finished.error()) };
            continue;
        }
        if (auto charged = instantiation.charge(1); !charged)
            return std::unexpected { std::move(charged.error()) };
        auto const& step = plan.steps[top.next];
        ++top.next; // before the step, which may push a frame and so move the stack
        auto ran =
            std::visit([&](auto const& alternative) { return instantiation.run(frame, alternative); }, step);
        if (!ran)
            return std::unexpected { std::move(ran.error()) };
        if (_state == StoreState::LockedDown)
            return fail(InstantiationFailureKind::Trap, trapOf(TrapCode::CannotEnter)); // uncovered(defence)
    }
    return rootInstance;
}

std::span<NamedValue const> ComponentStore::exportsOf(uint32_t instance) const noexcept
{
    ISOLINE_PRECONDITION(instance < _roots.size());
    if (_roots[instance] == UnfinishedInstance)
        return {};
    return exportsOf(_roots[instance]);
}

InstanceRef ComponentStore::instanceValueOf(uint32_t instance) const noexcept
{
    ISOLINE_PRECONDITION(instance < _roots.size() && _roots[instance] != UnfinishedInstance);
    return _roots[instance];
}

std::span<NamedValue const> ComponentStore::exportsOf(InstanceRef instance) const noexcept
{
    ISOLINE_PRECONDITION(instance.index < _instanceValues.size());
    return _instanceValues[instance.index];
}

std::optional<ComponentFunction> ComponentStore::function(uint32_t instance, std::string_view name) const
{
    auto const* found = findByName(exportsOf(instance), name);
    if (found == nullptr)
        return std::nullopt;
    if (auto const* function = std::get_if<ComponentFunction>(&found->value))
        return *function;
    return std::nullopt;
}

std::optional<ResourceTypeIndex> ComponentStore::hostResourceTypeOf(
    HostResourceIdentity const& identity) const
{
    if (auto const found = _hostResources.find(&identity); found != _hostResources.end())
        return found->second;
    return std::nullopt;
}

ResourceBindings const& ComponentStore::bindings(uint32_t instance) const noexcept
{
    ISOLINE_PRECONDITION(instance < _bindings.size());
    return _bindings[instance];
}

LiftedFunction const& ComponentStore::lifted(LiftedRef function) const noexcept
{
    ISOLINE_PRECONDITION(function.index < _lifted.size());
    return _lifted[function.index];
}

std::expected<void, CallError> ComponentStore::returnFromTask(Task& task,
                                                              BuiltinBinding const& binding,
                                                              std::span<isoline::api::Value const> flatArgs)
{
    return deliverTaskReturn(*this, task, binding, flatArgs);
}

std::expected<void, Trap> ComponentStore::callGuestDestructor(GuestImplementor const& implementor,
                                                              uint32_t callerInstance,
                                                              uint64_t rep)
{
    // definitions.py lifts the destructor into its instance and lowers it into the caller: a
    // component call of (rep) -> (), which needs no memory, so it is the core call itself, guarded as
    // canonLift() guards one. Its core parameter is the resource's `(rep …)`: an i32, or an i64.
    // The built-in calls only a destructor there is (Builtins.cpp).
    std::ignore = callerInstance;
    Require(implementor.destructor.has_value());
    if (_state == StoreState::LockedDown)
        return std::unexpected { trapOf(TrapCode::CannotEnter) }; // uncovered(defence)
    auto const args = std::array<isoline::api::Value, 1> {
        implementor.rep == binary::CoreValueKind::I64
            ? isoline::api::Value { isoline::api::I64 { rep } }
            : isoline::api::Value { isoline::api::I32 { static_cast<uint32_t>(rep) } }
    };
    // A synchronous call's task and thread of its own, innermost while it runs: a `task.return` in it traps
    // rather than resolve the task whose code dropped the own, and its context built-ins read its own slots
    // (Wasmtime 51 enters a sync call around it too, with a GuestThread of its own). Its task resolves once
    // it returned, as canon_lift's would, so that a thread it made may end it.
    auto const called = [&]() -> std::expected<void, Trap> {
        auto const active = ActiveCall { *this };
        auto const task = TaskInProgress::begin(
            _resources.tasks(), _scheduler, instanceState(implementor.componentInstance));
        if (!task)
            return std::unexpected { task.error() };
        auto result = _store->call(*implementor.destructor, args, {});
        if (!result)
            return std::unexpected { asTrap(fromCallError(result.error(), _pendingTrap)) };
        // A destructor's task is lent no borrow: it resolves.
        auto resolved = _resources.tasks().resolve(task->id());
        Require(resolved.has_value());
        return {};
    }();
    if (!called)
        return called;
    if (auto pending = _pendingTrap.take())
        return std::unexpected { std::move(*pending) }; // uncovered(defence)
    if (_state == StoreState::LockedDown)
        return std::unexpected { trapOf(TrapCode::CannotEnter) }; // uncovered(defence)
    return {};
}

} // namespace isoline::component::runtime
