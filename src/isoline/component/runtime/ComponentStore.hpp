// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Assert.hpp>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/api/EngineIdentity.hpp>
#include <isoline/api/Extern.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/component/Limits.hpp>
#include <isoline/component/binary/Component.hpp>
#include <isoline/component/canonical/Layout.hpp>
#include <isoline/component/canonical/LiftLower.hpp>
#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/runtime/Builtins.hpp>
#include <isoline/component/runtime/CallSides.hpp>
#include <isoline/component/runtime/Completions.hpp>
#include <isoline/component/runtime/ComponentPlan.hpp>
#include <isoline/component/runtime/ElementTypes.hpp>
#include <isoline/component/runtime/FiberWaiting.hpp>
#include <isoline/component/runtime/Forwarding.hpp>
#include <isoline/component/runtime/HostCalls.hpp>
#include <isoline/component/runtime/PassedValues.hpp>
#include <isoline/component/runtime/RecordBytes.hpp>
#include <isoline/component/runtime/Resources.hpp>
#include <isoline/component/runtime/Scheduler.hpp>
#include <isoline/component/runtime/Streams.hpp>
#include <isoline/component/runtime/Waitables.hpp>
#include <isoline/component/types/TypeArena.hpp>
#include <isoline/component/validate/ValidatedComponent.hpp>
#include <isoline/fiber/Fiber.hpp>
#include <isoline/fiber/FiberStack.hpp>
#include <isoline/fiber/FiberStackAllocator.hpp>
#include <isoline/runtime/ExecutionContext.hpp>
#include <isoline/runtime/Waiting.hpp>

namespace isoline::component::runtime
{

class ComponentStore;

/// Whether a direct call's caller is running its own code on the call's behalf, its lowering or its lifting
/// (ComponentInstance::callDirect()): code that may not call into the store, since the call holds a view of
/// the callee's memory that a nested call could grow and move.
enum class CallerCode : uint8_t
{
    Outside, ///< No caller is lowering or lifting: the store may be entered.
    Running, ///< A caller is lowering or lifting: entering the store is a contract violation.
};

/// What a host callee's direct route works with (D7's typed route): the caller's side and core values, which
/// it lifts its arguments from and lowers its results into itself, with no canonical::Values between.
struct DirectHostCall
{
    ComponentStore& store;           ///< The store the call runs in.
    canonical::LiftContext& context; ///< The caller's side: its memory, `realloc`, encoding and polls.
    canonical::LiveBytesBudget&
        budget; ///< The store's: what the lifted arguments are charged to while it runs.
    /// The callee's own cap on them (maxArgumentBytes()), charged within the store's; none for none.
    std::optional<uint64_t> callCap {};
    std::span<isoline::api::Value const> args; ///< The flat arguments, or one pointer to their tuple.
    std::span<isoline::api::Value> results;    ///< The flat results; none when they spill.
    std::optional<uint32_t> resultPointer {};  ///< Where spilled results go, a tuple of them.
};

/// A host callee's direct route: what IHostCallee::directFor() gives for a caller it takes.
class IDirectHostCallee
{
  public:
    virtual ~IDirectHostCallee() = default;

    /// Lifts the arguments from @p call's core values, runs the host, re-checks the store (recheckStore())
    /// once the host returns, and lowers the results into the caller. Synchronous re-entrance is allowed.
    /// @param call The call.
    /// @return Nothing, or the trap or host failure the call ended in, which locks the store down.
    [[nodiscard]] virtual std::expected<void, CallError> call(DirectHostCall& call) noexcept = 0;

  protected:
    IDirectHostCallee() = default;
    IDirectHostCallee(IDirectHostCallee const&) = default;
    IDirectHostCallee& operator=(IDirectHostCallee const&) = default;
    IDirectHostCallee(IDirectHostCallee&&) = default;
    IDirectHostCallee& operator=(IDirectHostCallee&&) = default;
};

/// What a ComponentStore asks of a component function the host implements, synchronous or asynchronous,
/// besides running it: the runtime half of the api layer's host functions (R4), which its Linker adapts onto
/// IHostCallee and IAsyncHostCallee.
class IHostFunctionPolicy
{
  public:
    virtual ~IHostFunctionPolicy() = default;

    /// Checks the results the host built, once ValueBuilder::finish() found them of their types and before
    /// they are lowered into the caller: the api layer takes the owns among them from those the host
    /// holds here. Nothing by default.
    /// @param store The store the call runs in.
    /// @param results The results.
    /// @return Nothing, or the host's failure, which ends the call and locks the store down.
    [[nodiscard]] virtual std::expected<void, isoline::api::HostFailure> checkResults(
        ComponentStore& store, canonical::Values const& results) noexcept
    {
        std::ignore = store;
        std::ignore = results;
        return {};
    }

    /// The most host bytes the arguments a guest passes to one call may take once lifted, counted against
    /// the store's live-bytes budget as well; one more traps HostCallBytes before the callee runs. None by
    /// default: only the store's cap.
    /// @return The cap, or none.
    [[nodiscard]] virtual std::optional<uint64_t> maxArgumentBytes() const noexcept { return std::nullopt; }

    /// One call settled (returned, resolved, failed, cancelled or abandoned, or never started): the ends that
    /// were lifted into its arguments and that the results delivered to its caller do not return are the
    /// callee's to settle, once, on the store's thread; never asked for none. Each call's are its own,
    /// however calls nest. One the host neither adopted nor returns is dropped, its peer told (P12 Task 7b
    /// carry 2).
    /// @param store The store.
    /// @param unreturned Those ends.
    virtual void argumentEndsSettled(ComponentStore& store,
                                     std::span<canonical::EndValue const> unreturned) noexcept = 0;

