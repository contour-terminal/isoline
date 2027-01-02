// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Assert.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>
#include <vector>

#include <isoline/Inline.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/component/api/AsyncHost.hpp>
#include <isoline/component/api/CallError.hpp>
#include <isoline/component/api/Component.hpp>
#include <isoline/component/api/HostObjects.hpp>
#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/runtime/Calls.hpp>
#include <isoline/component/runtime/ComponentStore.hpp>
#include <isoline/component/runtime/Resources.hpp>

namespace isoline::component::api
{

class ComponentStore;
struct StoreState;
class Linker;

using canonical::ResourceValue;
using runtime::FirstStoreThread;
using runtime::GuestThread;
using runtime::GuestThreadId;
using runtime::GuestThreadState;
using runtime::GuestWait;
using runtime::GuestWaitTable;
using runtime::HostResourceIdentity;
using runtime::HostStackThread;
using runtime::IHostResourceDestructor;

/// What tells an embedder that a store's loop has something new to look at (runtime::IStoreWaker): a host
/// completion arrived, a stream's Waker woke, a call's record was released. Any thread; a hint.
using runtime::IStoreWaker;

/// A resource type the host defines (Linker::defineResource()): a name for messages and what destroys
/// one.
///
/// Its identity is one shared token: copies of one HostResourceType are the same resource type, so two
/// imports a linker satisfies with copies of one (`resource1` and `resource1-again`) pass handles
/// between them. Two types constructed apart are two, whatever their names.
class HostResourceType
{
  public:
    /// A fresh resource type.
    /// @param name Its name, for messages; Linker::defineResource() refuses one that is not UTF-8.
    /// @param destructor What destroys one, once per own dropped or left in a guest table at the store's
    ///                   end or lockdown; null for a type with nothing to destroy.
    /// @throws std::bad_alloc When the identity cannot be stored.
    HostResourceType(std::string name, std::shared_ptr<IHostResourceDestructor> destructor);

    /// A fresh object-backed resource type (P14a D6): each resource is a host object a store holds
    /// (ComponentStore::newObject()), destroyed when its last own drops. Every copy shares its one object
    /// table.
    /// @param name Its name, for messages.
    /// @return The type.
    /// @throws std::bad_alloc When the identity or the table cannot be stored.
    [[nodiscard]] static HostResourceType objectBacked(std::string name);

    /// Its object table; null unless it is object-backed (objectBacked()).
    [[nodiscard]] std::shared_ptr<HostObjectTable> const& objects() const noexcept { return _objects; }

    /// Its name.
    [[nodiscard]] std::string const& name() const noexcept { return _identity->name; }

    /// Its identity token, shared by its copies.
    [[nodiscard]] std::shared_ptr<HostResourceIdentity const> const& identity() const noexcept
    {
        return _identity;
    }

    /// What destroys one; null for nothing.
    [[nodiscard]] std::shared_ptr<IHostResourceDestructor> const& destructor() const noexcept
    {
        return _destructor;
    }

    /// Two types are equal when they share an identity: when one is a copy of the other.
    [[nodiscard]] bool operator==(HostResourceType const& other) const noexcept
    {
        return _identity == other._identity;
    }

  private:
    friend class ComponentInstance;

    HostResourceType(std::shared_ptr<HostResourceIdentity const> identity,
                     std::shared_ptr<IHostResourceDestructor> destructor) noexcept:
        _identity { std::move(identity) }, _destructor { std::move(destructor) }
    {
    }

    std::shared_ptr<HostResourceIdentity const> _identity;
    std::shared_ptr<IHostResourceDestructor> _destructor;
    std::shared_ptr<HostObjectTable> _objects {}; ///< Its objects, for an object-backed type; else null.
};

/// What an embedder keeps per store (P14a D8: WASI's per-store context), which host functions reach through
/// ComponentStore::embedderState(). The store owns it and destroys it last, after every host object and own.
class IEmbedderState
{
  public:
    virtual ~IEmbedderState() = default;

    /// The state of another embedder this one wraps, which a host function asking for a state of its kind
    /// finds through it (typed::HostCall::state()): how one store serves two embedders' host functions, as
    /// the C API's stores serve WASI's. None by default.
    /// @return It; null for none.
    [[nodiscard]] virtual IEmbedderState* wrapped() noexcept { return nullptr; }

  protected:
    IEmbedderState() = default;
    IEmbedderState(IEmbedderState const&) = default;
    IEmbedderState& operator=(IEmbedderState const&) = default;
    IEmbedderState(IEmbedderState&&) = default;
    IEmbedderState& operator=(IEmbedderState&&) = default;
};

/// What an embedder gives one store beside its configuration: its own state, its waker and its poll
/// observer. Each may be absent.
struct StoreEmbedding
{
    /// What the embedder keeps per store (ComponentStore::embedderState()); destroyed last, with the store.
    std::unique_ptr<IEmbedderState> embedderState {};
    /// Told whenever the store's loop has something new to look at, from any thread (IStoreWaker): what lets
    /// an event loop tick the store without polling. Held until the store's completion queue is destroyed.
    std::shared_ptr<IStoreWaker> waker {};
    /// Observes every poll; none when null; outlives the store.
    isoline::api::IPollObserver* observer = nullptr;
};

/// The permit to make a HostComponentContext from a store's state: only ComponentStore and
/// HostComponentContext make one, and hands it to the host callees it creates, so no other code builds a
/// context that bypasses the store's checks.
class HostContextPermit
{
  private:
    friend class ComponentStore;
    friend class HostComponentContext;
    HostContextPermit() noexcept = default;
};

/// What a host function is given beside its values: the store it runs in. A host function blocked on a
/// fiber, in a call back into the store, may outlive the call that led to it, and the store may move
/// meanwhile: the context follows it.
class HostComponentContext
{
  public:
    /// The context of a call in @p store.
    /// @param store The store, which is not gone (checked); its state outlives the context.
    explicit HostComponentContext(ComponentStore& store) noexcept;

