// SPDX-License-Identifier: Apache-2.0
#include <isoline/api/Store.hpp>

#include <core/Overloaded.hpp>
#include <core/Utils.hpp>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/api/CallError.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/EngineUse.hpp>
#include <isoline/api/ExecutionEngines.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/execution/StackBounds.hpp>
#include <isoline/execution/TypedLane.hpp>
#include <isoline/fiber/Fiber.hpp>
#include <isoline/fiber/FiberStack.hpp>
#include <isoline/garbagecollection/Collector.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/runtime/DebugHook.hpp>
#include <isoline/runtime/ExecutionContext.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Instantiate.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/ValueCheck.hpp>
#include <isoline/validate/Subtyping.hpp>

namespace isoline::api
{

namespace
{
    /// Whether @p T is one of @p Variant's alternatives: what lets a visitor take a variant's alternatives
    /// together and still fail to compile when one it does not take is added.
    template <typename T, typename Variant>
    inline constexpr bool IsAlternativeOf = false;
    template <typename T, typename... Alternatives>
    inline constexpr bool IsAlternativeOf<T, std::variant<Alternatives...>> =
        (std::is_same_v<T, Alternatives> || ...);

    /// @p T is one of @p Variant's alternatives (IsAlternativeOf).
    template <typename T, typename Variant>
    concept AlternativeOf = IsAlternativeOf<T, Variant>;

    /// Where the stacks of a store's threads end: its engine's bounds, else the system's.
    [[nodiscard]] std::shared_ptr<execution::IStackBounds const> stackBoundsOf(EngineConfig const& config)
    {
        if (config.stackBounds != nullptr)
            return config.stackBounds;
        return std::make_shared<execution::ThreadStackBounds const>();
    }

    /// The dispatch rows of a store of @p engine under its effective @p limits: taken from the engine's pool
    /// (Engine::dispatchRowPool()), for maxFunctionInstances functions, where its engine's code calls through
    /// them (engines::EngineRow::dispatchRows), none otherwise.
    /// @return Them, or none; HostMemory when the virtual memory refuses the reservation.
    [[nodiscard]] std::expected<std::optional<runtime::DispatchRowTable>, StoreError> dispatchRowsOf(
        Engine const& engine, StoreLimits const& limits) noexcept
    {
        if (engines::rowOf(engine.config().engine)->dispatchRows == runtime::DispatchRows::Omitted)
            return std::optional<runtime::DispatchRowTable> {};
        return engine.dispatchRowPool()
            .take(limits.maxFunctionInstances)
            .transform([](runtime::DispatchRowTable table) { return std::optional { std::move(table) }; })
            .transform_error([](runtime::Refusal /*reason*/) { return StoreError::HostMemory; });
    }

    /// dispatchRowsOf(), which must succeed (checked): the constructor's, which has no refusal to return.
    [[nodiscard]] std::optional<runtime::DispatchRowTable> requiredDispatchRowsOf(
        Engine const& engine, StoreLimits const& limits) noexcept
    {
        auto rows = dispatchRowsOf(engine, limits);
        ISOLINE_INVARIANT(rows.has_value());
        return std::move(*rows);
    }

    /// A store's executor for @p engine, under the store's effective @p limits.
    [[nodiscard]] engines::ExecutorOutcome makeExecutor(Engine const& engine,
                                                        StoreLimits const& limits,
                                                        execution::IStackBounds const& stackBounds)
    {
        // Engine's constructor checked that its engine has a row.
        return engines::rowOf(engine.config().engine)
            ->executor(engines::ExecutorRequest { .config = engine.config(),
                                                  .limits = limits,
                                                  .stackBounds = stackBounds,
                                                  .alternateStack = engine.alternateStack(),
                                                  .shadowStacks = engine.shadowStacks() });
    }

    /// The bytes of stack the calling thread has left below this frame, by @p stackBounds.
    /// @return The bytes; none where the bounds are unknown.
    [[nodiscard]] std::optional<uint64_t> roomOf(execution::IStackBounds const& stackBounds) noexcept
    {
        auto const lowest = stackBounds.lowestUsableAddress();
        if (!lowest)
            return std::nullopt;
        auto const here = execution::currentStackAddress();
        return here > *lowest ? uint64_t { here - *lowest } : uint64_t { 0 };
    }

    /// Whether a thread of @p room bytes of stack left has the native stack a store of @p limits needs on
    /// @p config's engine (EngineRow::threadStack).
    /// @return Nothing; or NativeStackTooSmall. Unknown bounds (no @p room) pass: the compiled engine's
    ///         executor refuses them itself, and an interpreter runs without them.
    [[nodiscard]] std::expected<void, StoreError> checkThreadStack(EngineConfig const& config,
                                                                   StoreLimits const& limits,
                                                                   std::optional<uint64_t> room)
    {
        if (room && *room < engines::rowOf(config.engine)->threadStack(config, limits))
            return std::unexpected { StoreError::NativeStackTooSmall };
        return {};
    }

    /// @p limits fitted to a thread of @p room bytes of stack left, @p reserve of them set aside for the
    /// nestings: with maxNestedInvocations lowered to the most nestings of 1 .. the limit whose stack
    /// (EngineRow::threadStack, less what it needs at no nesting) fits the rest. What the store needs at no
    /// nesting (a Deterministic compiled store's grant) is no nesting's, so the reserve buys nothing for it:
    /// checkThreadStack() checks it against the whole room, as for StackFit::AsGiven.
    /// @return The limits, unchanged where they fit or the bounds are unknown (no @p room); or
    ///         NativeStackTooSmall where not one nesting fits.
    [[nodiscard]] std::expected<StoreLimits, StoreError> fitToThread(EngineConfig const& config,
                                                                     StoreLimits limits,
                                                                     std::optional<uint64_t> room,
                                                                     uint64_t reserve)
    {
        if (!room)
            return limits;
        auto const budget = *room > reserve ? *room - reserve : uint64_t { 0 };
        auto const* const row = engines::rowOf(config.engine);
        auto const stackOf = [&](uint32_t nestings) {
            auto asked = limits;
            asked.maxNestedInvocations = nestings;
            return row->threadStack(config, asked);
        };
        auto const fixed = stackOf(0);
        auto const fits = [&](uint32_t nestings) {
            return stackOf(nestings) - fixed <= budget;
        };
        if (fits(limits.maxNestedInvocations))
            return limits;
        // The limit does not fit, so the candidates are 1 .. limit - 1, each a uint32_t: no bound past the
        // type's range. fits() holds up to some count and fails past it, as threadStack grows with the count.
        auto const candidates = std::views::iota(uint32_t { 1 }, limits.maxNestedInvocations);
        auto const past = std::ranges::partition_point(candidates, fits);
        if (past == candidates.begin())
            return std::unexpected { StoreError::NativeStackTooSmall };
        limits.maxNestedInvocations = *std::ranges::prev(past);
        return limits;
    }

    /// What builds the collector of every store of @p engine (EngineConfig::collector).
    [[nodiscard]] std::unique_ptr<garbagecollection::ICollector> (
        *collectorOf(Engine const& engine) noexcept)()
    {
        return garbagecollection::CollectorTable[std::to_underlying(engine.config().collector)].factory;
    }