  protected:
    IHostFunctionPolicy() = default;
    IHostFunctionPolicy(IHostFunctionPolicy const&) = default;
    IHostFunctionPolicy& operator=(IHostFunctionPolicy const&) = default;
    IHostFunctionPolicy(IHostFunctionPolicy&&) = default;
    IHostFunctionPolicy& operator=(IHostFunctionPolicy&&) = default;
};

/// A component function the host implements that returns its results before its call ends.
class IHostCallee: public IHostFunctionPolicy
{
  public:
    /// Runs the function. @p args are lifted from the caller in the types of the caller's `canon lower`,
    /// and @p results takes values of that function's result types; ValueBuilder::finish() checks them
    /// (a mismatch is HostFailure{ResultMismatch}). The host may call back into the store (canonLift()):
    /// synchronous re-entrance is allowed.
    /// @param store The store the call runs in.
    /// @param args The arguments, one root per parameter. The owns among them are the callee's, however the
    ///        call ends.
    /// @param results Receives the results, one root per result.
    /// @return Nothing, or the host's failure, which ends the call and locks the store down.
    [[nodiscard]] virtual std::expected<void, isoline::api::HostFailure> call(
        ComponentStore& store, canonical::Values const& args, canonical::ValueBuilder& results) noexcept = 0;

    /// The direct route a caller of @p type in @p arena takes (D7's typed route): a callee that lifts its
    /// arguments and lowers its results itself, decided once, when the caller's `canon lower` is made.
    /// None by default, and for a type the callee does not take directly.
    /// @param arena The caller's types.
    /// @param type The caller's view of the function's type there.
    /// @return The route, valid while the callee lives; or null.
    [[nodiscard]] virtual IDirectHostCallee* directFor(types::TypeArena const& arena,
                                                       types::FunctionTypeInfo const& type) noexcept
    {
        std::ignore = arena;
        std::ignore = type;
        return nullptr;
    }
};

/// A component function the host implements that may complete later, from any thread (P12 D11): a callee of
/// an async type. Its caller waits or not as its `canon lower` says; the host sees no difference.
class IAsyncHostCallee: public IHostFunctionPolicy
{
  public:
    /// Starts the function: definitions.py's host function, whose on_start ran (@p args) and whose on_resolve
    /// is @p completion. The host settles the completion during the call or later, from any thread; results
    /// settled by the time it returns are delivered at once. It may call back into the store, as a
    /// synchronous host function may.
    /// @param store The store the call runs in. Not for another thread, nor for after the return.
    /// @param args The arguments, one root per parameter, the callee's to keep; it may end them on any
    /// thread.
    ///        The owns among them are its own, however the call ends.
    /// @param completion The host's end of the call; never null.
    /// @return Nothing once it started; or the host's failure, which ends the call, whatever becomes of
    ///         @p completion, and locks the store down.
    [[nodiscard]] virtual std::expected<void, isoline::api::HostFailure> start(
        ComponentStore& store,
        canonical::Values args,
        std::shared_ptr<HostCompletion> completion) noexcept = 0;
};

/// Where the owns the host passed go back when nobody took them (PassedValues), because their lowering
/// failed, their callee never started or their caller was gone: the api layer's table of the owns the host
/// holds.
class IHostOwnSink
{
  public:
    virtual ~IHostOwnSink() = default;

    /// The host holds @p owns again.
    /// @param owns The owns.
    virtual void returned(std::span<canonical::ResourceValue const> owns) noexcept = 0;

  protected:
    IHostOwnSink() = default;
    IHostOwnSink(IHostOwnSink const&) = default;
    IHostOwnSink& operator=(IHostOwnSink const&) = default;
    IHostOwnSink(IHostOwnSink&&) = default;
    IHostOwnSink& operator=(IHostOwnSink&&) = default;
};

/// A component function made by `canon lift`: a core function of an instance, called through the
/// canonical ABI.
struct LiftedFunction
{
    InstanceSide side;             ///< The instance it belongs to, and its types.
    isoline::api::Function core;   ///< The core function lifted.
    types::FunctionTypeId type {}; ///< Its component type, in the side's arena.
    ResolvedOptions options {};    ///< Its canonical options.
};

/// A lifted function of a store, by its number there: stable for the store's life.
struct LiftedRef
{
    uint32_t index = 0; ///< Its number.
};

/// A component function: one an instance lifts, or one the host implements.
using ComponentFunction =
    std::variant<LiftedRef, std::shared_ptr<IHostCallee>, std::shared_ptr<IAsyncHostCallee>>;

/// A core instance of a store, by its number there: an instantiated module's, or one of inline
/// exports.
struct CoreInstanceRef
{
    uint32_t index = 0; ///< Its number.
};

/// A component instance's exports, by its number among the store's instance values.
struct InstanceRef
{
    uint32_t index = 0; ///< Its number.