    /// The context of a call in the store whose state is @p state: what the store's own host callees make,
    /// which hold its state rather than the store, as the store may move; and which need not reach the store
    /// for its state on every call.
    /// @param state The store's state; outlives the context.
    /// @param permit Proof that the store's own callee makes it.
    HostComponentContext(StoreState& state, HostContextPermit permit) noexcept: _state { &state }
    {
        static_cast<void>(permit);
    }

    /// The store the call runs in: a host function may call back into its instances (synchronous
    /// re-entrance), but not instantiate in it, nor move it.
    /// @return It, where it is now; a store that tears down, which refuses everything, once its end unwinds
    /// the host function. The reference holds only until the next call into the store: a nested call may
    /// block, and the embedder may move the store meanwhile, so a body that keeps it across one asks again.
    [[nodiscard]] ComponentStore& store() noexcept;

    /// An own of a host resource, to return to the guest: the guest's table takes it when it is lowered.
    /// @param type The resource's type, one the store's instantiations imported.
    /// @param rep The host's representation of the resource.
    /// @return The handle value; or WrongResource when no instantiation of the store imported @p type.
    /// @throws std::bad_alloc When the trap's message cannot be stored.
    [[nodiscard]] std::expected<ResourceValue, canonical::Trap> newOwn(HostResourceType const& type,
                                                                       uint32_t rep) const;

    /// Drops an own the host holds: ComponentStore::drop() of the store the call runs in.
    /// @param value The own.
    /// @return As ComponentStore::drop().
    [[nodiscard]] std::expected<void, ComponentCallError> drop(ResourceValue value) const noexcept;

    /// Runs @p work on the store's thread in the next turn of its loop, before any thread that turn resumes
    /// (ComponentStore::tick(); a waiting call's loop drains too): what a host function, or a work deferred
    /// before, needs of the store after it returned. The work counts as outstanding until it ran, so a loop
    /// waits for it rather than deadlock, and it runs as a host function does: it may call into the store,
    /// not run its loop, and fails as a host function fails, with a HostFailure that locks the store down
    /// (the loop's turn returns it, ComponentCallFailure::HostFailure). It never runs once the store locked
    /// down, or is gone. The store's thread only.
    /// @param work What to run; it must not throw.
    /// @return Nothing; or CannotEnter when the store is locked down, LiveValueBytes when its budget has no
    ///         room for the work's record (HostCallBytes): nothing is deferred.
    /// @throws std::bad_alloc When the work cannot be stored: nothing is deferred.
    [[nodiscard]] std::expected<void, canonical::Trap> deferToNextTurn(
        std::function<std::expected<void, isoline::api::HostFailure>(HostComponentContext&)> work) const;

  private:
    StoreState* _state; ///< The store's state, which stays where it is as the store moves.
};

/// A host function's direct route (D7's typed route, Task 23b): it lifts its arguments from the caller's core
/// values and memory, and lowers its results into them, itself, with no canonical::Values between.
/// IHostComponentFunction::direct() gives it.
class IDirectHostComponentFunction
{
  public:
    virtual ~IDirectHostComponentFunction() = default;

    /// Whether a caller of @p type in @p arena takes the route: its type is the one the function lifts and
    /// lowers, labels of parameters aside. Asked once, when the caller's `canon lower` is made.
    /// @param arena The caller's types.
    /// @param type The caller's view of the function's type.
    /// @return true when the route takes it.
    [[nodiscard]] virtual bool takes(types::TypeArena const& arena,
                                     types::FunctionTypeInfo const& type) const = 0;

    /// Runs the function for @p call: as runtime::IDirectHostCallee::call(), with the store's context.
    /// @param context The store the call runs in.
    /// @param call The caller's side and core values.
    /// @return Nothing, or the trap or host failure the call ended in.
    [[nodiscard]] virtual std::expected<void, runtime::CallError> call(
        HostComponentContext& context, runtime::DirectHostCall& call) noexcept = 0;

  protected:
    IDirectHostComponentFunction() = default;
    IDirectHostComponentFunction(IDirectHostComponentFunction const&) = default;
    IDirectHostComponentFunction& operator=(IDirectHostComponentFunction const&) = default;
    IDirectHostComponentFunction(IDirectHostComponentFunction&&) = default;
    IDirectHostComponentFunction& operator=(IDirectHostComponentFunction&&) = default;
};

/// A component function the host implements, bound to a name by Linker::defineFunction().
class IHostComponentFunction
{
  public:
    virtual ~IHostComponentFunction() = default;

    /// Runs the function. @p args are of the importer's view of the function type, which the linker
    /// matched against the type it was defined with; @p results takes values of its result type, which
    /// ValueBuilder::finish() checks after the call (a mismatch is HostFailure{ResultMismatch} and locks
    /// the store down). An own among @p args is the host's now (R12): it drops it with
    /// ComponentStore::drop(), or hands it back. Destroying @p args runs no destructor.
    ///
    /// It must not throw: the function is noexcept, so an exception ends the process, and nothing
    /// unwinds into the guest. A host that fails returns its failure, which ends the call, as a trap
    /// does, and locks the store down.
    /// @param context The store the call runs in.
    /// @param args The arguments, one root per parameter.
    /// @param results Receives the results, one root per result.
    /// @return Nothing, or the host's failure.
    [[nodiscard]] virtual std::expected<void, isoline::api::HostFailure> call(
        HostComponentContext& context,
        canonical::Values const& args,
        canonical::ValueBuilder& results) noexcept = 0;