    /// Why the host may not define an entity of a value of @p type, if it may not: a concrete heap names
    /// a type index only a module's own types may name, and bot is the validator's own, no module's. The
    /// heaps of GC's any hierarchy are definable: the host holds their objects as handles (D9).
    /// @return The reason, or nothing when @p type is definable.
    [[nodiscard]] std::optional<InvalidTypeReason> invalidReasonOf(ValueType const& type) noexcept
    {
        if (type.kind != ValueKind::Ref)
            return std::nullopt;
        if (type.heap.kind == binary::AbstractHeapType::Concrete)
            return InvalidTypeReason::ConcreteTypeIndex;
        if (type.heap.kind == binary::AbstractHeapType::Bot)
            return InvalidTypeReason::BottomHeap;
        return std::nullopt;
    }

    /// @p value as the host gave it, the @p index-th of its kind, ready for the store: an object's handle
    /// resolved (D9). Call it past the last collection before the value is stored.
    /// @return The value; a ForeignReference mismatch at @p index for a handle that does not resolve.
    [[nodiscard]] std::expected<Value, ValueMismatch> fromHost(runtime::HostRootTable const& roots,
                                                               Value value,
                                                               uint32_t index = 0) noexcept
    {
        if (!runtime::holdsObject(value))
            return value;
        return roots.resolve(std::get<Ref>(value))
            .transform([](Ref const& resolved) { return Value { resolved }; })
            .transform_error([index](RefError) {
                return ValueMismatch { .kind = MismatchKind::ForeignReference, .index = index };
            });
    }

    /// Whether the host may define an entity of values of @p types: the one check every define makes of
    /// the value types it is given.
    /// @return Nothing, or InvalidType of the first type it may not define.
    [[nodiscard]] std::expected<void, DefineError> checkDefinable(std::span<ValueType const> types) noexcept
    {
        for (auto const& type: types)
            if (auto const reason = invalidReasonOf(type))
                return std::unexpected { DefineError { InvalidType { .reason = *reason } } };
        return {};
    }

    /// @copydoc checkDefinable(std::span<ValueType const>)
    [[nodiscard]] std::expected<void, DefineError> checkDefinable(FuncType const& type) noexcept
    {
        return checkDefinable(type.params).and_then([&] { return checkDefinable(type.results); });
    }

    /// @copydoc checkDefinable(std::span<ValueType const>)
    [[nodiscard]] std::expected<void, DefineError> checkDefinable(ValueType const& type) noexcept
    {
        return checkDefinable(std::span { &type, 1 });
    }
} // namespace

std::expected<void, InstantiateError> Store::checkInstantiable(Module const& module) const noexcept
{
    if (module.engine() != _identity)
        return std::unexpected { InstantiateError { EngineMismatch {} } };
    if (_runtime.isObserved() && engines::lacksObserverPolls(_identity, module.validated()->module()))
        return std::unexpected { InstantiateError { ObserverPollsMissing {} } };
    return {};
}

CallFailure CallError::failure() const noexcept
{
    return std::visit(core::Overloaded {
                          [](Trap const& trap) {
                              return trap.code == TrapCode::Interrupted ? CallFailure::Interrupted
                                                                        : CallFailure::Trap;
                          },
                          [](HostFailure const&) { return CallFailure::HostFailure; },
                          [](UncaughtException const&) { return CallFailure::UncaughtException; },
                          [](ValueMismatch const&) { return CallFailure::ArgumentMismatch; },
                          [](ForeignHandle const&) { return CallFailure::ForeignHandle; },
                          [](StoreDeleted const&) { return CallFailure::StoreDeleted; },
                      },
                      detail);
}

namespace
{
    /// The next serial number of a StoreId, from a counter of the process: a counter, not a resource,
    /// so it needs no seam to be tested. Relaxed is enough, as only uniqueness matters, which every
    /// fetch_add gives.
    /// @return A number no earlier call returned.
    [[nodiscard]] uint64_t nextStoreSerial() noexcept
    {
        static auto counter = std::atomic<uint64_t> { 1 };
        return counter.fetch_add(1, std::memory_order_relaxed);
    }