    /// Two references are equal when their numbers are.
    bool operator==(InstanceRef const&) const = default;
};

/// What a component instance's exports are while its plan has not run to its end: no instance value.
inline constexpr auto UnfinishedInstance = InstanceRef { .index = UINT32_MAX };

/// The code a ComponentStore instantiates: a validated component, its plans and its loaded core modules,
/// and what keeps them alive. The store keeps @ref owner for its own life, as its instances read the
/// rest.
struct ComponentCode
{
    std::shared_ptr<void const> owner;                       ///< Keeps the others alive; never null.
    validate::ValidatedComponent const* validated = nullptr; ///< The component; never null.
    ComponentPlans const* plans = nullptr;                   ///< Its plans; never null.
    std::span<isoline::api::Module const> modules;           ///< Its core modules, by ordinal.
    /// Its plans' forwarded imports, by plan index (planForwarding()), which each run binds as it ends.
    std::span<std::vector<ForwardedImport> const> forwarding;
    isoline::api::EngineIdentity engine; ///< The engine its modules are for.
};

struct Frame;

/// A component, as a slot of sort component holds it: a plan of some code, and the frame its
/// definition ran in, which its outer aliases read (the lexical chain), whoever instantiates it.
struct ComponentRef
{
    ComponentCode const* code = nullptr; ///< Its code, kept by the store; never null.
    uint32_t plan = 0;                   ///< Its plan.
    Frame const* lexical = nullptr;      ///< The frame that defined it; null for a root.
};

/// What a slot of a plan holds at run time (ComponentPlan.hpp): empty for a static entry (a type
/// that is no resource, a core type, a value).
using SlotValue = std::variant<std::monostate,
                               isoline::api::Function,
                               isoline::api::Table,
                               isoline::api::Memory,
                               isoline::api::Global,
                               isoline::api::Tag,
                               isoline::api::Module,
                               CoreInstanceRef,
                               ComponentFunction,
                               ResourceTypeIndex,
                               ComponentRef,
                               InstanceRef>;

/// One run of a plan: the component instance it makes, its slots, and the frame its component was
/// defined in. The store owns every frame for its life, so a component value's lexical frame never
/// dangles.
struct Frame
{
    uint32_t instance = 0;                                          ///< The component instance it makes.
    ComponentRef component {};                                      ///< The component it runs.
    std::array<std::vector<SlotValue>, binary::SortCount> slots {}; ///< By sort, then slot.
};

/// A named value: an export of an instance value.
struct NamedValue
{
    std::string_view name; ///< Its name: the plan's, or the store's copy of the host's.
    SlotValue value;       ///< Its value.
};

/// A host resource type imported into a store: its identity token and destructor (HostImplementor).
struct HostResourceImport
{
    std::shared_ptr<HostResourceIdentity const> identity;   ///< Its identity; never null.
    std::shared_ptr<IHostResourceDestructor> destructor {}; ///< What destroys one; null for nothing.
};

/// An instance the host supplies: its exports, each an entry of ResolvedImports::values before it.
struct HostInstanceImport
{
    std::vector<std::pair<std::string, uint32_t>> exports {}; ///< Name and value index, each below its own.
};

/// A component the host supplies for a component-typed import.
struct ComponentImport
{
    ComponentCode code; ///< Its code, of the store's engine.
};

/// One value supplied for an import: nothing for an instance of types only (D8's SatisfiedByTypes), a
/// host function, a host resource type, a core module, a component, an instance of host values, or an
/// instance of this store.
using ResolvedValue = std::variant<std::monostate,
                                   std::shared_ptr<IHostCallee>,
                                   std::shared_ptr<IAsyncHostCallee>,
                                   HostResourceImport,
                                   isoline::api::Module,
                                   ComponentImport,
                                   HostInstanceImport,
                                   InstanceRef>;

/// What a root component's imports are bound to: a flat table of values, nested instances by index so
/// that nothing recurses, and the value of each import of the root plan, in its order.
struct ResolvedImports
{
    std::vector<ResolvedValue> values {}; ///< Every value; an instance's exports precede it.
    std::vector<uint32_t> imports {};     ///< Per import of the root plan, its value's index.
};

/// Why ComponentStore::instantiate() failed.
enum class InstantiationFailureKind : uint8_t
{
    Reentrant,      ///< Called while a call or instantiation of the store runs (a host function).
    LockedDown,     ///< The store is locked down.
    EngineMismatch, ///< The code is of another engine than the store's: nothing ran.
    /// The imports do not fit: before the first step nothing ran (detail: the import); later, a value an
    /// import supplied lacks what the component reads of it (an export, a resource type).
    ImportMismatch,
    LimitExceeded, ///< A component cap (detail: which).
    /// A core instantiation failed, or the core store's limit on the bytes of instances
    /// (StoreLimits::maxInstanceBytes) has no room for what the component instance keeps (detail: the core
    /// error).
    CoreInstantiation,
    CoreDefinition,      ///< A lowered function or built-in could not be added (detail: the core error).
    Trap,                ///< A trap: a start function's lowered import, a built-in, a resource type cap.
    HostFailure,         ///< A host function a start function called failed.
    HostMemoryExhausted, ///< The host ran out of memory.
};

/// A failed instantiation. Every failure after the first executed step locked the store down.
struct InstantiationFailure
{
    InstantiationFailureKind kind = InstantiationFailureKind::Reentrant; ///< Why.
    /// The import (ImportMismatch, when known), the limit (LimitExceeded), the core error
    /// (CoreInstantiation, CoreDefinition), the trap (Trap) or the host's failure (HostFailure); else
    /// nothing.
    std::variant<std::monostate,
                 uint32_t,
                 ComponentLimit,
                 isoline::api::InstantiateError,
                 isoline::api::DefineError,
                 canonical::Trap,
                 isoline::api::HostFailure>
        detail {};
};

/// Runs a component thread's fiber on its own execution context in a store's core store
/// (api::Store::resumeFiber()): the scheduler's switcher outside tests.
class StoreStackSwitcher final: public IStackSwitcher
{
  public:
    /// @param store The core store; outlives the switcher.
    /// @param key The component runtime's key to the switch.
    /// @param pendingTrap The store's carrier of a trap crossing core frames; outlives the switcher.
    StoreStackSwitcher(isoline::api::Store& store,
                       isoline::api::ExecutionContextKey key,
                       canonical::PendingTrap const& pendingTrap) noexcept:
        _store { &store }, _key { key }, _pendingTrap { &pendingTrap }
    {
    }