    /// Its direct route, if it has one: callers whose type it takes call it there instead of call(). None by
    /// default.
    /// @return The route, valid while the function lives; or null.
    [[nodiscard]] virtual IDirectHostComponentFunction* direct() noexcept { return nullptr; }

  protected:
    IHostComponentFunction() = default;
    IHostComponentFunction(IHostComponentFunction const&) = default;
    IHostComponentFunction& operator=(IHostComponentFunction const&) = default;
    IHostComponentFunction(IHostComponentFunction&&) = default;
    IHostComponentFunction& operator=(IHostComponentFunction&&) = default;
};

/// A function an instance exports, as ComponentInstance::function() found it: valid for calls through
/// any instance of the store it came from, while that store lives.
class ComponentFunction
{
  public:
    /// The function's type, in its component's arena: its parameters and result.
    /// @return It; null once its store is gone, as the arena may be gone with it.
    [[nodiscard]] types::FunctionTypeInfo const* type() const noexcept;

    /// The arena its type's ids are of.
    /// @return It; null once its store is gone, as type() is.
    [[nodiscard]] types::TypeArena const* types() const noexcept
    {
        return _alive.expired() ? nullptr : _arena;
    }

    /// Two handles are equal when they name one function of one store.
    [[nodiscard]] bool operator==(ComponentFunction const& other) const noexcept;

  private:
    friend class ComponentInstance;
    friend class ComponentStore;

    ComponentFunction(uint64_t serial,
                      std::weak_ptr<void const> alive,
                      runtime::ComponentFunction function,
                      runtime::InstanceSide side,
                      types::FunctionTypeId type) noexcept:
        _serial { serial },
        _alive { std::move(alive) },
        _function { std::move(function) },
        _arena { side.arena },
        _side { side },
        _type { type }
    {
    }

    uint64_t _serial;
    std::weak_ptr<void const> _alive; ///< The store's alive-token; expired once the store is gone.
    /// What it calls: a function an instance lifts, or a host function an instance re-exports.
    runtime::ComponentFunction _function;
    types::TypeArena const* _arena;
    /// The types and resource bindings its arguments and results are of: the lifting instance's, or the
    /// re-exporting one's; its pointers are the store's, read only while the store lives.
    runtime::InstanceSide _side;
    types::FunctionTypeId _type;
};

/// An instance of a component in a ComponentStore: its exports, called through the canonical ABI.
///
/// Cheap to copy; it refers to its store without keeping it alive, and keeps its component alive. Once
/// the store is gone every member refuses (StoreDeleted) rather than reach it.
class ComponentInstance
{
  public:
    /// The function exported at @p path: export names joined by `#` (`api#run` for the export `run` of
    /// the instance the root exports as `api`). As a Linker matches an import, a name finds the export of
    /// that exact name; else, for an interface name with a version, the highest semver-compatible version
    /// exported (`wasi:cli/run@0.3.2#run` finds the `run` of a guest built against 0.3.0).
    /// @param path The path.
    /// @return The function: one the instance lifts, or a host function it re-exports from its imports,
    ///         typed as the instance exports it; none for no such export or an export of another sort; or
    ///         StoreDeleted once the store is gone.
    [[nodiscard]] std::expected<std::optional<ComponentFunction>, ComponentCallError> function(
        std::string_view path) const;

    /// The core module exported at @p path (function()'s paths), as Wasmtime's script runner defines a named
    /// component's modules in its linker.
    /// @param path The path.
    /// @return The module; none for no such export or an export of another sort; or StoreDeleted once
    ///         the store is gone.
    [[nodiscard]] std::expected<std::optional<isoline::api::Module>, ComponentCallError> module(
        std::string_view path) const;

    /// The resource type exported at @p path (function()'s paths) as a host resource type, which a Linker
    /// defines (Linker::defineResource()) for another store's components to import: a host's resource
    /// type the instance re-exports is that type; a guest's has an identity of its own, one per store and
    /// runtime type however often it is asked for, and no host destructor (its guest destroys it). As
    /// Wasmtime's script runner defines a named component's resources in its linker.
    /// @param path The path.
    /// @return The type; none for no such export or an export of another sort; or StoreDeleted once the
    ///         store is gone.
    /// @throws std::bad_alloc When a guest type's identity cannot be stored.
    [[nodiscard]] std::expected<std::optional<HostResourceType>, ComponentCallError> resource(
        std::string_view path) const;

    /// Calls @p function with @p args, which the call lends and the caller keeps. Before anything runs
    /// it refuses a store that is gone (StoreDeleted), a function of another store (ForeignFunction), a
    /// locked-down store (LockedDown), and arguments not of the function's arena, count or types,
    /// handles not of the resource types its parameters name, or owns the host does not hold
    /// (ArgumentMismatch); none of these changes the store. The owns among @p args pass to the guest, so
    /// the host holds them no longer; the owns among the results are the host's. After a call that failed,
    /// the host holds again every own of @p args that the callee never took (ComponentStore::hostHolds()
    /// tells): drop() still destroys those of a host type, though the store is locked down, and refuses those
    /// of a guest's type (LockedDown), which end with the store. Any failure past the refusals locks the
    /// store down (D6). As canonical calls do, the host running out of memory ends the process. A host
    /// function the instance re-exports is called as a guest calls it (runtime::callComponentFunction()):
    /// the owns among @p args pass to the host function, which holds them as its arguments, and the owns
    /// it returns pass back to the caller. The stream and future ends among the results are the host's too,
    /// held by the store for no handle until HostStream::adopt() or HostFuture::adopt() claims one, and
    /// counted against ComponentLimits::maxHostOwns with the owns; past that cap the call fails
    /// ResourceExhausted and the store locks down.
    /// @param function A function of this instance's store.
    /// @param args One root per parameter, built in the function's arena (argumentsFor()).
    /// @return The results, one root per result, in the function's arena; or how the call failed.
    [[nodiscard]] std::expected<canonical::Values, ComponentCallError> call(
        ComponentFunction const& function, canonical::Values const& args) noexcept;