    /// What a store's waits park through: the environment @p options names, else its futex one, else its
    /// sliced one.
    /// @param options The store's options.
    /// @param futex The store's futex environment; null where it has none.
    /// @param sliced The store's sliced environment.
    /// @return The environment.
    [[nodiscard]] runtime::IWaitEnvironment* waitEnvironmentOf(StoreOptions const& options,
                                                               runtime::IWaitEnvironment* futex,
                                                               runtime::IWaitEnvironment& sliced) noexcept
    {
        if (options.waitEnvironment != nullptr)
            return options.waitEnvironment;
        if (futex != nullptr)
            return futex;
        return &sliced;
    }
} // namespace

StoreId::StoreId() noexcept: _serial { nextStoreSerial() }
{
}

void Store::DebuggerDetacher::operator()(debug::Debugger* debugger) const noexcept
{
    debugger->detach();
}

std::expected<void, StoreError> Store::checkDebugger(Engine const& engine,
                                                     StoreOptions const& options) noexcept
{
    if (options.debugger == nullptr)
        return {};
    if (engine.config().debugCode == DebugCode::Omitted)
        return std::unexpected { StoreError::DebugCodeMissing };
    if (options.observer != nullptr)
        return std::unexpected { StoreError::DebuggerWithObserver };
    if (options.debugger->isAttached())
        return std::unexpected { StoreError::DebuggerInUse };
    return {};
}

std::expected<Store::AttachedDebugger, StoreError> Store::attachDebugger(Engine const& engine,
                                                                         StoreOptions const& options) noexcept
{
    if (options.debugger == nullptr)
        return AttachedDebugger {};
    if (auto const checked = checkDebugger(engine, options); !checked)
        return std::unexpected { checked.error() };
    // Asked anew, as another thread's store may take it meanwhile.
    auto* const hook = options.debugger->attach();
    if (hook == nullptr)
        return std::unexpected { StoreError::DebuggerInUse };
    return AttachedDebugger { .lease = DebuggerLease { options.debugger }, .hook = hook };
}

Store::AttachedDebugger Store::requiredDebugger(Engine const& engine, StoreOptions const& options) noexcept
{
    auto debugger = attachDebugger(engine, options);
    ISOLINE_PRECONDITION(debugger.has_value());
    return std::move(*debugger);
}

std::expected<std::unique_ptr<Store>, StoreError> Store::create(Engine const& engine,
                                                                IMemoryAllocator& allocator,
                                                                StoreOptions const& options)
{
    auto debugger = attachDebugger(engine, options);
    if (!debugger)
        return std::unexpected { debugger.error() };
    auto const& config = engine.config();
    auto stackBounds = stackBoundsOf(config);
    // One measurement of the thread, in this frame, for the fit and the check alike.
    auto const room = roomOf(*stackBounds);
    auto effective = options;
    effective.limits = options.limits.value_or(config.store);
    if (options.stackFit == StackFit::FitToThisThread)
    {
        auto fitted = fitToThread(config, *effective.limits, room, options.reservedStackBytes);
        if (!fitted)
            return std::unexpected { fitted.error() };
        effective.limits = *fitted;
    }
    if (auto const fits = checkThreadStack(config, *effective.limits, room); !fits)
        return std::unexpected { fits.error() };
    auto executor = makeExecutor(engine, *effective.limits, *stackBounds);
    if (!executor)
        return std::unexpected { executor.error() };
    auto dispatchRows = dispatchRowsOf(engine, *effective.limits);
    if (!dispatchRows)
        return std::unexpected { dispatchRows.error() };
    return std::unique_ptr<Store> { new Store { engine,
                                                allocator,
                                                effective,
                                                std::move(stackBounds),
                                                std::move(*executor),
                                                std::move(*dispatchRows),
                                                collectorOf(engine),
                                                std::move(*debugger) } };
}

Store::Store(Engine const& engine, IMemoryAllocator& allocator, StoreOptions const& options):
    Store { engine, allocator, options, collectorOf(engine) }
{
}

Store::Store(Engine const& engine,
             IMemoryAllocator& allocator,
             StoreOptions const& options,
             CollectorFactory collector):
    Store { engine,    allocator,
            options,   stackBoundsOf(engine.config()),
            nullptr,   requiredDispatchRowsOf(engine, options.limits.value_or(engine.config().store)),
            collector, requiredDebugger(engine, options) }
{
    Require(options.stackFit == StackFit::AsGiven);
    auto executor = makeExecutor(engine, options.limits.value_or(engine.config().store), *_stackBounds);
    Require(executor.has_value());
    _executor = std::move(*executor);
}

Store::Store(Engine const& engine,
             IMemoryAllocator& allocator,
             StoreOptions const& options,
             std::shared_ptr<execution::IStackBounds const> stackBounds,
             std::unique_ptr<runtime::ICodeExecutor> executor,
             std::optional<runtime::DispatchRowTable> dispatchRows,
             CollectorFactory collector,
             AttachedDebugger debugger):
    _identity { engine.identity() },
    _id { std::make_shared<StoreId>() },
    _slicedWaitEnvironment { engine.config().waitInterruptSlice },
    _futexWaitEnvironment { options.waitEnvironment == nullptr
                                    && engine.config().features.has(Feature::Threads)
                                ? runtime::SystemWaitEnvironment::futexForOneStore(engine.config().parkSpin)
                                : nullptr },
    _sharedAllocator { engine.sharedMemoryAllocator() },
    _debugger { std::move(debugger.lease) },
    _debuggerStops { options.debuggerStops },
    _runtime { options.limits.value_or(engine.config().store),
               runtime::StoreServices { .allocator = allocator,
                                        // The engine's, never sized from an override: every memory is
                                        // laid out as the engine's code relies on, whatever the store's caps.
                                        .guardPageLayout = engines::guardPageLayoutOf(engine.config()),
                                        .pollObserver = options.observer,
                                        .debugHook = debugger.hook,
                                        .dispatchRows = std::move(dispatchRows),
                                        .sharedAllocator = _sharedAllocator.get(),
                                        .waitEnvironment = waitEnvironmentOf(
                                            options, _futexWaitEnvironment.get(), _slicedWaitEnvironment),
                                        .waitPolicy = options.waitPolicy,
                                        .collector = collector,
                                        .storeTag = _tag.tag() } },
    _stackBounds { std::move(stackBounds) },
    _executor { std::move(executor) },
    _alive { std::make_shared<std::monostate>() }
{
}

Store::~Store()
{
    // Its InvocationScopes may outlive it: they find its alive-token expired and end nothing.
    _runtime.abandonHeldInvocations();
}

std::shared_ptr<Interrupter> const& Store::interrupter() const noexcept
{
    return _runtime.interrupter();
}

std::expected<Instance, InstantiateError> Store::instantiate(Module const& module,
                                                             Imports const& imports) noexcept
{
    if (auto const instantiable = checkInstantiable(module); !instantiable)
        return std::unexpected { instantiable.error() };

    // Everything that allocates before the store changes: the externs, the definitions' lookup, the
    // host functions' entries. Running out of memory here refuses the instantiation, and the entries
    // reserved are dropped again.
    auto externs = std::vector<runtime::ExternValue> {};
    auto pending = PendingImports {};
    try
    {
        externs.reserve(module.imports().size());
        for (auto const [index, import]: core::views::enumerate(module.imports()))
        {
            auto const importIndex = static_cast<uint32_t>(index);
            auto const* definition = imports.find(import.module, import.name);
            if (definition == nullptr)
            {
                discardReservations();
                return std::unexpected { InstantiateError {
                    LinkError { LinkErrorCode::UnknownImport, importIndex } } };
            }
            if (auto const* other = std::get_if<Imports::StoreDefinition>(definition))
            {
                if (other->store != _id)
                {
                    discardReservations();
                    return std::unexpected { InstantiateError { ForeignImport { .index = importIndex } } };
                }
                externs.push_back(other->value);
                continue;
            }
            // A shared memory belongs to no store: it is imported into this one when the instantiation links,
            // once whatever binds it. One that cannot link is refused before any is imported, as a host
            // function is; its current size is left to runtime::instantiate(), as a memory of the store's
            // own.
            if (auto const* shared = std::get_if<Imports::SharedDefinition>(definition))
            {
                auto const& memory = shared->memory.linearMemory();
                auto const* const* required = std::get_if<MemoryType const*>(&import.type);
                if (required == nullptr || !validate::memoryTypeFitsButSize(memory->type(), **required))
                {
                    discardReservations();
                    return std::unexpected { InstantiateError {
                        LinkError { LinkErrorCode::IncompatibleImportType, importIndex } } };
                }
                pending.shared.emplace_back(
                    externs.size(),
                    PendingShared { .entry = _sharedImports.try_emplace(memory.get()).first,
                                    .memory = memory });
                externs.push_back(runtime::ExternValue { .kind = ExternKind::Memory, .address = 0 });
                continue;
            }
            // A host function that cannot link is refused before any is added: it costs the store no
            // function and no type. Its type is closed, so the import's must equal it.
            auto const& host = std::get<Imports::HostDefinition>(*definition);
            auto const* const* required = std::get_if<FuncType const*>(&import.type);
            if (required == nullptr || **required != host.type)
            {
                discardReservations();
                return std::unexpected { InstantiateError {
                    LinkError { LinkErrorCode::IncompatibleImportType, importIndex } } };
            }
            pending.hosts.emplace_back(externs.size(), reserveHost(host.type, host.function));
            externs.push_back(runtime::ExternValue { .kind = ExternKind::Func, .address = 0 });
        }
    }
    catch (std::bad_alloc const&)
    {
        discardReservations();
        return std::unexpected { InstantiateError { HostMemoryExhausted {} } };
    }
    catch (std::length_error const&)
    {
        discardReservations();
        return std::unexpected { InstantiateError { HostMemoryExhausted {} } };
    }
    return link(module, std::move(externs), std::move(pending));
}

std::expected<Instance, InstantiateError> Store::instantiateByPosition(
    Module const& module, std::span<Extern const> imports) noexcept
{
    if (auto const instantiable = checkInstantiable(module); !instantiable)
        return std::unexpected { instantiable.error() };
    auto const expected = module.imports().size();
    if (imports.size() != expected)
        return std::unexpected { InstantiateError {
            ImportCountMismatch { .expected = static_cast<uint32_t>(expected),
                                  // Saturated: no span of externs that many long fits a host's memory anyway.
                                  .given = static_cast<uint32_t>(std::min<std::size_t>(
                                      imports.size(), std::numeric_limits<uint32_t>::max())) } } };
    // Every extern names an entity of its store already: there is nothing to reserve, so the only
    // allocation before the store changes is the externs' own.
    auto externs = std::vector<runtime::ExternValue> {};
    try
    {
        externs.reserve(imports.size());
    }
    catch (std::bad_alloc const&)
    {
        return std::unexpected { InstantiateError { HostMemoryExhausted {} } };
    }
    catch (std::length_error const&)
    {
        return std::unexpected { InstantiateError { HostMemoryExhausted {} } };
    }
    for (auto const [index, value]: core::views::enumerate(imports))
    {
        if (!std::visit([this](auto const& handle) { return handle.isOf(*_id); }, value))
            return std::unexpected { InstantiateError {
                ForeignImport { .index = static_cast<uint32_t>(index) } } };
        externs.push_back(externValueOf(value));
    }
    return link(module, std::move(externs), {});
}

std::expected<Instance, InstantiateError> Store::link(Module const& module,
                                                      std::vector<runtime::ExternValue> externs,
                                                      PendingImports pending) noexcept
{
    for (auto& [index, host]: pending.hosts)
    {
        auto const address = commitHost(host);
        if (!address)
        {
            discardReservations();
            return std::unexpected { std::visit(
                [](auto const& refusal) { return InstantiateError { refusal }; }, address.error()) };
        }
        externs[index].address = *address;
    }
    auto const firstMemory = static_cast<MemAddr>(_runtime.memoryCount());
    for (auto& [index, shared]: pending.shared)
    {
        auto const address = commitShared(shared);
        if (!address)
        {
            releaseSharedImports(firstMemory);
            discardReservations();
            return std::unexpected { address.error() };
        }
        externs[index].address = *address;
    }
    // The debugger's own records come first, and runtime::instantiate() throws only from its first step; both
    // change nothing in the store: out of memory there is a refusal, and the shared memories imported above
    // are dropped again, as they are on every refusal that leaves no instance (a link error, a limit, an
    // allocation failure). A trap from initializing it leaves the instance, which keeps them. The host
    // functions committed above stay, as define()d ones do.
    auto instantiated = std::optional<runtime::InstantiationOutcome> {};
    try
    {
        if (_debugger != nullptr)
            _debugger->prepare(*this, module);
        instantiated.emplace(
            runtime::instantiateReporting(_runtime, *_executor, module.validated(), module.code(), externs));
    }
    catch (std::bad_alloc const&)
    {
        releaseSharedImports(firstMemory);
        return std::unexpected { InstantiateError { HostMemoryExhausted {} } };
    }
    catch (std::length_error const&)
    {
        releaseSharedImports(firstMemory);
        return std::unexpected { InstantiateError { HostMemoryExhausted {} } };
    }
    // The visit sorts every alternative, and one added that no arm takes fails to compile: a refusal leaves
    // no instance and drops the shared imports, an abrupt end of initializing leaves one, which keeps them.
    auto const refusedGrowth = instantiated->refusedGrowth;
    return std::move(instantiated->instance)
        .transform([this](uint32_t address) { return Instance { *this, address }; })
        .transform_error([this, firstMemory, &refusedGrowth](runtime::InstantiationError const& error) {
            auto const refuse = [this, firstMemory](auto const& refusal) {
                releaseSharedImports(firstMemory);
                return InstantiateError { refusal };
            };
            return std::visit(core::Overloaded {
                [&](LinkError const& link) { return refuse(link); },
                [&](LimitExceeded const& exceeded) { return refuse(exceeded); },
                [&](AllocationFailure const& failure) { return refuse(failure); },
                [&](NativeGrantBelowRequired const& grant) { return refuse(grant); },
                [this, &refusedGrowth]<typename End>
                    requires AlternativeOf<End, Abrupt>
                (End const& abrupt) {
                    return InstantiateError { callError(
                        Abrupt { abrupt }, refusedGrowth, GivenExceptions::Escaped) };
                },
                },
                error);
        });
}

namespace
{
    /// Why the runtime store did not add a memory, a table or a function, as define's caller is told.
    [[nodiscard]] DefineError defineErrorOf(runtime::AllocationError const& error) noexcept
    {
        return std::visit([](auto const& alternative) { return DefineError { alternative }; }, error);
    }
} // namespace

std::expected<Function, DefineError> Store::define(FuncType const& type,
                                                   std::shared_ptr<IHostFunction> const& function) noexcept
{
    ISOLINE_PRECONDITION(function != nullptr);
    if (auto const definable = checkDefinable(type); !definable)
        return std::unexpected { definable.error() };
    auto pending = std::optional<PendingHost> {};
    try
    {
        pending = reserveHost(type, function);
    }
    catch (std::bad_alloc const&)
    {
        discardReservations();
        return std::unexpected { DefineError { HostMemoryExhausted {} } };
    }
    catch (std::length_error const&)
    {
        discardReservations();
        return std::unexpected { DefineError { HostMemoryExhausted {} } };
    }
    auto const address = commitHost(*pending);
    if (!address)
    {
        discardReservations();
        return std::unexpected { defineErrorOf(address.error()) };
    }
    return Function { handleLink(), *address, _runtime.functionType(*address) };
}

namespace
{
    /// Calls @p add, which adds one entity to the store in a step that leaves it unchanged when the host
    /// runs out of memory, and reports running out as HostMemoryExhausted.
    /// @param add Adds the entity; may throw std::bad_alloc or std::length_error, and nothing else.
    /// @return What @p add returned, or HostMemoryExhausted.
    template <typename Add>
    [[nodiscard]] std::invoke_result_t<Add&> refusingHostMemory(Add& add) noexcept
    {
        try
        {
            return add();
        }
        catch (std::bad_alloc const&)
        {
            return std::unexpected { DefineError { HostMemoryExhausted {} } };
        }
        catch (std::length_error const&)
        {
            return std::unexpected { DefineError { HostMemoryExhausted {} } };
        }
    }