    [[nodiscard]] isoline::runtime::ExecutionContext fiberContext(
        fiber::FiberStack const& stack, std::optional<uint32_t> nestingCap) const override
    {
        return _store->fiberContext(_key, stack, nestingCap);
    }

    [[nodiscard]] fiber::FiberState resume(isoline::runtime::ExecutionContext& context,
                                           fiber::Fiber& fiber,
                                           fiber::ResumeSignal signal) override
    {
        auto const state = _store->resumeFiber(_key, context, fiber, signal);
        // D13: an unwound thread's entry takes the Unwound trap its frames carried, so the carrier stays
        // free for the trap that locked the store down, which its entry already took.
        if (signal == fiber::ResumeSignal::Unwind)
            Require(!_pendingTrap->isPending());
        return state;
    }

  private:
    isoline::api::Store* _store;
    isoline::api::ExecutionContextKey _key;
    canonical::PendingTrap const* _pendingTrap; ///< The store's carrier, free after each unwound thread.
};

/// A store's completion queue as its scheduler's loops see it, and the wait for it through the waiter of the
/// store's wait environment (reconciliation item 16), which its interrupter ends.
class StoreCompletions final: public IHostCompletions
{
  public:
    /// @param store The store whose queue it is; outlives this.
    /// @param key The component runtime's key to the store's wait environment.
    StoreCompletions(ComponentStore& store, isoline::api::ExecutionContextKey key) noexcept:
        _store { &store }, _key { key }
    {
    }

    /// Runs what was posted, as one more invocation on the current stack (api::Store::enterHostWork()).
    /// @copydoc IHostCompletions::drain
    [[nodiscard]] std::expected<void, CallError> drain() override;
    /// @copydoc IHostCompletions::outstanding
    [[nodiscard]] uint32_t outstanding() const noexcept override;
    /// @copydoc IHostCompletions::outstandingOf
    [[nodiscard]] uint32_t outstandingOf(uint32_t instance) const noexcept override;
    /// @copydoc IHostCompletions::wait
    [[nodiscard]] std::expected<void, CallError> wait(SuspendedWaits const& suspended) override;
    /// The clock of the store's loop wait environment, which wait() parks on.
    /// @copydoc IHostCompletions::now
    [[nodiscard]] isoline::runtime::MonotonicTime now() const noexcept override;
    /// @copydoc IHostCompletions::wake
    void wake() noexcept override;

  private:
    ComponentStore* _store;
    isoline::api::ExecutionContextKey _key;
};

/// The system's fiber stacks, with a shadow stack wherever the process runs on one: where a store's fiber
/// stacks come from when the embedder injects none. Made once per process, on first use, with its one
/// shadow-stack probe, and shared by every store from then on; safe from any thread, as it keeps no state
/// once made.
/// @return It, for the rest of the process.
/// @throws std::bad_alloc When the host has no memory for the probe, on first use.
[[nodiscard]] fiber::IFiberStackAllocator& systemFiberStacks();

/// How a store of @p engine under @p limits sizes its fibers (D4): how far invocations nest on each, and the
/// part of its stack the host takes, fitted to the reserve, or raised to hold the nesting in Deterministic
/// mode (isoline::runtime::fittedNesting()).
/// @param engine The engine's configuration.
/// @param limits The store's limits.
/// @return The nesting and the host part.
[[nodiscard]] isoline::runtime::FittedNesting fiberNestingOf(isoline::api::EngineConfig const& engine,
                                                             ComponentLimits const& limits) noexcept;

/// The stack each fiber of a store of @p engine under @p limits is given: the engine's guest part (compiled
/// code's native stack; the interpreters keep guest frames on the heap) and the host part.
/// @param engine The engine's configuration.
/// @param limits The store's limits.
/// @return The bytes.
[[nodiscard]] uint64_t fiberStackBytesOf(isoline::api::EngineConfig const& engine,
                                         ComponentLimits const& limits) noexcept;

/// What a ComponentStore is made with besides its engine and its allocator: all of it fixed at construction.
namespace testing
{
    struct CollectorAccess;
} // namespace testing

/// The collector of a component store's core store: its engine's (EngineConfig::collector), unless a test
/// chose another through testing::CollectorAccess, in a header Isoline does not install, as the fiber-root
/// tests put a store under the stress collector; an embedder chooses its collector by its engine.
class CoreCollector
{
  public:
    /// Its engine's.
    constexpr CoreCollector() noexcept = default;

    /// What builds it in place of its engine's; null for its engine's.
    [[nodiscard]] constexpr isoline::api::Store::CollectorFactory factory() const noexcept
    {
        return _factory;
    }

  private:
    friend struct testing::CollectorAccess;

    constexpr explicit CoreCollector(isoline::api::Store::CollectorFactory factory) noexcept:
        _factory { factory }
    {
    }