    /// The plan of direct calls of @p function (runtime::directPlanOf()), for callDirect(): made once, at a
    /// binding. Its calls lease at most @p scratchBuffers of the store's scratch buffers at once, which the
    /// store then holds, so that no call allocates one.
    /// @param function A function.
    /// @param signature The caller's flattening of it (checked: equal to the function's).
    /// @param scratchBuffers The buffers a call leases at once at most.
    /// @return The plan; none for a host function an instance re-exports, a function whose type holds a
    ///         handle, another store's, or once the store is gone.
    /// @throws std::bad_alloc When the plan or the buffers cannot be allocated.
    [[nodiscard]] std::optional<runtime::DirectPlan> planDirect(ComponentFunction const& function,
                                                                canonical::CoreSignature const& signature,
                                                                std::size_t scratchBuffers);

    /// Calls @p function with the caller's own lowering and lifting (D7's typed route): @p lower writes the
    /// arguments' core values and @p lift reads the results', each through the callee's side, with no
    /// canonical::Values between (runtime::canonLiftDirect()). As call(), it refuses a store that is gone,
    /// a function of another store and a locked-down store before anything runs, and any failure past them
    /// locks the store down. @p lower and @p lift are the canonical ABI's lowering and lifting, run on the
    /// call's behalf through a view of the callee's memory: neither may call into the store (another call,
    /// which could grow and move that memory), a contract violation (checked: runtime::CallerCode).
    /// @param function A function of this instance's store.
    /// @param plan Its plan (planDirect()).
    /// @param values Its core values, as many each way as @p plan says (checked). Arguments @p lower leaves
    ///        not of the function's core types fail the call ArgumentMismatch (a host failure), the callee
    ///        not run.
    /// @param lower Lowers the arguments into them, called directly:
    ///        `std::expected<void, runtime::CallError>(canonical::LiftContext&)`.
    /// @param lift Lifts the results from them, as @p lower.
    /// @return Nothing; or how the call failed.
    template <typename Lower, typename Lift>
    [[nodiscard]] ISOLINE_ALWAYS_INLINE std::expected<void, ComponentCallError> callDirect(
        ComponentFunction const& function,
        runtime::DirectPlan const& plan,
        runtime::DirectValues values,
        Lower& lower,
        Lift& lift) noexcept
    {
        auto const store = directStore(function, plan);
        if (!store)
            return std::unexpected { callError(store.error()) };
        if (auto called = runtime::canonLiftDirect(**store, plan, values, lower, lift); !called)
            return std::unexpected { directFailure(std::move(called.error())) };
        return {};
    }

    /// A builder of @p function's arguments: its arena, one root per parameter, charged to the store's
    /// live-bytes budget.
    /// @param function A function.
    /// @return The builder; or StoreDeleted once the store is gone (the budget is the store's).
    /// @throws std::bad_alloc When the builder cannot be stored.
    [[nodiscard]] std::expected<canonical::ValueBuilder, ComponentCallError> argumentsFor(
        ComponentFunction const& function) const;

    /// The component it is an instance of.
    [[nodiscard]] Component const& component() const noexcept { return _component; }

    /// The runtime resource type that @p handle, an own or borrow type of @p function's arena, names in
    /// this store: what a handle passed there must be of.
    /// @param function A function of this instance's store.
    /// @param handle A type of its arena.
    /// @return The runtime type; none for a type that names no resource, a function of another store, or
    ///         a store that is gone.
    [[nodiscard]] std::optional<canonical::ResourceTypeIndex> resourceTypeOf(
        ComponentFunction const& function, types::TypeId handle) const;

    /// The runtime resource type a host resource type is in this store.
    /// @param type The host resource type.
    /// @return It; none while no instantiation of the store imported @p type, or once the store is gone.
    [[nodiscard]] std::optional<canonical::ResourceTypeIndex> hostResourceTypeOf(
        HostResourceType const& type) const;

    /// How many owns of @p own's resource the host holds in this store (ComponentStore::hostHolds()).
    /// @return The count; 0 once the store is gone.
    [[nodiscard]] uint32_t hostHolds(ResourceValue const& own) const noexcept;

    /// Whether it belongs to @p store.
    [[nodiscard]] bool belongsTo(ComponentStore const& store) const noexcept;

  private:
    friend class ComponentStore;
    friend class Linker;

    ComponentInstance(StoreState& state,
                      uint64_t serial,
                      uint32_t instance,
                      Component const& component) noexcept;

    /// The store's state, or null once the store is gone.
    [[nodiscard]] StoreState* live() const noexcept { return _alive.expired() ? nullptr : _state; }

    /// callDirect()'s refusals before anything runs: a store that is gone, a function of another store, a
    /// locked-down store; and its precondition (checked) that @p plan is @p function's, in this store.
    /// @return The runtime store to call in; or the refusal, its error built only where it is taken.
    [[nodiscard]] ISOLINE_HOT std::expected<runtime::ComponentStore*, ComponentCallFailure> directStore(
        ComponentFunction const& function, runtime::DirectPlan const& plan) const noexcept;

    /// Ends a direct call that failed past its refusals, and so locked the store down: unwinds the threads
    /// left blocked when it was the outermost entry (runtime::ComponentStore::unwindIfLockedDown()), and
    /// gives what the call fails with, the store's pending failure first.
    /// @param error The runtime's.
    /// @return The call's error.
    [[nodiscard]] ISOLINE_COLD ComponentCallError directFailure(runtime::CallError error) const noexcept;