    /// Whether @p type is one custom-page-sizes admits for a memory, as the validator checks a module's.
    [[nodiscard]] bool hasValidPageSize(MemoryType const& type) noexcept
    {
        return std::ranges::find(binary::ValidPageSizesLog2, type.pageSizeLog2)
               != binary::ValidPageSizesLog2.end();
    }
} // namespace

std::expected<Memory, DefineError> Store::defineMemory(MemoryType const& type) noexcept
{
    // The memory functions below reach a memory's bytes as a span, which a shared memory has none of (D5).
    if (type.sharing == binary::Sharing::Shared)
        return std::unexpected { DefineError { InvalidType { .reason = InvalidTypeReason::Shared } } };
    if (!hasValidPageSize(type))
        return std::unexpected { DefineError { InvalidType { .reason = InvalidTypeReason::PageSize } } };
    // A module's own memory's path: the same charges and refusals, each before anything is allocated.
    auto add = [&] {
        return _runtime.addMemory(type)
            .transform([this](MemAddr address) { return memoryHandle(address); })
            .transform_error(defineErrorOf);
    };
    return refusingHostMemory(add);
}

std::expected<Table, DefineError> Store::defineTable(TableType const& type, Ref init) noexcept
{
    completePausedCollection(); // it adds roots a resumed walk would pass by their count
    if (type.element.kind != ValueKind::Ref)
        return std::unexpected { DefineError {
            InvalidType { .reason = InvalidTypeReason::NonReferenceElement } } };
    if (auto const definable = checkDefinable(type.element); !definable)
        return std::unexpected { definable.error() };
    auto const resolved = fromHost(_runtime.hostRoots(), init);
    if (!resolved)
        return std::unexpected { DefineError { resolved.error() } };
    init = std::get<Ref>(*resolved);
    if (auto const checked = checkValue(init, type.element); !checked)
        return std::unexpected { DefineError { checked.error() } };
    // A module's own table's path: the same charges and refusals, each before anything is allocated.
    auto add = [&] {
        return _runtime.addTable(type, init)
            .transform([this](TableAddr address) { return Table { handleLink(), address }; })
            .transform_error(defineErrorOf);
    };
    return refusingHostMemory(add);
}

std::expected<Global, DefineError> Store::defineGlobal(GlobalType const& type, Value value) noexcept
{
    completePausedCollection(); // it adds roots a resumed walk would pass by their count
    if (auto const definable = checkDefinable(type.type); !definable)
        return std::unexpected { definable.error() };
    auto const resolved = fromHost(_runtime.hostRoots(), value);
    if (!resolved)
        return std::unexpected { DefineError { resolved.error() } };
    value = *resolved;
    if (auto const checked = checkValue(value, type.type); !checked)
        return std::unexpected { DefineError { checked.error() } };
    auto add = [&] -> std::expected<Global, DefineError> {
        return Global { handleLink(), _runtime.addGlobal(type, value) };
    };
    return refusingHostMemory(add);
}

std::expected<MemorySize, MemoryAccessError> Store::memorySize(Memory const& memory) const noexcept
{
    if (!memory.isOf(*_id))
        return std::unexpected { MemoryAccessError::ForeignHandle };
    auto const& instance = _runtime.memory(memory.address());
    auto const bytes = instance.sizeBytes();
    return MemorySize { .pages = bytes / binary::pageSize(instance.type), .bytes = bytes };
}

std::expected<MemoryType, MemoryAccessError> Store::memoryType(Memory const& memory) const noexcept
{
    if (!memory.isOf(*_id))
        return std::unexpected { MemoryAccessError::ForeignHandle };
    auto const& instance = _runtime.memory(memory.address());
    auto type = instance.type;
    type.limits.min = instance.sizeBytes() / binary::pageSize(instance.type);
    return type;
}

namespace
{
    /// The @p length bytes of @p bytes from @p offset; OutOfBounds when one lies outside.
    template <typename Byte>
    [[nodiscard]] std::expected<std::span<Byte>, MemoryAccessError> rangeOf(std::span<Byte> bytes,
                                                                            uint64_t offset,
                                                                            uint64_t length) noexcept
    {
        if (length == 0)
            return std::span<Byte> {};
        if (offset > bytes.size() || length > bytes.size() - offset)
            return std::unexpected { MemoryAccessError::OutOfBounds };
        return bytes.subspan(static_cast<std::size_t>(offset), static_cast<std::size_t>(length));
    }
} // namespace

std::expected<MemAddr, MemoryAccessError> Store::unsharedAddress(Memory const& memory) const noexcept
{
    if (!memory.isOf(*_id))
        return std::unexpected { MemoryAccessError::ForeignHandle };
    // A shared memory's bytes are no span: other agents' writes would race with it (D5).
    if (memory.sharing() == binary::Sharing::Shared)
        return std::unexpected { MemoryAccessError::Shared };
    return memory.address();
}

std::expected<std::span<std::byte>, MemoryAccessError> Store::memoryRange(Memory const& memory,
                                                                          uint64_t offset,
                                                                          uint64_t length) noexcept
{
    // A view to write through: never from a poll observer (IPollObserver), which may take the const one.
    _runtime.requireUnobserved();
    return memoryView(memory).and_then(
        [&](std::span<std::byte> bytes) { return rangeOf(bytes, offset, length); });
}

std::expected<std::span<std::byte const>, MemoryAccessError> Store::memoryRange(
    Memory const& memory, uint64_t offset, uint64_t length) const noexcept
{
    return unsharedAddress(memory).and_then(
        [&](MemAddr address) { return rangeOf(_runtime.memory(address).bytes(), offset, length); });
}

std::expected<MemoryBytes, MemoryAccessError> Store::memoryBytes(Memory const& memory) noexcept
{
    return unsharedAddress(memory).transform(
        [this](MemAddr address) { return MemoryBytes { _runtime.memory(address), _alive }; });
}

std::expected<std::span<std::byte>, MemoryAccessError> Store::memoryView(Memory const& memory) noexcept
{
    return unsharedAddress(memory).transform(
        [this](MemAddr address) { return _runtime.memory(address).bytes(); });
}

std::expected<uint64_t, MemoryGrowthError> Store::growMemory(Memory const& memory,
                                                             uint64_t deltaPages) noexcept
{
    if (!memory.isOf(*_id))
        return std::unexpected { MemoryGrowthError { ForeignHandle {} } };
    // The guest's own path: charged against the store's limits, refused and recorded as memory.grow is.
    return _runtime.growMemory(memory.address(), deltaPages).transform_error([](Refusal refusal) {
        return MemoryGrowthError { refusal };
    });
}

void Store::completePausedCollection() noexcept
{
    // Unpolled, it never stops: only a polling completion can pause again.
    auto const completed = _runtime.completePausedCollection(garbagecollection::PollMode::None);
    ISOLINE_INVARIANT(completed.has_value());
}

std::expected<void, RefError> Store::toHandles(std::span<Value> values)
{
    return runtime::rootForHost(_runtime.hostRoots(), _runtime.innermostRootScope(), values);
}

std::expected<Ref, RefError> Store::objectOf(Ref const& handle, RefKind kind) noexcept
{
    completePausedCollection();
    if (!runtime::isObjectReference(handle))
        return std::unexpected { RefError::NotAnObject };
    return _runtime.hostRoots().resolve(handle).and_then(
        [kind](Ref const& object) -> std::expected<Ref, RefError> {
            if (object.kind != kind)
                return std::unexpected { RefError::TypeMismatch };
            return object;
        });
}

std::expected<Value, RefError> Store::storable(Value const& value, ValueType const& type) noexcept
{
    auto resolved = value;
    if (runtime::holdsObject(value))
    {
        auto const object = _runtime.hostRoots().resolve(std::get<Ref>(value));
        if (!object)
            return std::unexpected { object.error() };
        resolved = *object;
    }
    if (!checkValue(resolved, type))
        return std::unexpected { RefError::TypeMismatch };
    // A null as its hierarchy's bottom, as every engine stores it.
    return runtime::normalizedNull(resolved, runtime::StoreKinds { &_runtime });
}

std::expected<void, CallError> Store::collect() noexcept
{
    _runtime.requireUnobserved();
    // Polled in an invocation, as a guest entry polls; outside one, a collection runs unpolled.
    return _runtime.completePausedCollection(garbagecollection::PollMode::Polls)
        .and_then([&] { return _runtime.collect(garbagecollection::CollectionCause::HostRequest); })
        .transform_error(
            [&](Trap const& trap) { return callError(Abrupt { trap }, {}, GivenExceptions::Escaped); });
}

std::expected<Value, GlobalAccessError> Store::globalValue(Global const& global) noexcept
{
    completePausedCollection();
    if (!global.isOf(*_id))
        return std::unexpected { GlobalAccessError::ForeignHandle };
    auto value = _runtime.global(global.address()).value();
    // The embedder holds it now: an exnref must survive later sweeps, and an object is its handle in the
    // innermost RootScope (D9), whose limit it may exceed.
    _runtime.markEscaped(value);
    if (!toHandles(std::span { &value, 1 }))
        return std::unexpected { GlobalAccessError::HostRootLimit };
    return value;
}

std::expected<void, GlobalAccessError> Store::setGlobal(Global const& global, Value value) noexcept
{
    _runtime.requireUnobserved(); // compiled code may hold the global across a poll
    completePausedCollection();
    if (!global.isOf(*_id))
        return std::unexpected { GlobalAccessError::ForeignHandle };
    auto& instance = _runtime.global(global.address());
    if (instance.type.mutability != binary::Mutability::Var)
        return std::unexpected { GlobalAccessError::Immutable };
    auto const resolved = fromHost(_runtime.hostRoots(), value);
    if (!resolved || !checkValue(*resolved, instance.type.type))
        return std::unexpected { GlobalAccessError::ValueMismatch };
    value = *resolved;
    // A null as its hierarchy's bottom, as every engine stores it.
    instance.assign(runtime::normalizedNull(value, runtime::StoreKinds { &_runtime }));
    return {};
}

std::expected<GlobalType, GlobalAccessError> Store::globalType(Global const& global) const noexcept
{
    if (!global.isOf(*_id))
        return std::unexpected { GlobalAccessError::ForeignHandle };
    return _runtime.global(global.address()).type;
}

std::expected<uint64_t, TableAccessError> Store::tableSize(Table const& table) const noexcept
{
    if (!table.isOf(*_id))
        return std::unexpected { TableAccessError::ForeignHandle };
    return uint64_t { _runtime.table(table.address()).size() };
}

std::expected<Ref, TableAccessError> Store::tableGet(Table const& table, uint64_t index) noexcept
{
    completePausedCollection();
    if (!table.isOf(*_id))
        return std::unexpected { TableAccessError::ForeignHandle };
    auto const& instance = _runtime.table(table.address());
    if (index >= instance.size())
        return std::unexpected { TableAccessError::OutOfBounds };
    auto element = Value { instance.element(static_cast<std::size_t>(index)) };
    // The embedder holds it now: an exnref must survive later sweeps, and an object is its handle in the
    // innermost RootScope (D9), whose limit it may exceed.
    _runtime.markEscaped(element);
    if (!toHandles(std::span { &element, 1 }))
        return std::unexpected { TableAccessError::HostRootLimit };
    return std::get<Ref>(element);
}

std::expected<void, TableAccessError> Store::tableSet(Table const& table, uint64_t index, Ref value) noexcept
{
    _runtime.requireUnobserved(); // an executor may hold the element across a poll
    completePausedCollection();
    if (!table.isOf(*_id))
        return std::unexpected { TableAccessError::ForeignHandle };
    auto& instance = _runtime.table(table.address());
    if (index >= instance.size())
        return std::unexpected { TableAccessError::OutOfBounds };
    auto const resolved = fromHost(_runtime.hostRoots(), value);
    if (!resolved || !checkValue(*resolved, instance.type.element))
        return std::unexpected { TableAccessError::ValueMismatch };
    value = std::get<Ref>(*resolved);
    // In its stored form (a null as its hierarchy's bottom, anything else with its kind's heap), with its
    // row.
    instance.slots()[static_cast<std::size_t>(index)] = _runtime.slotOf(value);
    return {};
}

std::expected<uint64_t, TableGrowthError> Store::growTable(Table const& table,
                                                           uint64_t delta,
                                                           Ref init) noexcept
{
    completePausedCollection(); // it adds roots a resumed walk would pass by their count
    if (!table.isOf(*_id))
        return std::unexpected { TableGrowthError { ForeignHandle {} } };
    auto const resolved = fromHost(_runtime.hostRoots(), init);
    if (!resolved || !checkValue(*resolved, _runtime.table(table.address()).type.element))
        return std::unexpected { TableGrowthError { InitValueMismatch {} } };
    init = std::get<Ref>(*resolved);
    // The guest's own path: charged against the store's limits, refused as table.grow is. It throws
    // nothing but what an allocation inside it throws, which it reports as HostMemory.
    return _runtime.growTable(table.address(), delta, init).transform_error([](Refusal refusal) {
        return TableGrowthError { refusal };
    });
}

std::expected<TableType, TableAccessError> Store::tableType(Table const& table) const noexcept
{
    if (!table.isOf(*_id))
        return std::unexpected { TableAccessError::ForeignHandle };
    auto const& instance = _runtime.table(table.address());
    auto type = instance.type;
    type.limits.min = instance.size();
    return type;
}

std::expected<Function, FunctionRefError> Store::function(Ref const& reference) const noexcept
{
    if (reference.kind == RefKind::Null)
        return std::unexpected { FunctionRefError::Null };
    // A host object's, an exception's, or any kind added later: only a funcref names a function.
    if (reference.kind != RefKind::Func)
        return std::unexpected { FunctionRefError::NotFunction };
    if (reference.address >= _runtime.functionCount())
        return std::unexpected { FunctionRefError::UnknownAddress };
    return Function { handleLink(), reference.address, _runtime.functionType(reference.address) };
}

std::expected<void, CallError> Store::callThrough(Function const& function,
                                                  std::span<Value const> const& args,
                                                  std::span<Value> const& results) noexcept
{
    if (!function.isOf(*_id))
        return std::unexpected { CallError { .detail = ForeignHandle {}, .refusedGrowth = {} } };
    // Until the store has a struct or array type it holds no GC object, so no argument is a handle: the
    // arguments enter as the host passed them, unscanned. Code without GC pays nothing for it.
    if (_runtime.hasObjectTypes()) [[unlikely]]
        return callWithObjects(function, args, results, GivenExceptions::Escaped);
    auto const invoked = runtime::invokeChecked(_runtime, *_executor, function.address(), args, results);
    if (!invoked.outcome) [[unlikely]]
        return std::unexpected { failedCall(invoked, GivenExceptions::Escaped) };
    // Numbers and vectors are the embedder's as they are; a reference among the results is escaped, and
    // perhaps rooted: a host function the call reached may have interned the store's first struct or array
    // type, and made an object that a result now holds.
    for (auto const& value: results)
    {
        if (std::holds_alternative<Ref>(value)) [[unlikely]]
            return holdResults(results, invoked.refusedGrowth, GivenExceptions::Escaped);
    }
    return {};
}

std::expected<void, CallError> Store::callWithObjects(Function const& function,
                                                      std::span<Value const> args,
                                                      std::span<Value> results,
                                                      GivenExceptions exceptions) noexcept
{
    // The host holds handles (D9): an object among the arguments is resolved once a paused collection is
    // complete, as the entry would complete it, so that no collection runs between the resolution and the
    // entry. Only a call with an object pays for the copy.
    auto resolved = std::vector<Value> {};
    auto entryArgs = args;
    if (std::ranges::any_of(args, runtime::holdsObject))
    {
        if (auto const completed = _runtime.completePausedCollection(garbagecollection::PollMode::Polls);
            !completed)
            return std::unexpected { callError(Abrupt { completed.error() }, {}, exceptions) };
        resolved.reserve(args.size());
        for (auto const [index, arg]: core::views::enumerate(args))
        {
            auto value = fromHost(_runtime.hostRoots(), arg, static_cast<uint32_t>(index));
            if (!value)
                return std::unexpected { CallError { .detail = value.error(), .refusedGrowth = {} } };
            resolved.push_back(*value);
        }
        entryArgs = resolved;
    }
    auto const invoked = runtime::invokeChecked(_runtime, *_executor, function.address(), entryArgs, results);
    if (!invoked.outcome)
        return std::unexpected { failedCall(invoked, exceptions) };
    return holdResults(results, invoked.refusedGrowth, exceptions);
}

std::expected<void, CallError> Store::callForDebugger([[maybe_unused]] DebuggerKey key,
                                                      Function const& function,
                                                      std::span<Value const> args,
                                                      std::span<Value> results) noexcept
{
    if (!function.isOf(*_id))
        return std::unexpected { CallError { .detail = ForeignHandle {}, .refusedGrowth = {} } };
    auto const exception = std::ranges::find_if(args, [](Value const& value) {
        auto const* const reference = std::get_if<Ref>(&value);
        return reference != nullptr && reference->kind == RefKind::Exn;
    });
    if (exception != args.end())
        return std::unexpected { CallError {
            .detail = ValueMismatch { .kind = MismatchKind::ForeignReference,
                                      .index = static_cast<uint32_t>(exception - args.begin()) },
            .refusedGrowth = {} } };
    auto const around = std::exchange(_debuggerCall, DebuggerCall::InProgress);
    if (_debuggerStops != nullptr && around != DebuggerCall::InProgress)
        _debuggerStops->callBegins();
    auto called = callWithObjects(function, args, results, GivenExceptions::Lent);
    _debuggerCall = around;
    // Within another, what it leaves is that call's: ended now, it would go under the host that made this
    // one, which may be serving a copy of the other's.
    if (_debuggerStops == nullptr || around == DebuggerCall::InProgress)
        return called;
    auto const end =
        _debuggerStops->callEnded(called ? DebuggerCallOutcome::Returned : DebuggerCallOutcome::Failed);
    if (end == DebuggerCallEnd::WaitRefused && !called)
        called.error().detail = Trap { TrapCode::WaitNotAllowed };
    return called;
}

void Store::beginDebuggerStop([[maybe_unused]] DebuggerKey key, std::optional<StackId> hostStack) noexcept
{
    if (_debuggerStops != nullptr)
        _debuggerStops->stopBegan(hostStack);
}

void Store::endDebuggerStop([[maybe_unused]] DebuggerKey key) noexcept
{
    if (_debuggerStops != nullptr)
        _debuggerStops->stopEnded();
}

std::expected<void, CallError> Store::holdResults(std::span<Value> results,
                                                  GrowthRecord const& refusedGrowth,
                                                  GivenExceptions exceptions) noexcept
{
    // The embedder holds them now: an exnref among them must survive later sweeps, and an object is its
    // handle in the innermost RootScope.
    if (exceptions == GivenExceptions::Escaped)
        for (auto const& value: results)
            _runtime.markEscaped(value);
    if (_runtime.hasObjectTypes() && !toHandles(results))
        return std::unexpected { CallError { .detail = Trap { TrapCode::AllocationLimitExceeded },
                                             .refusedGrowth = refusedGrowth } };
    return {};
}

CallError Store::failedCall(runtime::InvocationResult const& invoked, GivenExceptions exceptions) noexcept
{
    // A refused call ran nothing: what is wrong with it is the mismatch its checks found. A Function
    // names a function its store holds, so the refusal always names one; or it came from a typed host
    // function that settles nothing (HostFailureKind::LeafReentry), which is the failure itself.
    if (invoked.entry == runtime::Entry::Refused)
    {
        auto const& failure = std::get<HostFailure>(invoked.outcome.error());
        if (failure.kind == runtime::HostFailureKind::LeafReentry)
            return CallError { .detail = failure, .refusedGrowth = invoked.refusedGrowth };
        ISOLINE_INVARIANT(failure.mismatch.has_value());
        return CallError { .detail = *failure.mismatch, .refusedGrowth = invoked.refusedGrowth };
    }
    return callError(invoked.outcome.error(), invoked.refusedGrowth, exceptions);
}

execution::TypedTarget const* Store::typedTarget(Function const& function)
{
    return _executor->typedTarget(_runtime, function.address());
}

std::optional<CallError> Store::abandonTypedCall(execution::TypedLane& lane) noexcept
{
    auto const ending = lane.abandon();
    return ending.abrupt.transform([&](Abrupt const& abrupt) {
        return callError(abrupt, ending.refusedGrowth, GivenExceptions::Escaped);
    });
}

std::expected<void, CallError> Store::poll(BulkGranule granule) noexcept
{
    return _runtime.poll(PollSite::HostBulk, granule.bytes).transform_error([this](Trap const& trap) {
        return CallError { .detail = trap, .refusedGrowth = _runtime.growthRecord() };
    });
}

GrowthRecord const& InvocationScope::refusedGrowth() const noexcept
{
    ISOLINE_PRECONDITION(!_alive.expired());
    return _held.refusedGrowth();
}

InvocationScope Store::openInvocation() noexcept
{
    return InvocationScope { _runtime, _alive };
}

Store const& Store::ownerOf(Extern const& value) noexcept
{
    return std::visit([](auto const& handle) -> Store const& { return handle._link.owner(); }, value);
}

runtime::ExternValue Store::externValueOf(Extern const& value) noexcept
{
    // Extern's alternatives follow ExternKind's order.
    return runtime::ExternValue {
        .kind = static_cast<ExternKind>(value.index()),
        .address = std::visit([](auto const& handle) -> uint32_t { return handle.address(); }, value)
    };
}

Imports::EntityType Store::entityTypeOf(runtime::ExternValue value) const
{
    switch (value.kind)
    {
        case ExternKind::Func: return _runtime.functionType(value.address);
        case ExternKind::Table: return _runtime.table(value.address).type;
        case ExternKind::Memory: return _runtime.memory(value.address).type;
        case ExternKind::Global: return _runtime.global(value.address).type;
        case ExternKind::Tag: break; // below the switch, so that every kind is a case
    }
    return _runtime.type(_runtime.tag(value.address).typeId);
}

std::expected<void, DefineError> Store::checkHostFunctionType(FuncType const& type) noexcept
{
    return checkDefinable(type);
}

Extern Store::externOf(runtime::ExternValue value) const noexcept
{
    switch (value.kind)
    {
        case ExternKind::Func:
            return Function { handleLink(), value.address, _runtime.functionType(value.address) };
        case ExternKind::Table: return Table { handleLink(), value.address };
        case ExternKind::Memory: return memoryHandle(value.address);
        case ExternKind::Global: return Global { handleLink(), value.address };
        case ExternKind::Tag: break; // below the switch, so that every kind is a case
    }
    return Tag { handleLink(), value.address, _runtime.type(_runtime.tag(value.address).typeId) };
}

std::expected<void, ValueMismatch> Store::checkValue(Value const& value, ValueType const& type) const noexcept
{
    return runtime::checkValues(_runtime, std::span { &value, 1 }, std::span { &type, 1 });
}

Store::PendingHost Store::reserveHost(FuncType const& type, std::shared_ptr<IHostFunction> const& function)
{
    auto const entry =
        _hostFunctions.try_emplace(std::pair { static_cast<IHostFunction const*>(function.get()), type })
            .first;
    return PendingHost { .entry = entry, .type = type, .function = function };
}

std::expected<FuncAddr, runtime::AllocationError> Store::commitHost(PendingHost& pending) noexcept
{
    if (pending.entry->second)
        return *pending.entry->second;
    return _runtime.addHostFunction(std::move(pending.type), std::move(pending.function))
        .transform([&](FuncAddr address) {
            pending.entry->second = address;
            return address;
        });
}

std::expected<MemAddr, InstantiateError> Store::commitShared(PendingShared& pending) noexcept
{
    if (pending.entry->second)
        return *pending.entry->second;
    // A shared memory one of the store's own instances defined, exported and bound again, is that memory:
    // imported again it would be a second address, charged a second time against StoreLimits::maxMemories.
    for (auto const address: std::views::iota(MemAddr { 0 }, static_cast<MemAddr>(_runtime.memoryCount())))
    {
        if (_runtime.memory(address).shared() == pending.memory)
        {
            pending.entry->second = address;
            return address;
        }
    }
    try
    {
        return _runtime.importSharedMemory(pending.memory)
            .transform([&](MemAddr address) {
                pending.entry->second = address;
                return address;
            })
            .transform_error([](runtime::AllocationError const& error) {
                return std::visit([](auto const& refusal) { return InstantiateError { refusal }; }, error);
            });
    }
    catch (std::bad_alloc const&)
    {
        return std::unexpected { InstantiateError { HostMemoryExhausted {} } };
    }
    catch (std::length_error const&)
    {
        return std::unexpected { InstantiateError { HostMemoryExhausted {} } };
    }
}

void Store::discardReservations() noexcept
{
    std::erase_if(_hostFunctions, [](auto const& entry) { return !entry.second.has_value(); });
    std::erase_if(_sharedImports, [](auto const& entry) { return !entry.second.has_value(); });
}

void Store::releaseSharedImports(MemAddr firstMemory) noexcept
{
    std::erase_if(_sharedImports,
                  [firstMemory](auto const& entry) { return entry.second && *entry.second >= firstMemory; });
    _runtime.releaseTrailing(static_cast<TableAddr>(_runtime.tableCount()), firstMemory);
}

Memory Store::memoryHandle(MemAddr address) const noexcept
{
    return Memory { handleLink(), address, _runtime.memory(address).type.sharing };
}

CallError Store::callError(Abrupt const& abrupt,
                           GrowthRecord const& refusedGrowth,
                           GivenExceptions exceptions) noexcept
{
    auto detail =
        std::visit(core::Overloaded {
                       [](Trap const& trap) { return CallError::Detail { trap }; },
                       [](HostFailure const& failure) { return CallError::Detail { failure }; },
                       [this, exceptions](Thrown const& thrown) {
                           // A copy, so the slot stays reclaimable; what it refers to escapes,
                           // an object as its handle in the innermost RootScope (D9).
                           auto const& exception = _runtime.exception(thrown.exception);
                           if (exceptions == GivenExceptions::Escaped)
                               for (auto const& value: exception.payload)
                                   _runtime.markEscaped(value);
                           auto payload = exception.payload;
                           if (!toHandles(payload))
                               return CallError::Detail { Trap { TrapCode::AllocationLimitExceeded } };
                           return CallError::Detail { UncaughtException { .tag = exception.tag,
                                                                          .payload = std::move(payload) } };
                       },
                   },
                   abrupt);
    return CallError { .detail = std::move(detail), .refusedGrowth = refusedGrowth };
}

Instance::Instance(Store& store, uint32_t address) noexcept:
    _store { &store }, _address { address }, _alive { store._alive }
{
}

std::optional<runtime::ExternValue> Instance::exported(std::string_view name, ExternKind kind) const noexcept
{
    // A deleted store names no export.
    if (!isAlive())
        return std::nullopt;
    for (auto const& [exportName, value]: _store->_runtime.moduleInstance(_address).exports)
        if (exportName == name)
            return value.kind == kind ? std::optional { value } : std::nullopt;
    return std::nullopt;
}

std::optional<Function> Instance::function(std::string_view name) const noexcept
{
    return exported(name, ExternKind::Func).transform([this](runtime::ExternValue value) {
        return std::get<Function>(_store->externOf(value));
    });
}

std::optional<Memory> Instance::memory(std::string_view name) const noexcept
{
    return exported(name, ExternKind::Memory).transform([this](runtime::ExternValue value) {
        return std::get<Memory>(_store->externOf(value));
    });
}

std::optional<SharedMemory> Instance::sharedMemory(std::string_view name) const noexcept
{
    return exported(name, ExternKind::Memory).and_then([this](runtime::ExternValue value) {
        auto const& shared = _store->_runtime.memory(value.address).shared();
        return shared != nullptr ? std::optional { SharedMemory { shared } } : std::nullopt;
    });
}

std::optional<Global> Instance::global(std::string_view name) const noexcept
{
    return exported(name, ExternKind::Global).transform([this](runtime::ExternValue value) {
        return std::get<Global>(_store->externOf(value));
    });
}

std::optional<Table> Instance::table(std::string_view name) const noexcept
{
    return exported(name, ExternKind::Table).transform([this](runtime::ExternValue value) {
        return std::get<Table>(_store->externOf(value));
    });
}

std::optional<Tag> Instance::tag(std::string_view name) const noexcept
{
    return exported(name, ExternKind::Tag).transform([this](runtime::ExternValue value) {
        return std::get<Tag>(_store->externOf(value));
    });
}

std::expected<Extern, ExportAccessError> Instance::exportAt(uint32_t index) const noexcept
{
    if (!isAlive())
        return std::unexpected { ExportAccessError::StoreDeleted };
    auto const& exports = _store->_runtime.moduleInstance(_address).exports;
    if (index >= exports.size())
        return std::unexpected { ExportAccessError::OutOfRange };
    return _store->externOf(exports[index].second);
}

std::expected<void, CallError> Instance::callThrough(Function const& function,
                                                     std::span<Value const> const& args,
                                                     std::span<Value> const& results) const noexcept
{
    if (!isAlive())
        return std::unexpected { CallError { .detail = StoreDeleted {}, .refusedGrowth = {} } };
    return _store->callThrough(function, args, results);
}

std::expected<std::span<std::byte>, MemoryAccessError> Instance::memoryRange(Memory const& memory,
                                                                             uint64_t address,
                                                                             uint64_t size) const noexcept
{
    if (!isAlive())
        return std::unexpected { MemoryAccessError::StoreDeleted };
    return _store->memoryRange(memory, address, size);
}

std::expected<MemorySize, MemoryAccessError> Instance::memorySize(Memory const& memory) const noexcept
{
    if (!isAlive())
        return std::unexpected { MemoryAccessError::StoreDeleted };
    return _store->memorySize(memory);
}

ISOLINE_FIBER_SWITCH_SITE fiber::FiberState Store::resumeFiber([[maybe_unused]] ExecutionContextKey key,
                                                               runtime::ExecutionContext& context,
                                                               fiber::Fiber& fiber,
                                                               fiber::ResumeSignal signal)
{
    // An unwound fiber's frames run no guest code (P12 D13): its host functions return without a poll.
    if (signal == fiber::ResumeSignal::Unwind)
        context.markUnwinding();
    if (_debugger != nullptr)
        _debugger->stackResumed(signal);
    auto const on = runtime::ExecutionContextSwitch { _runtime, context };
    return fiber.resume(signal);
}

runtime::ExecutionContext Store::fiberContext([[maybe_unused]] ExecutionContextKey key,
                                              fiber::FiberStack const& stack,
                                              std::optional<uint32_t> nestingCap) const noexcept
{
    return runtime::ExecutionContext::ofFiberStack(_runtime, stack, nestingCap);
}

WaitPolicy Store::waitPolicy() const noexcept
{
    return _runtime.waitPolicy();
}

runtime::IWaitEnvironment& Store::waitEnvironment([[maybe_unused]] ExecutionContextKey key) const noexcept
{
    return _runtime.waitEnvironment();
}

std::expected<runtime::InvocationScope, runtime::Trap> Store::enterHostWork(
    [[maybe_unused]] ExecutionContextKey key) noexcept
{
    // On every stack: at depth 0 of the thread's own, an invocation would start a fresh budget, and the host
    // code a loop runs would charge nobody's.
    ISOLINE_PRECONDITION(_runtime.isStepBudgetRunning());
    if (auto admitted = _runtime.checkInvocationNesting(); !admitted)
        return std::unexpected { admitted.error() };
    return std::expected<runtime::InvocationScope, runtime::Trap> { std::in_place, _runtime };
}

runtime::ForwarderBinding Store::bindForwarder([[maybe_unused]] ForwarderKey key,
                                               Instance const& importer,
                                               uint32_t function)
{
    Require(importer._store == this && importer.isAlive());
    return _runtime.bindForwarder(importer._address, function);
}

std::expected<void, LimitExceeded> Store::chargeInstanceBytes([[maybe_unused]] InstanceBytesKey key,
                                                              uint64_t bytes) noexcept
{
    return _runtime.chargeInstanceBytes(bytes);
}

} // namespace isoline::api