    isoline::api::Store::CollectorFactory _factory = nullptr; ///< Builds it; null for its engine's.
};

struct ComponentStoreConfig
{
    /// The component caps it enforces; checkStoreLimits() must accept them (checked).
    ComponentLimits limits {};
    /// Observes every poll; none when null; outlives the store.
    isoline::api::IPollObserver* observer = nullptr;
    /// Debugs its guests, as isoline::api::StoreOptions::debugger does a store's, which its core store must
    /// be able to have (checked: isoline::api::Store::checkDebugger()); none when null; outlives the store.
    isoline::debug::Debugger* debugger = nullptr;
    /// Takes back the owns the host passed that a lowering failed to deliver; when null, they are kept for
    /// the store's end or lockdown as a guest's are (undeliver()); outlives the store.
    IHostOwnSink* hostOwns = nullptr;
    /// Where its threads' fiber stacks come from, behind its budget (maxFiberStackBytes) and its pool;
    /// systemFiberStacks() when null; outlives the store.
    fiber::IFiberStackAllocator* fiberStacks = nullptr;
    /// When its calls run on a fiber, and the order its ticks pick ready threads in: the embedder's default,
    /// or a test's (ConcurrencyTestingKey).
    ConcurrencyConfig concurrency {};
    /// The collector of its core store: its engine's, or a test's (CoreCollector).
    CoreCollector collector {};
    /// Told whenever its loop has something new to look at (IStoreWaker), from any thread; held by its
    /// completion queue until that is destroyed. None when null.
    std::shared_ptr<IStoreWaker> waker {};
};

/// A component store (D2): one api::Store holding every core instance of every component instance,
/// the canonical ABI's per-instance state, the resource types and tasks, the store-wide budgets, and
/// whether it is locked down (D6).
///
/// Neither copied nor moved: its functions and frames point at it. One thread at a time, as its
/// api::Store; its interrupter (coreStore().interrupter()) may be raised from any.
class ComponentStore final: public IBuiltinHost, private isoline::api::IDebuggerStops
{
  public:
    /// An empty, live store.
    /// @param engine The engine whose modules it instantiates; its configuration is copied, and its core
    ///               store keeps to its store limits but nests at most limits.maxNestedCalls invocations
    ///               (the lower of that and the engine's maxNestedInvocations).
    /// @param allocator Allocates every linear memory; outlives the store.
    /// @param config Its caps, observer, host-own sink, fiber stacks and concurrency. Precondition
    ///               (checked): checkStoreLimits() accepts its limits, so that the store could make a thread.
    /// @throws std::bad_alloc When the host has no memory for the empty store.
    ComponentStore(isoline::api::Engine const& engine,
                   isoline::api::IMemoryAllocator& allocator,
                   ComponentStoreConfig const& config);

    ComponentStore(ComponentStore const&) = delete;
    ComponentStore& operator=(ComponentStore const&) = delete;
    ComponentStore(ComponentStore&&) = delete;
    ComponentStore& operator=(ComponentStore&&) = delete;
    /// Locks the store down, unwinds every thread it holds and releases the records they leave, as a
    /// lockdown does (releaseRecords()), then lets go of the rest (D13).
    ~ComponentStore() override;

    /// The most host bytes the lists of a store's records take, its core store's among them, beyond the most
    /// records they had at once: the same for every store, whatever it holds.
    /// @return The bytes.
    [[nodiscard]] static uint64_t listSlackBytesBound() noexcept;

    /// The core store every core instance lives in.
    [[nodiscard]] isoline::api::Store& coreStore() noexcept { return *_store; }

    /// Whether guest code may run.
    [[nodiscard]] StoreState state() const noexcept { return _state; }

    /// Locks the store down for good: later calls fail CannotEnter and instantiations LockedDown, without
    /// entering a guest. Idempotent (Component Invariant #1). For the thread that owns the store only,
    /// as every other member: another thread stops a running call with coreStore().interrupter().
    void lockDown() noexcept { _state = StoreState::LockedDown; }

    /// D13: once the store is locked down and the outermost host entry returns, unwinds every thread it holds
    /// (Scheduler::unwindAll()), then releases the records they leave as its end would: the tasks
    /// end, then the buffers of the copies pending through stream and future ends, every host resource a
    /// handle table holds (or an orphan) is destroyed once, every handle table is emptied, and every end and
    /// every waitable destroyed. The asynchronous host calls end after the tasks, as their callers are
    /// waitables: whatever the host settles them with from then on is dropped. Budgets, stacks and host
    /// resources come back at the trap, not at the store's end; no guest code runs on the way. The
    /// completion queue and the API layer's records stay until the end. The one rule of when: no entry is in
    /// progress, neither counted on the host's stack (ActiveCall) nor on a fiber. Every entry is counted for
    /// as long as a frame of it may name the store's records, then calls this, which does nothing but in the
    /// outermost: a call, a drop's guest destructor and instantiate() here; Task 7's tick(), runUntil() and
    /// callAsync() as they land. Precondition (checked): the trap that locked the store down was taken
    /// (pendingTrap() is free), before and after.
    void unwindIfLockedDown() noexcept;

    /// The carrier of a trap crossing core frames (canonical::PendingTrap).
    [[nodiscard]] canonical::PendingTrap& pendingTrap() noexcept override { return _pendingTrap; }

    /// The threads of the guests, for a debugger's client to list: at a stop the host's stack first, where
    /// guest code is in progress on it, then the others in the order they were made.
    /// @return They; none where no call is in progress.
    /// O(threads * exports).
    /// @throws std::bad_alloc When the list cannot be stored.
    [[nodiscard]] std::vector<GuestThread> guestThreads() const;

    /// The component trap that was on its way through core frames as a debugger stopped the guest: what its
    /// client reads at a StopReason::Trap, whose own trap is then the carrier's, HostTrap.
    /// @return It, valid until the stop ends; null for none, as where the core code itself trapped, and
    ///         outside of a stop.
    [[nodiscard]] canonical::Trap const* stoppedTrap() const noexcept
    {
        return _stop && _stop->trap ? &*_stop->trap : nullptr;
    }

    /// @copydoc IBuiltinHost::currentThread
    [[nodiscard]] Thread* currentThread() const noexcept override { return _scheduler.innermostThread(); }

    /// @copydoc IBuiltinHost::currentTask
    [[nodiscard]] Task* currentTask() const noexcept override { return _scheduler.currentTask(); }