    /// The value exported at @p path of the instance in @p state; none for no such export.
    [[nodiscard]] std::optional<runtime::SlotValue> exportAt(StoreState& state, std::string_view path) const;

    StoreState* _state;
    std::weak_ptr<void const> _alive; ///< The store's alive-token; expired once the store is gone.
    uint64_t _serial;
    uint32_t _instance;
    Component _component;
};

/// An import no definition of the linker satisfies.
struct UnsatisfiedImport
{
    std::string name; ///< The import's name.

    /// Two refusals are equal when they name one import.
    bool operator==(UnsatisfiedImport const&) const = default;
};

/// An import whose definition is not of its type.
struct ImportTypeMismatch
{
    std::string name;   ///< The import's name.
    std::string detail; ///< Why not, in wasm-tools' words: its contexts, then the mismatch.

    /// Two refusals are equal when their fields are.
    bool operator==(ImportTypeMismatch const&) const = default;
};

/// An import a linker satisfies with an instance of another store than the one instantiating.
struct ForeignInstance
{
    std::string name; ///< The import's name.

    /// Two refusals are equal when they name one import.
    bool operator==(ForeignInstance const&) const = default;
};

/// Why ComponentStore::instantiate() failed. A component of another engine, an unsatisfied import, a
/// mistyped one and a foreign instance are refused before anything runs; so are the runtime's
/// refusals before its first step (a locked-down store among them). Any later failure, a start
/// function's trap or host failure included, is the runtime's InstantiationFailure and locked the store
/// down.
using InstantiateComponentError = std::variant<isoline::api::EngineMismatch,
                                               UnsatisfiedImport,
                                               ImportTypeMismatch,
                                               ForeignInstance,
                                               runtime::InstantiationFailure>;

class PendingRecord;

/// The store-side state every handle of a ComponentStore reaches: the runtime store, at a fixed address
/// for the store's life however the ComponentStore moves.
struct StoreState final: runtime::IHostOwnSink
{
    /// @copydoc ComponentStore::ComponentStore
    StoreState(isoline::api::Engine const& engine,
               isoline::api::IMemoryAllocator& allocator,
               ComponentConfig const& config,
               isoline::api::IPollObserver* observer,
               std::shared_ptr<IStoreWaker> waker);

    StoreState(StoreState const&) = delete;
    StoreState& operator=(StoreState const&) = delete;
    StoreState(StoreState&&) = delete;
    StoreState& operator=(StoreState&&) = delete;
    /// Unwinds the threads still blocked in the store and releases the guests' records
    /// (runtime::ComponentStore::unwindIfLockedDown()), then destroys every own the host still holds once, by
    /// its host type's destructor (no guest destructor runs), and releases the table's charge. The
    /// alive-token expires first and the table is moved out before its loop, so a host function unwound or a
    /// destructor that calls back into the store meets a refusal (StoreDeleted).
    ~StoreState() override;

    /// The host holds @p owns again (hostOwns): it passed them to a call that failed before anyone took them,
    /// whether their lowering failed or the callee never started.
    void returned(std::span<canonical::ResourceValue const> owns) noexcept override;

    /// The embedder's state of the store (ComponentStore::embedderState()); null for none. Declared first, so
    /// that it is destroyed last: after the runtime store and every object an own of it held.
    std::unique_ptr<IEmbedderState> embedderState {};
    runtime::ComponentStore runtime;     ///< The runtime store.
    ComponentStore* owner = nullptr;     ///< The ComponentStore holding it: re-pointed when it moves.
    uint64_t serial = 0;                 ///< Unique in the process: what tells its handles apart.
    isoline::api::EngineIdentity engine; ///< The engine its components must be of.
    ComponentLimits limits;              ///< Its caps.
    /// Expires when the state is destroyed: what every handle checks before it reaches the store.
    std::shared_ptr<void const> alive = std::make_shared<char const>('\0');
    /// The owns the host holds, by (runtime type, rep), with how many of each (R12): what a lift to the
    /// host or hostResource(Own) adds, and a drop or a lowering to the guest takes.
    std::map<std::pair<uint32_t, uint64_t>, uint32_t> hostOwns {};
    uint64_t hostOwnCount = 0;      ///< The owns hostOwns counts together, at most limits.maxHostOwns.
    std::size_t chargedEntries = 0; ///< The entries of hostOwns charged to the live-bytes budget.
    /// The host resource types that stand for the store's guest resource types outside it
    /// (ComponentInstance::resource()), by runtime type: one identity each, made when first asked for.
    std::map<uint32_t, HostResourceType> guestResourceTypes {};
    /// A failure a host callee recorded for the call to return in place of the HostFailure it reported:
    /// ResourceExhausted when the owns lifted to it could not be held.
    std::optional<ComponentCallError> pendingFailure {};
    /// The calls the embedder started and still holds a PendingCall of, by id (ComponentStore::callAsync()):
    /// what each keeps (its arguments until taken, its results until taken) ends with the store, after its
    /// threads unwound and before the owns the host holds are destroyed.
    std::unordered_map<uint64_t, std::shared_ptr<PendingRecord>> pendingCalls {};
    /// The next hold of a handle on a stream or future end the host holds (P12 D11): each end carries its own
    /// (runtime::End::hostHold()), and the store's end table counts them with hostOwnCount against
    /// limits.maxHostOwns (runtime::EndTable::hostHeld()). Never reused, so a stale handle claims nothing.
    uint64_t nextHostEndHold = 1;
    uint64_t nextPendingCall = 1; ///< The next call's id: never reused, so a stale handle finds nothing.
};

/// How many owns of @p own's resource the host holds in @p state.
[[nodiscard]] uint32_t hostHoldsIn(StoreState const& state, ResourceValue const& own) noexcept;

/// The live-value bytes one entry of the host's owns table is charged: a (resource type, rep, count) node of
/// a std::map, rounded up to cover each standard library's node.
inline constexpr uint64_t HostOwnEntryBytes = 64;

/// A store of component instances (D2), the embedder's handle on a runtime::ComponentStore.
///
/// Move-only (R11): its instances and functions refer to its state, which stays where it is; moving the
/// store while a call of it runs is a precondition violation (checked). One thread at a time; its
/// interrupter may be raised from any.
class ComponentStore
{
  public:
    /// An empty, live store.
    /// @param engine The engine whose components it instantiates; outlives the store.
    /// @param allocator Allocates every linear memory; outlives the store.
    /// @param config Its caps (ComponentConfig::limits); the features are the components'. Precondition
    ///        (checked): checkStoreLimits() accepts the limits, which otherwise would refuse every thread the
    ///        store made. An embedder that takes its limits from a user asks checkStoreLimits() first, to
    ///        refuse the configuration with its text instead.
    ///        The store must be able to have the config's debugger (checked), which create() refuses instead.
    /// @param observer Observes every poll; none when null; outlives the store.
    /// @throws std::bad_alloc When the host has no memory for the empty store.
    ComponentStore(isoline::api::Engine const& engine,
                   isoline::api::IMemoryAllocator& allocator,
                   ComponentConfig const& config,
                   isoline::api::IPollObserver* observer = nullptr);

    /// An empty, live store holding @p embedderState, as the constructor above.
    /// @param embedderState What the embedder keeps per store (embedderState()); destroyed last, with the
    /// store.
    ComponentStore(isoline::api::Engine const& engine,
                   isoline::api::IMemoryAllocator& allocator,
                   ComponentConfig const& config,
                   std::unique_ptr<IEmbedderState> embedderState,
                   isoline::api::IPollObserver* observer = nullptr);

    /// An empty, live store with what the embedder gives it beside its configuration, as the constructors
    /// above.
    /// @param embedding Its embedder state, its waker (IStoreWaker) and its poll observer.
    ComponentStore(isoline::api::Engine const& engine,
                   isoline::api::IMemoryAllocator& allocator,
                   ComponentConfig const& config,
                   StoreEmbedding embedding);

    /// The constructor's store, once it is known that it can have the debugger @p config names: what an
    /// embedder that debugs a component calls, so that a refusal is a value.
    /// @param engine As the constructor's.
    /// @param allocator As the constructor's.
    /// @param config As the constructor's, its limits' precondition too.
    /// @param embedderState What the embedder keeps per store; null for nothing.
    /// @param observer As the constructor's.
    /// @return The store; or, of the debugger, DebugCodeMissing for an engine without debug code
    ///         (EngineConfig::debugCode), DebuggerWithObserver, or DebuggerInUse where another live store has
    ///         it. Two stores must not be made with one debugger at once: the later one would break the
    ///         constructor's precondition.
    /// @throws std::bad_alloc When the host has no memory for the empty store.
    [[nodiscard]] static std::expected<ComponentStore, isoline::api::StoreError> create(
        isoline::api::Engine const& engine,
        isoline::api::IMemoryAllocator& allocator,
        ComponentConfig const& config,
        std::unique_ptr<IEmbedderState> embedderState = nullptr,
        isoline::api::IPollObserver* observer = nullptr);

    ComponentStore(ComponentStore const&) = delete;
    ComponentStore& operator=(ComponentStore const&) = delete;
    /// Takes @p other's state; @p other is left empty, for destruction or assignment only. Precondition
    /// (checked): no call of it runs.
    ComponentStore(ComponentStore&& other) noexcept;
    /// As the move constructor; this store's own state is destroyed first, while the store names none.
    /// Precondition (checked): no call of either runs.
    ComponentStore& operator=(ComponentStore&& other) noexcept;
    /// Destroys the state after the store stops naming it: a host destructor that runs in the teardown
    /// and calls the store, or an instance or function of it, is refused (StoreDeleted; a Reentrant
    /// instantiation failure; a StoreDeleted trap from hostResource()).
    ~ComponentStore();

    /// The store's interrupter: interrupt() it from any thread to stop the call running in the store,
    /// which then fails Interrupted and locks the store down.
    [[nodiscard]] std::shared_ptr<isoline::api::Interrupter> const& interrupter() const noexcept;

    /// How much of @p limit the store's core store holds now, as isoline::api::Store::used() says it: the
    /// core instances of all its component instances together, and for Limit::InstanceBytes what the
    /// component instances themselves keep as well.
    /// @param limit The limit.
    /// @return What it holds of it, in the unit its LimitTable row names; 0 for a store that is gone.
    [[nodiscard]] uint64_t used(isoline::api::Limit limit) const noexcept;

    /// The component values the host holds for the store, counted against ComponentLimits::maxLiveValueBytes.
    /// Once the store is gone, its live() is what is left: the arguments of host calls that still run.
    /// @return The budget; empty for a store that is gone.
    [[nodiscard]] std::weak_ptr<canonical::LiveBytesBudget const> liveValues() const noexcept;

    /// Instantiates @p component with the definitions of @p linker. Before anything runs it refuses a
    /// component of another engine, an import the linker does not satisfy, one it satisfies with a
    /// definition not of the import's type, and an instance of another store; then the runtime
    /// instantiates (runtime::ComponentStore::instantiate()), refusing a call re-entering the store and a
    /// locked-down store before its first step. Nothing is thrown: the host running out of memory is the
    /// runtime's HostMemoryExhausted.
    /// @param component The component.
    /// @param linker The definitions; the store keeps what it binds of them.
    /// @return The instance; or why not.
    [[nodiscard]] std::expected<ComponentInstance, InstantiateComponentError> instantiate(
        Component const& component, Linker const& linker) noexcept;