    /// @copydoc IBuiltinHost::returnFromTask
    [[nodiscard]] std::expected<void, CallError> returnFromTask(
        Task& task, BuiltinBinding const& binding, std::span<isoline::api::Value const> flatArgs) override;

    /// The store-wide budget of live lifted values (maxLiveValueBytes).
    [[nodiscard]] std::shared_ptr<canonical::LiveBytesBudget> const& liveBytes() const noexcept
    {
        return _liveBytes;
    }

    /// The host buffers its calls' lifts and lowers lease (canonical::ScratchPool).
    [[nodiscard]] canonical::ScratchPool& scratch() noexcept { return _scratch; }

    /// The resource state: handle tables, resource types, tasks.
    [[nodiscard]] ResourceStore& resources() noexcept override { return _resources; }

    /// The scheduler of its component threads.
    [[nodiscard]] Scheduler& scheduler() noexcept { return _scheduler; }

    /// The completions of its host calls: what a host completion posts from any thread, and its loops drain.
    [[nodiscard]] CompletionQueue& completions() noexcept { return *_completions; }

    /// What the store's loop parks through for the host's completions (StoreCompletions::wait()): the
    /// environment its core store's fiber environment wraps, whose clock every suspended wait's deadline is
    /// measured on and whose interrupt wake the core store's interrupter shares.
    /// @return It; as long-lived as the store.
    [[nodiscard]] isoline::runtime::IWaitEnvironment& loopWaitEnvironment() noexcept
    {
        return _fiberWait.loop();
    }

    /// What its core store's waits park through (WaitPolicy::Suspend): they suspend the current thread's
    /// fiber.
    /// @return It; as long-lived as the store.
    [[nodiscard]] FiberWaitEnvironment& fiberWaitEnvironment() noexcept { return _fiberWait; }

    /// Its asynchronous host calls in progress.
    [[nodiscard]] HostCallTable& hostCalls() noexcept { return _hostCalls; }

    /// When its calls run on a fiber (P12 D3), as it was made with: what the calls read once they run on
    /// fibers (Task 5).
    /// @return The policy.
    [[nodiscard]] FiberPolicy fiberPolicy() const noexcept { return _fiberPolicy; }

    /// Its waitables and waitable sets.
    [[nodiscard]] WaitableStore& waitables() noexcept { return _waitables; }

    /// Its stream and future ends, charged to liveBytes(): those a handle table names, and those passing
    /// between two instances, which no table does.
    [[nodiscard]] EndTable& ends() noexcept override { return _ends; }

    /// Instantiates @p code's root plan with @p imports, executing its plans on an explicit stack of
    /// frames (D1). Before any step: refuses a call re-entering the store (Reentrant), a locked-down store,
    /// code of another engine, and imports that do not fit; none of these locks down. Each component
    /// instance, core instance and step is counted before what it counts is created, and a frame's slots
    /// are charged as steps before they are allocated. All core instantiations share one invocation, so
    /// one step budget, their start functions included. Any failure past those refusals locks down, the
    /// root's own slot charge included, as the store has begun converting the imports by then.
    /// @param code The code; kept by the store for its life.
    /// @param imports The root plan's imports.
    /// @return The root component instance's number; or why it failed.
    [[nodiscard]] std::expected<uint32_t, InstantiationFailure> instantiate(
        ComponentCode const& code, ResolvedImports const& imports) noexcept;

    /// The exports of a component instance instantiate() returned.
    /// @param instance Its number (checked).
    /// @return Its exports, ordered by name; none for an instance a failed instantiation left unfinished.
    [[nodiscard]] std::span<NamedValue const> exportsOf(uint32_t instance) const noexcept;

    /// The exports of an instance value.
    /// @param instance It (checked).
    /// @return Its exports, ordered by name.
    [[nodiscard]] std::span<NamedValue const> exportsOf(InstanceRef instance) const noexcept;

    /// The instance value of a component instance instantiate() returned: what another instantiation of
    /// the store imports it as (ResolvedValue's InstanceRef).
    /// @param instance Its number (checked, and finished: one instantiate() returned).
    /// @return Its exports' instance value.
    [[nodiscard]] InstanceRef instanceValueOf(uint32_t instance) const noexcept;

    /// The export @p name of @p instance's root, if a function.
    /// @param instance A number instantiate() returned (checked).
    /// @param name The export's name.
    /// @return The function; none for no such export, another sort, or an unfinished instance.
    [[nodiscard]] std::optional<ComponentFunction> function(uint32_t instance, std::string_view name) const;

    /// The runtime resource type a host resource type is bound to in the store, as a host function
    /// names it in the handles it returns.
    /// @param identity The host type's identity.
    /// @return Its runtime type; none while no instantiation imported it.
    [[nodiscard]] std::optional<ResourceTypeIndex> hostResourceTypeOf(
        HostResourceIdentity const& identity) const;

    /// The resource bindings of a component instance: the runtime type of each resource its types name.
    /// @param instance Its number (checked).
    /// @return Them; they live as long as the store.
    [[nodiscard]] ResourceBindings const& bindings(uint32_t instance) const noexcept;

    /// A lifted function of the store.
    /// @param function Its reference (checked).
    /// @return It.
    [[nodiscard]] LiftedFunction const& lifted(LiftedRef function) const noexcept;

    /// The component instance's canonical state.
    /// @param instance Its number (checked).
    [[nodiscard]] ComponentInstanceState& instanceState(uint32_t instance) noexcept
    {
        return _resources.instances()[instance];
    }