    /// Drops an own the host holds (R12): a host type's destructor runs, once for this drop; a guest
    /// type's destructor runs through the canonical ABI, as `resource.drop` would run it. The store
    /// tracks the owns the host holds, so each is dropped or passed on once. Refused, nothing run: a
    /// moved-from store (StoreDeleted), a drop while the store instantiates (Instantiating), a borrow, a
    /// resource type the store does not have, an own the host does not hold (ArgumentMismatch), and a
    /// guest drop in a locked-down store (LockedDown).
    /// @param value The own.
    /// @return Nothing; or the refusal; or the guest destructor's Trap, Interrupted or HostFailure, which
    ///         lock the store down.
    [[nodiscard]] std::expected<void, ComponentCallError> drop(ResourceValue value) noexcept;

    /// A handle value of a host resource, for the embedder to pass to a guest: an own the guest's table
    /// takes when it is lowered, or a borrow lent for one call.
    /// @param type The resource's type, one the store's instantiations imported.
    /// @param rep The host's representation of the resource.
    /// @param ownership Own, which the host then holds (drop() or a call takes it), or Borrow.
    /// @return The handle value; or WrongResource when no instantiation of the store imported @p type.
    /// @throws std::bad_alloc When the trap's message or the held own cannot be stored.
    [[nodiscard]] std::expected<ResourceValue, canonical::Trap> hostResource(HostResourceType const& type,
                                                                             uint32_t rep,
                                                                             canonical::Ownership ownership);

    /// The embedder's state of the store, given at construction.
    /// @return It; null for none, or for a moved-from store.
    [[nodiscard]] IEmbedderState* embedderState() noexcept
    {
        return _state == nullptr ? nullptr : _state->embedderState.get();
    }

    /// Keeps @p object as a resource of the object-backed @p type (P14a D6) and gives the host an own of it,
    /// which it hands to the guest (a host function's result) or drops; the object is destroyed when its last
    /// own drops.
    /// @param type An object-backed type (checked: HostResourceType::objectBacked()), one the store's
    ///             instantiations imported.
    /// @param object The object (checked: not null).
    /// @return The own; or WrongResource when no instantiation imported @p type, ResourceExhausted past
    ///         ComponentLimits::maxHostOwns: the object is destroyed.
    /// @throws std::bad_alloc When the object or the own cannot be stored: the object is destroyed.
    [[nodiscard]] std::expected<ResourceValue, canonical::Trap> newObject(
        HostResourceType const& type, std::unique_ptr<IHostObject> object);

    /// The object a resource of the object-backed @p type stands for in this store: what a borrow, or an own
    /// the host holds, names by its representation.
    /// @return It; or null when @p type is not object-backed, the representation names no live object of this
    ///         store (another store's, a dropped one's), or the store is gone.
    [[nodiscard]] IHostObject* object(HostResourceType const& type, uint32_t rep) noexcept;

    /// Takes the object of an own the host holds out of the store (P14a D6): an own parameter moved to the
    /// host
    /// (`consume-body(this)`). The store holds the own no more and destroys nothing; the host owns the
    /// object.
    /// @param type An object-backed type (checked).
    /// @param rep The own's representation.
    /// @return The object; or StoreDeleted, or WrongResource when the store has no such type, or
    ///         UnknownHandle when the host holds no own of it: nothing changed.
    [[nodiscard]] std::expected<std::unique_ptr<IHostObject>, canonical::Trap> release(
        HostResourceType const& type, uint32_t rep);

    /// How many owns of @p own's resource (its type and rep) the host holds: what a drop or a call may
    /// still take.
    /// @return The count; 0 for a moved-from store.
    [[nodiscard]] uint32_t hostHolds(ResourceValue const& own) const noexcept;

    /// The threads of the guests, for the client of the store's debugger to list, on the store's thread, or
    /// on another while that one waits: at a stop, or between two turns of the store's loop. At a stop the
    /// one that is GuestThreadState::Running stopped, and is what debug::PausedGuest shows; between turns
    /// none is. A function lifted with a callback is one thread through all its calls. HostStackThread comes
    /// first, where the host called guest code that needs no thread of its own; the others follow in the
    /// order they were made.
    /// @return They; none where no call is in progress, or for a moved-from store.
    /// @throws std::bad_alloc When the list cannot be stored.
    [[nodiscard]] std::vector<GuestThread> threads() const;

    /// Why the component trapped, for the client of the store's debugger at a stop for
    /// debug::StopReason::Trap, on the store's thread or on another while that one waits: a trap of the
    /// component model reaches the core code as TrapCode::HostTrap, which is all debug::PausedGuest::trap()
    /// can say.
    /// @return The trap's message; empty where the core code itself trapped, whose trap says why, at a stop
    ///         for another reason, and outside of a stop.
    /// @throws std::bad_alloc When the message cannot be stored.
    [[nodiscard]] std::string trapMessage() const;

    /// Whether a trap locked the store down (D6): no guest code of it runs again.
    [[nodiscard]] bool isLockedDown() const noexcept;

    /// Whether a call of the store runs, on the host's stack or on a fiber of one of its threads, or an
    /// instantiation does, or their lockdown's release (a host destructor it runs): when moving or destroying
    /// it is a precondition violation, which a C wrapper refuses as an error value instead.
    [[nodiscard]] bool isBusy() const noexcept;

    /// Starts a call of @p function and returns before it resolves (P12 D12, definitions.py's Store.invoke):
    /// the store's loop (tick(), runUntil(), or a waiting call's) runs it on. It refuses what
    /// ComponentInstance::call() refuses, with nothing changed, and keeps a copy of @p args, which it lends
    /// (charged to maxLiveValueBytes; NoRoomForArguments, nothing changed, when the budget has no room for
    /// it); the owns among them pass to the callee as call()'s do. The callee runs as far as it can at once:
    /// a synchronous one to its end (definitions.py's sync-callee loop), an asynchronous one until it blocks.
    /// Allowed from inside a host function, as the reference allows it: the outer loop runs the call once the
    /// host function returned.
    /// @param function A function of this store.
    /// @param args One root per parameter, built in the function's arena (ComponentInstance::argumentsFor()).
    /// @return The call; or its refusal; or the failure of what ran at once, which locks the store down.
    [[nodiscard]] std::expected<PendingCall, ComponentCallError> callAsync(
        ComponentFunction const& function, canonical::Values const& args) noexcept;

    /// One turn of the store's loop (definitions.py's Store.tick): runs the host's completions and deferred
    /// work posted so far, then resumes one ready thread. It never waits. Only the outermost caller runs the
    /// loop: from inside the store (a host function, a completion's work) it is refused (LoopReentered), as
    /// the reference ticks only at nesting depth 0. Contour's model, one store per extension driven from its
    /// own event loop, calls it whenever the extension's completions may have arrived.
    /// @return Ran when it resumed a thread; AwaitingHost when none is ready and a host call or deferred work
    ///         is outstanding, or a guest's atomic wait is suspended on a fiber (WaitPolicy::Suspend), which
    ///         a notify from another thread, an interrupt or its timeout ends; Idle when nothing can change;
    ///         or LockedDown, LoopReentered, StoreDeleted; or a thread's or a completion's failure, which
    ///         locks the store down.
    ///
    /// An embedder that drives the store with tick() alone gets no wake-up for a suspended atomic wait:
    /// while tick() returns AwaitingHost with a guest's wait suspended, a notify from another OS thread wakes
    /// only a loop parked in runUntil() (or a waiting call's loop); otherwise it is seen by the next tick(),
    /// which resumes the woken thread. Such an embedder ticks again when its own event loop next turns, or
    /// waits in runUntil().
    [[nodiscard]] std::expected<TickResult, ComponentCallError> tick() noexcept;

    /// Runs the store's loop until @p call resolved, waiting for the host's completions while no thread is
    /// ready (through the waiter of the store's wait environment, which its interrupter ends). With nothing
    /// ready and nothing outstanding it returns Idle, the call still running, and does not trap (as
    /// Wasmtime's run_concurrent returns pending): ComponentInstance::call() traps `deadlock detected` there
    /// instead. Refused from inside the store, as tick() is.
    /// @param call A call of this store.
    /// @return Done once it resolved (returned or cancelled), at once if it had; Idle; or LockedDown when the
    ///         store locked down before it resolved, ForeignFunction for a call of another store or of none,
    ///         LoopReentered, StoreDeleted; or Interrupted, or a thread's or a completion's failure, which
    ///         lock the store down.
    [[nodiscard]] std::expected<RunOutcome, ComponentCallError> runUntil(PendingCall const& call) noexcept;

    /// runUntil(), for at most @p timeout (the P17b amendment's deadline): the deadline is taken on the
    /// clock of the store's wait environment once, as it begins, and its waits for the host end no later.
    /// What is posted or ready runs first, so a timeout of none (or a negative one) runs what it can without
    /// waiting. An embedder's event loop calls it with the time it may give the store.
    /// @param call A call of this store.
    /// @param timeout The longest it waits for the host, in all.
    /// @return As runUntil(); or TimedOut once the deadline passed while it awaited the host, the call still
    ///         running and the store live. A timeout is no error.
    [[nodiscard]] std::expected<RunOutcome, ComponentCallError> runUntil(
        PendingCall const& call, std::chrono::nanoseconds timeout) noexcept;

    /// How many calls the store keeps a record of: the started ones whose PendingCall the embedder still
    /// holds, and the dropped ones whose guest task has not resolved yet. A record ends with its call's
    /// resolution once nobody holds the handle, so a store whose calls all resolved and were let go of holds
    /// none.
    /// @return The count; 0 once the store is gone.
    [[nodiscard]] std::size_t pendingCallCount() const noexcept;

    /// The runtime store, for what the api does not cover.
    /// @return It (checked: the store is not gone).
    [[nodiscard]] runtime::ComponentStore& runtime() noexcept
    {
        Require(_state != nullptr);
        return _state->runtime;
    }

  private:
    friend class ComponentInstance;
    friend class HostComponentContext;
    friend class HostEndAccess;
    friend class Linker;

    /// runUntil() until @p deadline, on the clock of the store's wait environment.
    [[nodiscard]] std::expected<RunOutcome, ComponentCallError> runUntil(
        PendingCall const& call, isoline::runtime::MonotonicTime deadline) noexcept;

    /// The runtime's view of a host function of a linker, bound to @p state: it calls @p function with a
    /// HostComponentContext of the store, its arguments lifted within @p maxCallBytes when it has one.
    [[nodiscard]] static std::shared_ptr<runtime::IHostCallee> hostCallee(
        StoreState& state,
        std::shared_ptr<IHostComponentFunction> function,
        std::optional<uint64_t> maxCallBytes);

    /// hostCallee() for an asynchronous host function.
    [[nodiscard]] static std::shared_ptr<runtime::IAsyncHostCallee> asyncHostCallee(
        StoreState& state,
        std::shared_ptr<IAsyncHostComponentFunction> function,
        std::optional<uint64_t> maxCallBytes);

    std::unique_ptr<StoreState> _state;
};

} // namespace isoline::component::api