    /// Where the owns of values that were never delivered go (PassedValues gives them back): they left their
    /// holder's table, and no receiver has them (a failed lowering takes back those it added,
    /// ResourceOperations::rollBackLoweredOwns()). The host's go to the sink, if any; a guest's, whose trap
    /// locks the store down, to the store's end or lockdown, which destroys each host resource among them
    /// once. The ends a failed call lifted need no undo: no instance holds them, the store's table still
    /// does, and every failure past a lift locks the store down, which destroys them with the others
    /// (releaseRecords()).
    /// @param owns The owns.
    /// @param holder Who passed them.
    void undeliver(std::span<canonical::ResourceValue const> owns, OwnHolder holder) noexcept;

    /// The entries of the store in progress on the host's stack, nested ones included: calls, an
    /// instantiation and a lockdown's unwind and release (unwindIfLockedDown()). With a call on a fiber
    /// (scheduler().currentThread()), what makes the store busy: it refuses a re-entrant instantiate().
    [[nodiscard]] uint32_t activeCalls() const noexcept { return _hostActiveCalls; }

    /// Counts an entry in progress (ActiveCall, DirectCall): on the host's stack, in activeCalls(); on a
    /// fiber, the fiber running is what tells it. Precondition (checked): no direct
    /// call's caller is lowering or lifting (CallerCode::Running).
    void enterCall() noexcept
    {
        requireOutsideCallerCode();
        if (_scheduler.currentThread() == nullptr)
            ++_hostActiveCalls;
    }

    /// Precondition (checked) of every way into the store's handles and calls: no direct call's caller is
    /// lowering or lifting (CallerCode::Running), which may not reach the store.
    void requireOutsideCallerCode() const noexcept { Require(_callerCode == CallerCode::Outside); }

    /// Marks a direct call's caller as running its lowering or lifting, or as done with it
    /// (DirectCall::runCallerCode()).
    void setCallerCode(CallerCode code) noexcept { _callerCode = code; }

    /// @return Whether code that may not enter the store runs (setCallerCode()).
    [[nodiscard]] CallerCode callerCode() const noexcept { return _callerCode; }

    /// Ends what enterCall() counted, on the stack it counted on.
    void leaveCall() noexcept
    {
        if (_scheduler.currentThread() == nullptr)
            --_hostActiveCalls;
    }

    [[nodiscard]] std::expected<void, canonical::Trap> callGuestDestructor(
        GuestImplementor const& implementor, uint32_t callerInstance, uint64_t rep) override;

  private:
    struct Instantiation;

    /// What a stop of the debugger set aside, for its client's calls to find and to leave the store as it
    /// was.
    struct Stop
    {
        std::optional<canonical::Trap> trap {};            ///< The trap on its way.
        StoreState state = StoreState::Live;               ///< Whether the store was locked down.
        std::optional<isoline::api::StackId> hostStack {}; ///< The host's, where guest code is on it.
    };

    /// Sets the trap on its way aside and holds the threads (Scheduler::hold()).
    void stopBegan(std::optional<isoline::api::StackId> hostStack) noexcept override;

    /// Undoes what a failed call of the client's did to the store, as it ended that call alone: the trap on
    /// its way, the lockdown, the threads it made, and what it left pending (abandonNew()). No other thread
    /// ran in it, whose trap would have locked the store down with reason.
    [[nodiscard]] isoline::api::DebuggerCallEnd callEnded(
        isoline::api::DebuggerCallOutcome outcome) noexcept override;

    /// Counts what is in progress as the guest's own, not the call's of the debugger's client that begins
    /// now. O(the handles of the store): so it is done here and not at each stop, of which one step may have
    /// thousands.
    void callBegins() noexcept override;

    /// Gives back what stopBegan() set aside, in place of a trap the client left behind by calling through
    /// the store itself.
    void stopEnded() noexcept override;

    /// The exports of a core instance, ordered by name.
    struct CoreInstanceExports
    {
        std::vector<std::pair<std::string_view, isoline::api::Extern>> exports {};
        /// The module instance; none for a synthesized core instance.
        std::optional<isoline::api::Instance> instance {};
    };

    [[nodiscard]] std::expected<void, InstantiationFailure> checkImports(
        ComponentCode const& code, ResolvedImports const& imports) const;
    [[nodiscard]] std::expected<uint32_t, InstantiationFailure> run(ComponentCode const& code,
                                                                    ResolvedImports const& imports);
    [[nodiscard]] std::expected<SlotValue, InstantiationFailure> importValue(
        ResolvedValue const& value, std::span<SlotValue const> converted);
    [[nodiscard]] std::expected<ResourceTypeIndex, InstantiationFailure> hostResourceType(
        HostResourceImport const& resource);
    /// Counts @p records against StoreLimits::maxInstanceBytes of the core store, before they are made.
    /// @return Nothing; or CoreInstantiation with LimitExceeded{Limit::InstanceBytes}, nothing counted.
    [[nodiscard]] std::expected<void, InstantiationFailure> chargeRecords(ComponentRecords const& records);
    [[nodiscard]] ComponentCode const& keep(ComponentCode const& code);
    /// The name the outermost instance that exports @p function has for it, for guestThreads(). O(exports).
    /// @return It; empty where none does, and for null.
    [[nodiscard]] std::string_view exportNameOf(LiftedFunction const* function) const noexcept;
    [[nodiscard]] InstanceRef addInstance(std::vector<NamedValue> exports);

    /// Unwinds every thread, then releases the records they leave, each kind before what it points into
    /// (reconciliation item 9): the tasks; the pending copies' buffers, which name an instance and its
    /// memory; the lends, the host resources and the handle tables, whose entries name ends and waitables;
    /// the ends, then the waitables and the sets either may be in. The store is busy meanwhile, so a host
    /// destructor it runs enters nothing. Precondition (checked): no thread runs; the store is locked down.
    void releaseRecords() noexcept;

    friend struct Instantiation;

    ComponentLimits _limits;
    IHostOwnSink* _hostOwns;
    isoline::api::EngineIdentity _identity;
    /// What its loop parks through where its engine runs threads and the host has the futex row (as an
    /// api::Store makes for itself: SystemWaitEnvironment::futexForOneStore()); null otherwise.
    std::unique_ptr<isoline::runtime::SystemWaitEnvironment> _futexWait;
    /// What its loop parks through otherwise: slices of its engine's waitInterruptSlice.
    isoline::runtime::SystemWaitEnvironment _slicedWait;
    /// What its core store's waits park through (WaitPolicy::Suspend), wrapping the loop's environment.
    /// Before _store, which refers to it from its construction on, and outlives it.
    FiberWaitEnvironment _fiberWait;
    std::unique_ptr<isoline::api::Store> _store;
    ResourceStore _resources;
    std::shared_ptr<canonical::LiveBytesBudget> _liveBytes;
    WaitableStore _waitables;       ///< Its waitables, charged to _liveBytes.
    ElementTypeTable _elementTypes; ///< What its ends carry, charged to _liveBytes.
    EndTable _ends; ///< Its stream and future ends, charged to _liveBytes; they leave _waitables' sets.
    fiber::BudgetedFiberStackAllocator _fiberBudget; ///< maxFiberStackBytes, before the system.
    fiber::PooledFiberStackAllocator _fiberPool;     ///< Reuses stacks, still charged, before the budget.
    StoreStackSwitcher _switcher;                    ///< Runs a thread's fiber on its context.
    std::shared_ptr<CompletionQueue> _completions;   ///< Host calls' completions; closed at its end.
    HostCallTable _hostCalls;                        ///< Its asynchronous host calls in progress.
    StoreCompletions _hostCompletions;               ///< What the scheduler drains and waits for.
    Scheduler _scheduler;                            ///< Its threads; unwound first at its end.
    FiberPolicy _fiberPolicy;                        ///< When its calls run on a fiber.
    canonical::ScratchPool _scratch {}; ///< The buffers lifts and lowers lease, reused across calls.
    canonical::PendingTrap _pendingTrap {};
    std::optional<Stop> _stop {}; ///< The debugger's stop in progress.
    StoreState _state = StoreState::Live;
    uint32_t _hostActiveCalls = 0;                ///< The entries in progress on the host's stack.
    CallerCode _callerCode = CallerCode::Outside; ///< Whether a direct call's caller lowers or lifts.
    uint32_t _coreInstances = 0;                  ///< Core instances created, against maxCoreInstances.
    std::deque<ComponentCode> _codes {};          ///< Every code instantiated, kept for the store's life.
    /// _codes by identity (owner, plans), so keep() finds one in O(log n).
    std::map<std::pair<void const*, ComponentPlans const*>, std::size_t> _codeIndex {};
    uint64_t _hostNameBytes = 0;  ///< The bytes of _hostNames, charged to _liveBytes until the store goes.
    std::deque<Frame> _frames {}; ///< Every plan run.
    std::deque<ResourceBindings> _bindings {};               ///< Per component instance, by its number.
    std::deque<LiftedFunction> _lifted {};                   ///< Every lifted function, by LiftedRef.
    std::deque<CoreInstanceExports> _coreInstanceExports {}; ///< Every core instance, by CoreInstanceRef.
    std::deque<std::vector<NamedValue>> _instanceValues {};  ///< Every instance value, by InstanceRef.
    /// Per component instance, its exports; UnfinishedInstance while its plan has not run to its end.
    std::vector<InstanceRef> _roots {};
    std::deque<std::string> _hostNames {}; ///< The host's export names, copied.
    std::map<HostResourceIdentity const*, ResourceTypeIndex> _hostResources {};  ///< By identity.
    std::vector<std::shared_ptr<HostResourceIdentity const>> _hostIdentities {}; ///< Keeps them alive.
};

/// Counts an entry of a store in progress while it lives (ComponentStore::enterCall()): the store is busy, so
/// it refuses instantiate(), may not be moved or destroyed, and its lockdown unwinds and releases nothing.
/// Held for as long as a frame of the entry may name the store's records.
class ActiveCall
{
  public:
    /// @param store The store entered; outlives the entry.
    explicit ActiveCall(ComponentStore& store) noexcept: _store { &store } { store.enterCall(); }
    ActiveCall(ActiveCall const&) = delete;
    ActiveCall& operator=(ActiveCall const&) = delete;
    ActiveCall(ActiveCall&&) = delete;
    ActiveCall& operator=(ActiveCall&&) = delete;
    ~ActiveCall() { _store->leaveCall(); }

  private:
    ComponentStore* _store;
};

/// Marks the store as running code that may not enter it (CallerCode::Running) while it lives, as a direct
/// call's lowering and lifting are: a host's in-place access to a guest's bytes
/// (api::Destination::writeDirect()), which guest code could grow and move. What was marked before comes back
/// as it ends.
class NoStoreEntry
{
  public:
    /// @param store The store; outlives the scope.
    explicit NoStoreEntry(ComponentStore& store) noexcept: _store { &store }, _previous { store.callerCode() }
    {
        store.setCallerCode(CallerCode::Running);
    }
    NoStoreEntry(NoStoreEntry const&) = delete;
    NoStoreEntry& operator=(NoStoreEntry const&) = delete;
    NoStoreEntry(NoStoreEntry&&) = delete;
    NoStoreEntry& operator=(NoStoreEntry&&) = delete;
    ~NoStoreEntry() { _store->setCallerCode(_previous); }

  private:
    ComponentStore* _store;
    CallerCode _previous;
};

} // namespace isoline::component::runtime
