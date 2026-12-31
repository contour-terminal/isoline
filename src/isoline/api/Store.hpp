// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/api/Aggregates.hpp>
#include <isoline/api/CallError.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/EngineIdentity.hpp>
#include <isoline/api/Extern.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Roots.hpp>
#include <isoline/api/SharedMemory.hpp>
#include <isoline/api/StackId.hpp>
#include <isoline/api/Types.hpp>

namespace isoline::debug
{
class Debugger;
class PausedGuest;
} // namespace isoline::debug

namespace isoline::debug::detail
{
class StackReader;
} // namespace isoline::debug::detail

namespace isoline::fiber
{
class Fiber;
class FiberStack;
enum class FiberState : uint8_t;
enum class ResumeSignal : uint8_t;
} // namespace isoline::fiber

namespace isoline::execution
{
class TypedLane;
struct TypedTarget;
} // namespace isoline::execution

namespace isoline::runtime
{
class IDebugHook;
struct InvocationResult;
} // namespace isoline::runtime

namespace isoline::api
{

class Instance;
struct TypedCallError;
template <typename Signature>
class TypedCall;

namespace testing
{
    struct RuntimeAccess;
} // namespace testing

/// The component runtime's access to what only it may make (BoundInvocationKey): declared here, defined by
/// the component layer (component/runtime/Calls.hpp), so that this layer names nothing above it.
struct ComponentRuntimeAccess;

/// The current size of a linear memory (Store::memorySize(), Instance::memorySize()).
struct MemorySize
{
    uint64_t pages = 0; ///< In pages of the memory's own page size.
    uint64_t bytes = 0; ///< In bytes: pages times the page size.

    /// Equal when both sizes are.
    bool operator==(MemorySize const&) const = default;
};

/// A module loaded by an engine of another identity than the store's (Module::engine()): its code was
/// decoded and validated for another engine, mode or feature set.
struct EngineMismatch
{
    /// All such refusals are equal.
    bool operator==(EngineMismatch const&) const = default;
};

/// An import bound to an entity of another store, by an Imports definition (Store::instantiate()) or a
/// positional extern (Store::instantiateByPosition()): entities do not cross stores.
struct ForeignImport
{
    uint32_t index = 0; ///< The import's index in the module's import section.

    /// Equal when they name the same import.
    bool operator==(ForeignImport const&) const = default;
};

/// Positional externs (Store::instantiateByPosition()) not one per import of the module: nothing was linked.
struct ImportCountMismatch
{
    uint32_t expected = 0; ///< The module's imports.
    uint32_t given = 0;    ///< The externs given.

    /// Equal when both counts are.
    bool operator==(ImportCountMismatch const&) const = default;
};

/// A module compiled without the observer-only poll sites (EngineConfig::observerPolls Omitted) that has
/// one, a threads instruction but a wait, instantiated in a store with a poll observer
/// (StoreOptions::observer): the observer would never see those polls (P21 D10). Nothing was linked. An
/// engine with ObserverPolls::Emitted compiles code that store runs; a module with no such site runs either
/// way.
struct ObserverPollsMissing
{
    /// All such refusals are equal.
    bool operator==(ObserverPollsMissing const&) const = default;
};

/// Why Store::instantiate() or instantiateByPosition() failed: the module is of another engine;
/// positional externs are not one per import; an import is bound to another store's entity; an import
/// did not link (no definition, or one of another kind or type); the instance would exceed one of the
/// store's limits; a memory or table could not be allocated; the host ran out of memory before anything
/// was added to the store; initializing it (a segment, the start function) failed as a call does; or, in
/// Deterministic mode, the engine's native stack grant covers only scalar code and the module's involves a
/// v128 (NativeGrantBelowRequired, before anything was added).
using InstantiateError = std::variant<EngineMismatch,
                                      ImportCountMismatch,
                                      ForeignImport,
                                      LinkError,
                                      LimitExceeded,
                                      AllocationFailure,
                                      HostMemoryExhausted,
                                      CallError,
                                      ObserverPollsMissing,
                                      NativeGrantBelowRequired>;

/// What is wrong with a type the host gave the store to define an entity of (InvalidType).
enum class InvalidTypeReason : uint8_t
{
    ConcreteTypeIndex,   ///< It names a concrete type index, which only a module's own types may name.
    PageSize,            ///< A memory's page size is not one custom-page-sizes admits (1 byte, 64 KiB).
    BottomHeap,          ///< It names the bot heap: the validator's own type, which no module may declare.
    NonReferenceElement, ///< A table's element type is not a reference type.
    Shared, ///< A memory is shared: SharedMemory::create() makes one, as a store holds no span of it.
    /// Retired, no longer given: it named a heap of GC's any hierarchy, which the C type constructors refused
    /// until GC values crossed the C API (P17a Task 14). Kept, so that the C API's detail numbers stay.
    GarbageCollectionHeap,
    /// It is a struct or an array type, and the store's engine runs no GC (engines::runsObjects()): the
    /// compiled engine's before P20b, whose frames rooted no object; no engine's since, every row running GC.
    ObjectsUnrooted,
};

/// The last InvalidTypeReason enumerator; it must name whichever enumerator is listed last above. The C API's
/// error rows (c/detail/ErrorRows.hpp) hold one row per enumerator up to it.
inline constexpr auto LastInvalidTypeReason = InvalidTypeReason::ObjectsUnrooted;

/// A type no entity the host defines may have (Store::define(), defineMemory(), defineTable(),
/// defineGlobal()): nothing was added to the store.
struct InvalidType
{
    InvalidTypeReason reason; ///< What is wrong with it.

    /// Equal when both name the same reason.
    bool operator==(InvalidType const&) const = default;
};

/// Why the store could not add an entity outside any instantiation (Store::define(), defineMemory(),
/// defineTable(), defineGlobal()): it would exceed one of the store's limits; the host ran out of memory
/// before anything was added to the store; a memory or table could not be allocated (its size past its
/// type's reach, or the allocator's refusal); its initial value is not of its type; or its type is one
/// the host may not define.
using DefineError =
    std::variant<LimitExceeded, HostMemoryExhausted, AllocationFailure, ValueMismatch, InvalidType>;

/// Why Store::function(Ref const&) could not name the function a reference refers to.
enum class FunctionRefError : uint8_t
{
    Null,           ///< The reference is null.
    NotFunction,    ///< It refers to something else: a host object (externref) or an exception (exnref).
    UnknownAddress, ///< The store holds no function at its address (another store's reference, say).
};

/// The last FunctionRefError enumerator; it must name whichever enumerator is listed last above. The C API's
/// error rows (c/detail/ErrorRows.hpp) hold one row per enumerator up to it.
inline constexpr auto LastFunctionRefError = FunctionRefError::UnknownAddress;

/// Why the store could not read or write a global (Store::globalValue(), Store::setGlobal()).
enum class GlobalAccessError : uint8_t
{
    ForeignHandle, ///< The global is another store's (or a store's that is gone).
    Immutable,     ///< Only a mutable global is set: the global is const.
    ValueMismatch, ///< The value is not of the global's type, or a handle in it does not resolve (D9).
    /// The value read is a GC object, whose handle would exceed StoreLimits::maxHostRoots (D9).
    HostRootLimit,
};

/// The last GlobalAccessError enumerator; it must name whichever enumerator is listed last above. The C API's
/// error rows (c/detail/ErrorRows.hpp) hold one row per enumerator up to it.
inline constexpr auto LastGlobalAccessError = GlobalAccessError::HostRootLimit;

/// Why the store could not read or write a table (Store::tableSize(), Store::tableGet(),
/// Store::tableSet()).
enum class TableAccessError : uint8_t
{
    ForeignHandle, ///< The table is another store's (or a store's that is gone).
    OutOfBounds,   ///< The index is not below the table's current size.
    ValueMismatch, ///< The reference is not of the table's element type, or its handle does not resolve (D9).
    /// The element read is a GC object, whose handle would exceed StoreLimits::maxHostRoots (D9).
    HostRootLimit,
};

/// The last TableAccessError enumerator; it must name whichever enumerator is listed last above. The C API's
/// error rows (c/detail/ErrorRows.hpp) hold one row per enumerator up to it.
inline constexpr auto LastTableAccessError = TableAccessError::HostRootLimit;

/// Why Instance::exportAt() could not name an export.
enum class ExportAccessError : uint8_t
{
    OutOfRange,   ///< The index is not below the number of the instance's exports.
    StoreDeleted, ///< The instance's store is gone.
};

/// The last ExportAccessError enumerator; it must name whichever enumerator is listed last above. The C API's
/// error rows (c/detail/ErrorRows.hpp) hold one row per enumerator up to it.
inline constexpr auto LastExportAccessError = ExportAccessError::StoreDeleted;

/// Why Store::create() refused a store.
enum class StoreError : uint8_t
{
    /// The store's limits need more native stack than it can have: more nested invocations than the
    /// creating thread's stack holds (EngineRow's per-nesting bytes, runtime::nestedInvocationBytes(), ×
    /// StoreLimits::maxNestedInvocations), or, for the compiled engine in Deterministic mode, a grant
    /// (EngineConfig::nativeStackBytes) below execution::requiredNativeStack() of the store's limits, or more
    /// grant than the thread has left.
    NativeStackTooSmall,
    /// The compiled engine cannot run on the creating thread: the system does not report its stack bounds
    /// (EngineConfig::stackBounds), so no native stack limit could be set.
    StackBoundsUnavailable,
    /// The compiled engine has no backend for this host (compiler::machine::targetRows()).
    NoBackendForHost,
    /// The host refused the address space of the store's dispatch rows (runtime::DispatchRowTable), which a
    /// store of the compiled engine reserves for StoreLimits::maxFunctionInstances functions at its creation.
    HostMemory,
    /// The store has a debugger (StoreOptions::debugger), but its engine makes no debug code
    /// (EngineConfig::debugCode), which alone can stop.
    DebugCodeMissing,
    /// The store has a debugger and a poll observer (StoreOptions::observer): it may have one of them.
    DebuggerWithObserver,
    /// The debugger is attached to another store that lives.
    DebuggerInUse,
};

/// The last StoreError enumerator; it must name whichever enumerator is listed last above. The C API's error
/// rows (c/detail/ErrorRows.hpp) hold one row per enumerator up to it.
inline constexpr auto LastStoreError = StoreError::DebuggerInUse;

/// How Store::create() takes a store's maxNestedInvocations against the creating thread's stack.
enum class StackFit : uint8_t
{
    /// As given: create() refuses limits whose nestings the thread's stack cannot hold (NativeStackTooSmall).
    AsGiven,
    /// Fitted to the creating thread: create() lowers maxNestedInvocations to the most nestings the thread's
    /// stack holds once StoreOptions::reservedStackBytes are set aside, and refuses only a thread that holds
    /// none. Where the thread's bounds are unknown it behaves exactly as AsGiven.
    FitToThisThread,
};

/// The stack StackFit::FitToThisThread sets aside by default for what the nestings' measurement
/// (runtime::nestedInvocationBytes()) does not count: the embedder's frames between Store::create() and its
/// calls into the store (an event loop, a UI toolkit's dispatch, a scripting layer: a few KiB each, tens of
/// KiB together), and the deepest host function's own frame on top of the last nesting (a formatting buffer,
/// a path, a small decoder: a few KiB to tens of KiB). 64 KiB covers both with room to spare, and costs about
/// five nestings of a debug or MSVC build's interpreters (13 KB each), of the 80 or so a 1 MiB thread holds.
inline constexpr auto DefaultReservedStackBytes = std::size_t { 64 } << 10U;

/// How a call that a debugger's client made at a stop ended, as its store saw it.
enum class DebuggerCallOutcome : uint8_t
{
    Returned, ///< It returned.
    Failed,   ///< It did not, for whatever reason.
};

/// How a call that a debugger's client made at a stop ended, as the layer above the store saw it.
enum class DebuggerCallEnd : uint8_t
{
    Ended,       ///< However the core call says.
    WaitRefused, ///< It would have waited, which no call may at a stop, and ended there.
};

/// What a layer above a store does around a stop of its guest, so that what the debugger's client calls
/// there leaves nothing of its own behind: the component runtime's, for its core store. Each is called on
/// the thread that runs the guest.
class IDebuggerStops
{
  public:
    virtual ~IDebuggerStops() = default;

    /// The guest is stopped, and the client is asked next. Stops do not nest.
    /// @param hostStack The stack of the thread that uses the store, where guest code is in progress on it:
    ///        it stopped, or is below host code that runs the guest that did. A component store's guests run
    ///        on stacks of their own as a rule.
    virtual void stopBegan(std::optional<StackId> hostStack) noexcept = 0;

    /// The client calls the guest by debug::PausedGuest::call(). A call within that call is a part of it, and
    /// is not told.
    virtual void callBegins() noexcept = 0;

    /// Such a call ended.
    /// @param outcome How, by the store.
    /// @return How, by the layer.
    [[nodiscard]] virtual DebuggerCallEnd callEnded(DebuggerCallOutcome outcome) noexcept = 0;

    /// The client answered, and the guest goes on or ends.
    virtual void stopEnded() noexcept = 0;
};

/// What one store changes about the engine it is made for, fixed at its construction: its limits, how they
/// fit the creating thread's stack, who observes its polls, and who debugs its guests.
///
/// None of it is part of EngineIdentity, so a store of any options instantiates every module its
/// engine loads, and a module of an engine of other limits but the same identity.
struct StoreOptions
{
    /// The limits the store keeps to in place of its engine's (EngineConfig::store); none keeps the
    /// engine's. They replace the engine's whole, so a store that changes one limit copies
    /// engine.config().store and sets that field.
    ///
    /// They bind this store alone, and may raise a limit above the engine's as well as lower it. Every
    /// value of every field is a limit a store keeps to, the engine's limits being no bound on them, and
    /// no limit is checked against the host's capacity: a limit set past what the host can hold turns
    /// the guest's trap at the limit into the process's termination (std::bad_alloc midway through a
    /// call, or a stack overflow).
    ///
    /// maxNestedInvocations bounds recursion on the calling thread's stack, in every engine, the
    /// interpreters included: each Wasm → host → Wasm nesting takes host stack. Its value must fit that
    /// thread's stack (StoreLimits::maxNestedInvocations has the measurements), which Store::create()
    /// checks for every engine against the creating thread, and the compiled engine's grant against the
    /// store's own call limits (execution::requiredNativeStack()); the constructor checks only what the
    /// store's executor cannot be made without.
    std::optional<StoreLimits> limits;

    /// How Store::create() takes the limits' maxNestedInvocations against the creating thread's stack: as
    /// given, refused where they do not fit, or fitted to the thread. Fitting is how an embedder runs on a
    /// thread whose stack it does not choose: Windows gives a main thread 1 MiB, which the default 100
    /// nestings of a debug or MSVC build's interpreters (13 KB each) do not fit. Unlike a larger stack
    /// linked into the executable (/STACK), which only its main thread gets and only an embedder that links
    /// the executable can ask for, it serves every thread and every embedder; fewer nestings only mean a
    /// deeper Wasm → host → Wasm recursion traps sooner (CallStackExhausted). Only the nestings are lowered:
    /// a Deterministic compiled store's grant (EngineConfig::nativeStackBytes) is the embedder's to choose,
    /// is no nesting's, and is checked against the thread's whole stack, the reserve not set aside for it,
    /// as with AsGiven. The store's constructor checks
    /// nothing against the stack, so it requires AsGiven.
    StackFit stackFit = StackFit::AsGiven;

    /// The stack StackFit::FitToThisThread sets aside, below Store::create()'s frame, for the frames no
    /// nesting's measurement counts: the embedder's own between create() and its calls into the store,
    /// however deep, and the deepest host function's frame. An interpreter has no runtime stack guard, so
    /// a frame the reserve does not cover overflows the thread's stack: a crash, not CallStackExhausted.
    /// Ignored with StackFit::AsGiven.
    std::size_t reservedStackBytes = DefaultReservedStackBytes;

    /// Observes every poll of the store's executions; none when null. Must outlive the store.
    IPollObserver* observer = nullptr;

    /// Debugs the store's guests; none when null. Attached to the store from its creation to its end, and to
    /// no other store meanwhile. It needs an engine of debug code (EngineConfig::debugCode) and goes with no
    /// observer. Must outlive the store.
    debug::Debugger* debugger = nullptr;

    /// Told of the debugger's stops: the component runtime's, for a component store's core store; none when
    /// null, as for every other store. Must outlive the store.
    IDebuggerStops* debuggerStops = nullptr;

    /// What a guest's memory.atomic.wait32 or wait64 does when it would park (D8): Block parks the thread,
    /// the default of a store such as this one, which runs on the thread that calls it; Trap traps
    /// WaitNotAllowed instead, for a thread that must never park; Suspend suspends the guest's fiber, so the
    /// thread runs other fibers meanwhile: a component store's core store's (component::api::ComponentStore),
    /// whose fibers its scheduler runs.
    ///
    /// Requires (checked): Suspend comes with a waitEnvironment whose waiter parks a fiber
    /// (runtime::ParkTarget::Fiber), and such an environment with Suspend. A store of these options alone has
    /// no fiber to suspend, so it cannot ask for Suspend; the component runtime makes the environment. Asking
    /// a plain Store for Suspend without such an environment is a contract violation, which aborts the
    /// process (as every checked precondition does) rather than returning an error.
    WaitPolicy waitPolicy = WaitPolicy::Block;

    /// What the store's waits park through and measure their deadlines on (D7): the store's own when null,
    /// which, where its engine's features include Threads, parks on the futex row where the host has it, so
    /// that an interrupt ends a parked wait at once (SystemWaitEnvironment::futexForOneStore()), and
    /// elsewhere in slices of its engine's EngineConfig::waitInterruptSlice; or one an embedder stands in,
    /// such as one parking on a wake seam (SystemWaitEnvironment::create()), or a test's virtual clock. Its
    /// interrupt wake, if any, is the store's Interrupter's. Must outlive the store. One that parks on a wake
    /// seam serves one store, or stores that never park at once: a second thread parking on it while one is
    /// parked is a contract violation (runtime::ParkWakeWaiter::park()).
    IWaitEnvironment* waitEnvironment = nullptr;
};

/// Host work done since the last poll (Store::poll()): the bytes a component call's copy or transcode
/// moved, which the embedder polls at least every BulkPollBytes of.
struct BulkGranule
{
    uint64_t bytes = 0; ///< The bytes of work done since the last poll.
};

/// One invocation held open across several calls of a store (Store::openInvocation()), for as long as
/// it lives: realloc, the callee and post-return of one component call, which share one GrowthRecord,
/// and, opened outside every call, one step budget (StoreLimits::maxSteps), and are one outermost
/// invocation for StoreLimits::maxNestedInvocations. Each call made directly in it counts that one
/// invocation while it runs, the scope none of its own; each hop a host function makes back into the
/// guest counts one more.
///
/// Opened from a host function while a call runs, it holds a record of its own for the calls the host
/// function makes in it (the hops), whose refusals it reports, while the step budget stays the call's
/// that reached the host; the outer call's refusals stay in the outer record. One opened while another
/// is open at the same depth joins it: it changes and counts nothing, and reports that scope's record.
/// An instantiation made in a scope shares its step budget, its start function included, but keeps its
/// refused grows in a record of its own (Store::instantiate()).
///
/// Move-only; closing it (its destruction) ends the invocation, and no call made in it may still be
/// running then (checked). It belongs to its store's one-thread unit (see Store), and may outlive the
/// store: closing it once the store is gone does nothing.
class InvocationScope
{
  public:
    InvocationScope(InvocationScope&&) noexcept = default;
    InvocationScope(InvocationScope const&) = delete;
    InvocationScope& operator=(InvocationScope const&) = delete;
    InvocationScope& operator=(InvocationScope&&) = delete;

    /// Ends the invocation, unless the store is gone, which let go of it already.
    ~InvocationScope()
    {
        if (_alive.expired())
            _held.abandon();
    }

    /// The first refused memory.grow and table.grow of the invocation, every call made directly in it
    /// included; for a scope that joined another invocation, that invocation's.
    /// @return The record so far.
    /// Precondition (checked): the store is alive.
    [[nodiscard]] GrowthRecord const& refusedGrowth() const noexcept;

  private:
    friend class Store;

    InvocationScope(runtime::Store& store, std::weak_ptr<void> alive) noexcept:
        _alive { std::move(alive) }, _held { store }
    {
    }

    std::weak_ptr<void> _alive; ///< The store's alive-token: expired once the store is gone.
    runtime::SharedInvocationScope _held;
};

/// Where a memory's bytes are read from (Store::memoryBytes()): a view of the whole memory, as memoryView()
/// gives it, with no look-up. It keeps its store's alive-token, as every handle of the store does: once the
/// store is gone, view() answers StoreDeleted and touches nothing of it. A view it gave is valid only until
/// the next call into the store or grow of the memory, as memoryView()'s.
class MemoryBytes
{
  public:
    /// The whole memory, empty for an empty one, while its store lives.
    /// @return Its bytes now; StoreDeleted once the store is gone.
    [[nodiscard]] std::expected<std::span<std::byte>, MemoryAccessError> view() const noexcept
    {
        if (_alive.expired())
            return std::unexpected { MemoryAccessError::StoreDeleted };
        return _memory->bytes();
    }

  private:
    friend class Store;

    MemoryBytes(runtime::MemoryInstance& memory, std::weak_ptr<void> alive) noexcept:
        _memory { &memory }, _alive { std::move(alive) }
    {
    }

    runtime::MemoryInstance* _memory; ///< Never null; dereferenced only while _alive has not expired.
    std::weak_ptr<void> _alive;       ///< The store's alive-token: expired once the store is gone.
};

/// The key to Store::openBoundInvocation(), a passkey: only a caller the store is known to outlive makes one,
/// the component runtime's direct call (ComponentInstance::callDirect() refuses a store that is gone before
/// it opens its scope), through ComponentRuntimeAccess, whose factory is private to runtime::DirectCall (and
/// the tests' RuntimeAccess), so that no embedder holds a BoundInvocationScope past its store.
class BoundInvocationKey
{
  private:
    friend struct ComponentRuntimeAccess;
    friend struct testing::RuntimeAccess;

    BoundInvocationKey() noexcept = default;
};

/// The key to Store::bindForwarder(), a passkey: only the component runtime makes one, through
/// ComponentRuntimeAccess, as it alone proves of a forwarder's table that no code can change it any more
/// (component/runtime/Forwarding.hpp), which binding an import past its forwarder relies on.
class ForwarderKey
{
  private:
    friend struct ComponentRuntimeAccess;
    friend struct testing::RuntimeAccess;

    ForwarderKey() noexcept = default;
};

/// The key to what the component runtime's scheduler and event loops alone do to a store (P12 D6, D12), a
/// passkey made through ComponentRuntimeAccess: run a fiber on its own execution context
/// (Store::resumeFiber()), wait as the store waits (waitEnvironment()), and count the host code a loop runs
/// (enterHostWork()).
class ExecutionContextKey
{
  private:
    friend struct ComponentRuntimeAccess;
    friend struct testing::RuntimeAccess;

    ExecutionContextKey() noexcept = default;
};

/// The key to Store::chargeInstanceBytes(), a passkey made through ComponentRuntimeAccess: the component
/// runtime alone keeps records of its own for a store's life.
class InstanceBytesKey
{
  private:
    friend struct ComponentRuntimeAccess;
    friend struct testing::RuntimeAccess;

    InstanceBytesKey() noexcept = default;
};

/// The key to the Store constructor whose collector is another than its engine's, a passkey made through
/// ComponentRuntimeAccess: a component store's core store under the collector its tests chose (the stress
/// collector the fiber-root tests run under), so that an embedder chooses a collector by its engine alone
/// (EngineConfig::collector).
class CollectorKey
{
  private:
    friend struct ComponentRuntimeAccess;
    friend struct testing::RuntimeAccess;

    CollectorKey() noexcept = default;
};

/// The key to what a debugger alone does to its store, a passkey: only debug::Debugger makes one, which asks
/// what stack the store runs on, and debug::PausedGuest with its detail::StackReader, which checks every
/// value it writes, and reads and calls a paused guest without keeping its exceptions alive
/// (Store::runtimeStore(), callForDebugger()), so that looking does not change what the guest does next.
class DebuggerKey
{
  private:
    friend class debug::Debugger;
    friend class debug::PausedGuest;
    friend class debug::detail::StackReader;

    DebuggerKey() noexcept = default;
};

/// An invocation held open as InvocationScope holds one, by its rules, for a caller the store outlives: one
/// that opens and closes it within one of its own calls, such as a component call. It keeps no alive-token,
/// so opening and closing it counts no reference. Neither copied nor moved; only a holder of a
/// BoundInvocationKey opens one, as closing it once the store is gone would end the invocation of a store
/// that let go of it.
class BoundInvocationScope
{
  public:
    BoundInvocationScope(BoundInvocationScope const&) = delete;
    BoundInvocationScope& operator=(BoundInvocationScope const&) = delete;
    BoundInvocationScope(BoundInvocationScope&&) = delete;
    BoundInvocationScope& operator=(BoundInvocationScope&&) = delete;
    ~BoundInvocationScope() = default;

  private:
    friend class Store;

    explicit BoundInvocationScope(runtime::Store& store) noexcept: _held { store } {}

    runtime::SharedInvocationScope _held;
};

/// A store: where instances live, with their memories, tables, globals and the host functions bound
/// to them, under the limits of the engine it was made for, or those its StoreOptions override them
/// with.
///
/// It copies what it needs of the engine's configuration, so the Engine may go before it.
///
/// Threads: the store and every handle of it (its instances, and every Function, Memory, Global, Table
/// and Tag) are one unit, used by one thread at a time; the unit may move between threads between calls,
/// but its nestings are bounded on the stack of the thread it was created on: Store::create() checks or fits
/// maxNestedInvocations against the stack that thread had left below create()'s frame. That bound, that
/// the nesting past the limit traps (CallStackExhausted) before the stack ends, holds on a thread that
/// calls with at least as much stack left; on one with less, a deep Wasm → host → Wasm recursion may
/// overflow the stack first, which on an interpreter is a crash. A store moved between threads is created
/// on (or fitted to) the one with the least stack.
/// Destroying the store on one thread while another thread holds or uses one of its handles is a
/// contract violation: the alive-token a handle checks guards against a store destroyed before the use,
/// on the same thread, and synchronizes nothing. Destroying the store from inside one of its own host
/// functions, while a call into it runs, is a contract violation the token cannot catch either: the call
/// in progress still uses the store when the host function returns. Its interrupter (interrupter()) is
/// the one thing another thread may use while it runs. A host function implementation shared by several
/// stores (one Imports used by stores on several threads) is called on each of their threads at once, so
/// it must be thread-safe.
///
/// Nothing but the constructor throws. Where the host runs out of memory before anything is added to the
/// store, the call is refused (HostMemoryExhausted): instantiate() while it prepares, define() while it
/// reserves, and defineMemory(), defineTable() and defineGlobal() wholly, as each adds its entity in one
/// step that leaves the store unchanged when it fails. Once the store is being changed (an instance
/// allocated, a host function added, a call running) running out of memory terminates the process, as
/// it does in runtime::invokeChecked(): the store is not exception-safe midway through a change.
///
/// A store is neither copied nor moved: its instances point at it.
class Store
{
  public:
    /// An empty store for modules of @p engine, under @p options, once its effective limits
    /// (StoreOptions::limits, else its engine's) are checked against the native stack: what an embedder
    /// whose limits come from its input calls, so that a refusal is a value.
    /// @param engine The engine: its configuration (limits, identity, guard size) is copied, so it may
    ///               be destroyed before the store.
    /// @param allocator Allocates every linear memory of the store; must outlive it.
    /// @param options The store's own limits, if it overrides its engine's, how they fit the thread
    ///                (StoreOptions::stackFit), its poll observer, and its debugger.
    /// @return The store, with maxNestedInvocations lowered to what the thread holds after the reserve under
    ///         StackFit::FitToThisThread (Store::limits()); NativeStackTooSmall when the creating thread's
    ///         stack cannot hold maxNestedInvocations nestings of the engine (fitted: not one after the
    ///         reserve), or, for the compiled engine in Deterministic mode (fitted or not, the reserve not
    ///         set aside), when the grant does not cover execution::requiredNativeStack() of the limits or
    ///         exceeds the stack the thread has left; StackBoundsUnavailable when the compiled engine cannot
    ///         learn where the thread's stack ends (an interpreter's store is not checked then);
    ///         NoBackendForHost for the compiled engine on a host without a backend; DebugCodeMissing,
    ///         DebuggerWithObserver or DebuggerInUse for a debugger the store cannot have.
    /// @throws std::bad_alloc When the host has no memory for the empty store.
    [[nodiscard]] static std::expected<std::unique_ptr<Store>, StoreError> create(
        Engine const& engine, IMemoryAllocator& allocator, StoreOptions const& options = {});

    /// Whether a store of @p engine could be made with the debugger @p options names now: what a layer whose
    /// store is made by a constructor asks first, to refuse with a value (component::api::ComponentStore).
    /// @param engine The engine.
    /// @param options The options; only the debugger and the poll observer are looked at.
    /// @return Nothing, also where @p options names no debugger; or DebugCodeMissing, DebuggerWithObserver or
    ///         DebuggerInUse.
    [[nodiscard]] static std::expected<void, StoreError> checkDebugger(Engine const& engine,
                                                                       StoreOptions const& options) noexcept;

    /// An empty store for modules of @p engine, under @p options, its limits unchecked against the
    /// thread's stack (Store::create() checks them).
    ///
    /// Precondition (checked): the store's executor can be made, which only the compiled engine may
    /// refuse: Store::create() refuses every such store with a value, so an embedder whose limits or
    /// threads it does not control calls that instead. Precondition (checked): @p options asks for no fit
    /// (StackFit::AsGiven), as only Store::create() fits a store to its thread; and the host reserves the
    /// store's dispatch rows (Store::create() refuses HostMemory where it does not). Precondition (checked):
    /// the store can have the debugger @p options names, if any (StoreOptions::debugger).
    /// @param engine The engine: its configuration (limits, identity, guard size) is copied, so it may
    ///               be destroyed before the store.
    /// @param allocator Allocates every linear memory of the store; must outlive it.
    /// @param options The store's own limits, if it overrides its engine's, its poll observer, and its
    ///                debugger.
    /// @throws std::bad_alloc When the host has no memory for the empty store.
    Store(Engine const& engine, IMemoryAllocator& allocator, StoreOptions const& options = {});

    /// What builds a store's collector (runtime::StoreServices::collector).
    using CollectorFactory = std::unique_ptr<garbagecollection::ICollector> (*)();

    /// The constructor's store, its collector built by @p collector rather than its engine's
    /// (EngineConfig::collector): a component store's core store under the collector its tests chose.
    /// @param engine The engine, as the constructor's.
    /// @param allocator Allocates every linear memory of the store; must outlive it.
    /// @param options As the constructor's.
    /// @param collector Builds its collector.
    /// @param key The key only the component runtime and the tests make (CollectorKey).
    Store(Engine const& engine,
          IMemoryAllocator& allocator,
          StoreOptions const& options,
          CollectorFactory collector,
          [[maybe_unused]] CollectorKey key):
        Store { engine, allocator, options, collector }
    {
    }

    Store(Store const&) = delete;
    Store(Store&&) = delete;
    Store& operator=(Store const&) = delete;
    Store& operator=(Store&&) = delete;
    ~Store();

    /// The store's interrupter: interrupt() it from any thread to stop the call running in the store,
    /// and every later call and instantiation, for good. It exists before any instantiation, so a start
    /// function is interruptible too, and a watchdog may keep it past the store.
    ///
    /// Interrupter::interrupt() is async-signal-safe; copying the shared pointer is not. To interrupt
    /// from a signal handler, keep a raw Interrupter* (interrupter().get()) where the handler finds it,
    /// and the shared pointer alive for as long as the handler may run.
    /// @return The interrupter, shared.
    [[nodiscard]] std::shared_ptr<Interrupter> const& interrupter() const noexcept;

    /// What a guest's wait does when it would park (StoreOptions::waitPolicy), fixed when the store was made.
    /// @return The policy.
    [[nodiscard]] WaitPolicy waitPolicy() const noexcept;

    /// How much of @p limit the store holds now: what an embedder reads to meter its guests or to
    /// share one budget between stores. A count or size reads what the store's entities take
    /// together; StackValues reads the frames in progress and NestedInvocations the invocations in
    /// progress, 0 between calls; Steps reads the steps of the latest outermost call, instantiation or
    /// InvocationScope, the calls nested in it included, and keeps that after it ended; CallDepth reads 0,
    /// as the executor counts it while it runs.
    /// @param limit The limit.
    /// @return What the store holds of it, in the unit its LimitTable row names; at most its limit.
    [[nodiscard]] uint64_t used(Limit limit) const noexcept { return _runtime.used(limit); }

    /// The limits the store keeps to: StoreOptions::limits, else its engine's, with maxNestedInvocations as
    /// Store::create() fitted it (StackFit::FitToThisThread).
    /// @return The limits, valid as long as the store.
    [[nodiscard]] StoreLimits const& limits() const noexcept { return _runtime.limits(); }

    /// The identity its handles carry.
    /// @return It, valid as long as the store.
    [[nodiscard]] StoreId const& id() const noexcept { return *_id; }

    /// Instantiates @p module, binding its imports to @p imports' definitions by name.
    ///
    /// A host function definition is added to the store the first time an instantiation binds it, and
    /// reused by every later one: one function per definition's implementation and type. Every import is
    /// looked up and every host function checked against its import before any is added, so a missing,
    /// foreign or mistyped definition costs the store nothing; but host functions added by an
    /// instantiation that fails later (a limit, a trap, the host out of memory) stay in the store, as
    /// define()d ones do, and the next instantiation binding them reuses them.
    ///
    /// A shared memory (Imports::define() of a SharedMemory) is imported once into the store, by the first
    /// instantiation that binds it, and is checked against its import before any is imported (its kind,
    /// sharing, page size and limits; its current size when the instance links). An instantiation refused
    /// before its instance exists (a link error, a limit, an allocation failure, the host out of memory)
    /// releases the shared memories it imported, so they cost the store nothing; one imported earlier stays.
    /// Once the instance exists, a trap, throw or interrupt while it is initialized leaves the instance, and
    /// the shared memories it imported stay with it.
    /// @param module A module of an engine of this store's identity.
    /// @param imports The definitions its imports are bound to.
    /// @return The instance (see Instance for a store that is gone); or EngineMismatch for a module of
    ///         another engine, ForeignImport for an import bound to another store's entity, LinkError
    ///         (UnknownImport for an import with no definition, IncompatibleImportType for one of another
    ///         kind or type), LimitExceeded, AllocationFailure, HostMemoryExhausted when the host ran
    ///         out of memory before the instance was begun (runtime::instantiate()'s first step), or a
    ///         CallError when initializing it trapped, threw, failed in a host function or was
    ///         interrupted. A CallError's refusedGrowth is instantiation's own, its start function's first
    ///         refused grows, never a nested invocation's.
    [[nodiscard]] std::expected<Instance, InstantiateError> instantiate(Module const& module,
                                                                        Imports const& imports) noexcept;

    /// Instantiates @p module, binding its imports to @p imports by position: one extern per import, in
    /// import order, as wasm.h's wasm_instance_new() binds them. Names play no part, so two imports of one
    /// name bind two externs.
    ///
    /// Every extern is checked as an Imports definition of a store's entity is: its store first, then,
    /// while linking, its kind and type against its import's.
    /// @param module A module of an engine of this store's identity.
    /// @param imports One extern of this store per import of @p module, in import order.
    /// @return The instance; or EngineMismatch for a module of another engine, ImportCountMismatch when
    ///         @p imports is not one extern per import, ForeignImport (its position as index) for an extern
    ///         of another store, a deleted one included, and every other error the named form reports
    ///         once its imports are found.
    [[nodiscard]] std::expected<Instance, InstantiateError> instantiateByPosition(
        Module const& module, std::span<Extern const> imports) noexcept;

    /// The function @p reference refers to: what a funcref read from a table or a global, returned by a
    /// call or passed to a host function names, as a handle to call or to ask the type of.
    ///
    /// A reference names no store, only an address: one of another store at an address this store
    /// holds a function at names this store's function. Pass a reference of this store.
    /// @param reference A reference value.
    /// @return The function; Null for a null reference, NotFunction for one to a host object or an
    ///         exception, UnknownAddress for an address at which the store holds no function.
    [[nodiscard]] std::expected<Function, FunctionRefError> function(Ref const& reference) const noexcept;

    /// Calls @p function, with no instance: a host function define() added, or a function an instance of
    /// the store exports. It is the one checked entry into the guest (runtime::invokeChecked()), which
    /// Instance::call() and a host function's HostContext::invoke() share.
    ///
    /// Exnrefs among the results are escaped, valid for the store's life. noexcept: the call changes the
    /// store, so running out of memory midway terminates.
    /// @param function A function of this store.
    /// @param args Its arguments, of its params' types.
    /// @param results Receives its results; one slot per result.
    /// @return Nothing, or how it failed: ForeignHandle, without entering the guest, for a function of
    ///         another store (a deleted one included); ArgumentMismatch, without entering the guest, when
    ///         @p args are not of its params' types or @p results has the wrong size; or how the call
    ///         ended (CallError).
    [[nodiscard]] std::expected<void, CallError> call(Function const& function,
                                                      std::span<Value const> args,
                                                      std::span<Value> results) noexcept
    {
        return callThrough(function, args, results);
    }

    /// @p function as a C++ function of @p Signature, such as `int32_t(int64_t, double)`, its type checked
    /// here once (isoline/api/TypedCall.hpp, which a caller includes).
    /// @param function A function of this store.
    /// @return The typed call; ForeignHandle for another store's function, SignatureMismatch, with the type
    /// it has,
    ///         where @p Signature is not the function's.
    /// @throws std::bad_alloc When the host has no memory for what the engine keeps of it.
    template <typename Signature>
    [[nodiscard]] std::expected<TypedCall<Signature>, TypedCallError> typed(Function const& function);

    /// Polls the store after host work done on a call's behalf: a component call's copies and
    /// transcodes poll at least every BulkPollBytes bytes. It notifies the poll observer
    /// (PollSite::HostBulk), checks the interrupter, then charges max(1, bytes / BulkPollBytes) steps
    /// against StoreLimits::maxSteps, whole or not at all: the rule of PollSiteTable's HostBulk row,
    /// stepsCharged(). Precondition (checked): an invocation is in progress (a host function polls
    /// from a call) or open (openInvocation()), whose budget it charges.
    /// @param granule The host work done since the last poll.
    /// @return Nothing to go on; or the CallError a call would end with: Trap{Interrupted} once the store
    ///         was interrupted, else Trap{StepLimitExceeded}, no step charged, when the budget cannot take
    ///         the charge; its refusedGrowth is the invocation's so far.
    [[nodiscard]] std::expected<void, CallError> poll(BulkGranule granule) noexcept;

    /// Opens one invocation: until the scope ends, every call made through this store (call(),
    /// Instance::call()) at the depth it was opened at, such as realloc, the callee and post-return,
    /// shares one GrowthRecord and, opened outside every call, one step budget, and is one outermost
    /// invocation for maxNestedInvocations (InvocationScope has the rules for one opened from a host
    /// function or within another).
    /// @return The scope.
    [[nodiscard]] InvocationScope openInvocation() noexcept;

    /// openInvocation() for a caller the store outlives (BoundInvocationScope).
    /// @param key The caller's key: the component runtime's.
    /// @return The scope.
    [[nodiscard]] BoundInvocationScope openBoundInvocation(BoundInvocationKey key) noexcept;

    /// Counts @p bytes against StoreLimits::maxInstanceBytes, beside the module instances' own: for what the
    /// component runtime keeps of a component instance for the store's life. Asked before the memory is
    /// taken; never given back, as no instance is removed.
    /// @param key The caller's key: the component runtime's.
    /// @param bytes The bytes, an upper bound of what will be held.
    /// @return Nothing; or LimitExceeded{Limit::InstanceBytes}, nothing counted, when fewer are left.
    [[nodiscard]] std::expected<void, LimitExceeded> chargeInstanceBytes(InstanceBytesKey key,
                                                                         uint64_t bytes) noexcept;

    /// Binds function import @p function of @p importer to the function its forwarder calls, as
    /// runtime::Store::bindForwarder() does: only for a forwarder whose table no code can change any more.
    /// A call of a bound import skips the forwarder's frame: its poll at entry (one step of
    /// StoreLimits::maxSteps) and the call depth and stack it charged; a host function it reaches sees
    /// @p importer as its caller, not the forwarder's instance.
    /// Precondition (checked): @p importer is an instance of this store, alive, and @p function is one of its
    /// function imports.
    /// @param key The caller's key: the component runtime's.
    /// @param importer The importing instance.
    /// @param function The import's function index.
    /// @return Bound; or why the import was kept as it was.
    [[nodiscard]] runtime::ForwarderBinding bindForwarder(ForwarderKey key,
                                                          Instance const& importer,
                                                          uint32_t function);

    /// Makes @p context the store's current execution context (runtime::ExecutionContextSwitch), resumes
    /// @p fiber with @p signal, and, once the fiber suspends or finishes, makes current again the context
    /// that was current before: the store's guest calls on the fiber count on the fiber's stack (P12 D6).
    /// Preconditions as runtime::ExecutionContextSwitch's and fiber::Fiber::resume()'s.
    /// @param key The caller's key: the component runtime's.
    /// @param context The fiber's context; @p fiber's stack.
    /// @param fiber The fiber.
    /// @param signal What the fiber's suspend() returns.
    /// @return Whether it suspended again or finished.
    [[nodiscard]] fiber::FiberState resumeFiber(ExecutionContextKey key,
                                                runtime::ExecutionContext& context,
                                                fiber::Fiber& fiber,
                                                fiber::ResumeSignal signal);

    /// The execution context of a fiber running on @p stack in this store: the one resumeFiber() makes
    /// current for it (runtime::ExecutionContext::ofFiberStack()).
    /// @param key The caller's key: the component runtime's.
    /// @param stack The fiber's stack; it is not referenced afterwards.
    /// @param nestingCap The context's nesting cap.
    /// @return The context, idle; the store outlives it.
    [[nodiscard]] runtime::ExecutionContext fiberContext(ExecutionContextKey key,
                                                         fiber::FiberStack const& stack,
                                                         std::optional<uint32_t> nestingCap) const noexcept;

    /// What the store's waits park through (StoreOptions::waitEnvironment, or the store's default): a
    /// component store's fiber environment, whose event loop waits for its host's completions through the
    /// waiter that environment wraps, so that an interrupt ends that wait as it ends an atomic one (P12 D12).
    /// @param key The caller's key: the component runtime's.
    /// @return The environment; it outlives the store.
    [[nodiscard]] runtime::IWaitEnvironment& waitEnvironment(ExecutionContextKey key) const noexcept;

    /// The store proper, for a debugger to read a paused guest from.
    /// @param key The caller's key: a paused guest's.
    /// @return It, valid as long as the store.
    [[nodiscard]] runtime::Store& runtimeStore([[maybe_unused]] DebuggerKey key) noexcept { return _runtime; }

    /// The handle of an entity of the store, exported or not, for a debugger to reach it by.
    /// @param key The caller's key: a paused guest's.
    /// @param value Its kind and address, which must exist.
    /// @return The handle.
    [[nodiscard]] Extern entity([[maybe_unused]] DebuggerKey key, runtime::ExternValue value) const noexcept
    {
        return externOf(value);
    }

    /// call(), for a debugger: an exnref among the results, or in the payload of the exception the call ended
    /// with, is not escaped, so a client that evaluates in a loop keeps none alive. It is valid only until
    /// the next collection. An exnref among @p args is refused, as nothing tells whether it still names the
    /// exception it was given for: ArgumentMismatch of ForeignReference. A null one is not.
    /// @param key The caller's key: a paused guest's.
    /// @param function As call()'s.
    /// @param args As call()'s.
    /// @param results As call()'s.
    /// @return As call(); Trap{WaitNotAllowed} for a call of a component store that would have waited
    ///         (IDebuggerStops). One made by the host within another is a part of that, whose end alone the
    ///         layer above the store is told, and which says that it would have waited.
    [[nodiscard]] std::expected<void, CallError> callForDebugger(DebuggerKey key,
                                                                 Function const& function,
                                                                 std::span<Value const> args,
                                                                 std::span<Value> results) noexcept;

    /// Tells the layer above the store, if any, that the guest is stopped and the debugger's client is asked
    /// next (IDebuggerStops), until endDebuggerStop().
    /// @param key The caller's key: a debugger's.
    /// @param hostStack As IDebuggerStops::stopBegan()'s.
    void beginDebuggerStop(DebuggerKey key, std::optional<StackId> hostStack) noexcept;

    /// Ends what beginDebuggerStop() began.
    /// @param key The caller's key: a debugger's.
    void endDebuggerStop(DebuggerKey key) noexcept;

    /// Counts host code a component's event loop runs, which may call into the guest, as one more invocation
    /// on the current stack (StoreLimits::maxNestedInvocations), for as long as the result lives: no guest
    /// frame lies below a loop, so nothing else counts what such a call nests on the host's stack.
    /// Precondition (checked): on every stack, an outermost entry's step budget is running or held
    /// (runtime::Store::isStepBudgetRunning()), which the host code charges.
    /// @param key The caller's key: the component runtime's.
    /// @return The invocation; or Trap{CallStackExhausted} when no more may nest on the stack.
    [[nodiscard]] std::expected<runtime::InvocationScope, runtime::Trap> enterHostWork(
        ExecutionContextKey key) noexcept;

    /// Adds a host function to the store, outside any instantiation: to define it as an import
    /// (Imports::define()), or to hand it to the guest in a table. The same implementation and type,
    /// defined again or bound by an instantiation, is the same function.
    /// @param type Its type.
    /// @param function Its implementation (checked: not null).
    /// @return The function; InvalidType (ConcreteTypeIndex, BottomHeap) when a param or result names a
    ///         concrete type index or the bot heap; LimitExceeded of Types when its type is new and over the
    ///         store's budget; HostMemoryExhausted when the host ran out of memory before it was added.
    [[nodiscard]] std::expected<Function, DefineError> define(
        FuncType const& type, std::shared_ptr<IHostFunction> const& function) noexcept;

    /// Adds a zeroed memory of type.limits.min pages to the store, outside any instantiation: to bind it
    /// to an import, or to share it between instances. It is charged and refused as a module's own
    /// memory is: against StoreLimits::maxMemories and maxMemoryBytes, allocated by the store's
    /// IMemoryAllocator, every size checked before a byte is allocated.
    /// @param type Its type.
    /// @return The memory; InvalidType (Shared) for a shared type, which belongs to no store: the host makes
    ///         one with SharedMemory::create() and binds it to an import with Imports::define(); InvalidType
    ///         (PageSize) for a page size custom-page-sizes does not admit; LimitExceeded of Memories or
    ///         MemoryBytes; AllocationFailure of Memory with TypeMaximum for a minimum above its maximum or
    ///         past its type's reach, or with the allocator's refusal (Embedder, HostMemory, Guard);
    ///         HostMemoryExhausted when the host ran out of memory recording it, the store unchanged.
    [[nodiscard]] std::expected<Memory, DefineError> defineMemory(MemoryType const& type) noexcept;

    /// Adds a table of type.limits.min elements, each holding @p init, to the store, outside any
    /// instantiation. It is charged and refused as a module's own table is: against
    /// StoreLimits::maxTables and maxTableElements, every size checked before an element is allocated.
    /// @param type Its type, in store form.
    /// @param init What every element starts with, of the element type.
    /// @return The table; InvalidType when its element type is not a reference type
    ///         (NonReferenceElement) or names a concrete type index or the bot heap (ConcreteTypeIndex,
    ///         BottomHeap); ValueMismatch for an @p init not of the element type (a
    ///         reference of another heap, or naming what the store does not hold, included), before anything
    ///         is charged; LimitExceeded of Tables or TableElements; AllocationFailure of Table with
    ///         TypeMaximum for a minimum above its maximum or past its type's reach, or HostMemory for its
    ///         elements; HostMemoryExhausted when the host ran out of memory recording it, the store
    ///         unchanged.
    [[nodiscard]] std::expected<Table, DefineError> defineTable(TableType const& type, Ref init) noexcept;

    /// Adds a global of @p value to the store, outside any instantiation. A global charges no store
    /// limit, as a module's own does not: module globals are bounded by the decoder's limits only, and an
    /// embedder bounds the globals it defines itself.
    /// @param type Its type, in store form.
    /// @param value Its initial value, of type.type.
    /// @return The global; InvalidType (ConcreteTypeIndex, BottomHeap) when its type names a concrete type
    ///         index or the bot heap; ValueMismatch for a @p value not of its type (a reference of another
    ///         heap, or naming what the store does not hold, included); HostMemoryExhausted when the host ran
    ///         out of memory recording it, the store unchanged.
    [[nodiscard]] std::expected<Global, DefineError> defineGlobal(GlobalType const& type,
                                                                  Value value) noexcept;

    /// The current size of @p memory, which a call into the store may grow.
    /// @param memory A memory of this store: an instance's export, or one defineMemory() added.
    /// @return Its size in pages and in bytes; ForeignHandle for a memory of another store.
    [[nodiscard]] std::expected<MemorySize, MemoryAccessError> memorySize(
        Memory const& memory) const noexcept;

    /// The type of @p memory as it is now: its minimum the current size in pages, which a call into the
    /// store may grow; its maximum, address type and page size those it was made with.
    /// @param memory A memory of this store: an instance's export, or one defineMemory() added.
    /// @return Its type; ForeignHandle for a memory of another store.
    [[nodiscard]] std::expected<MemoryType, MemoryAccessError> memoryType(
        Memory const& memory) const noexcept;

    /// A view of @p length bytes of @p memory from @p offset, valid until the next call into the store or
    /// grow of the memory, either of which may move it. A writable view: a poll observer must not take it
    /// (IPollObserver, checked); the const overload is the read-only one.
    /// @param memory A memory of this store: an instance's export, or one defineMemory() added.
    /// @param offset The first byte's offset.
    /// @param length The number of bytes; 0 views nothing, at any offset.
    /// @return The view; ForeignHandle for a memory of another store, Shared for a shared one, whose
    ///         bytes are no span (Instance::sharedMemory() reaches them), OutOfBounds when a byte of it lies
    ///         outside the memory.
    [[nodiscard]] std::expected<std::span<std::byte>, MemoryAccessError> memoryRange(
        Memory const& memory, uint64_t offset, uint64_t length) noexcept;

    /// A view of the whole of @p memory, valid as memoryRange()'s: one look-up for a caller that reads and
    /// writes it many times before it next calls into the store.
    /// @param memory A memory of this store: an instance's export, or one defineMemory() added.
    /// @return The view, empty for an empty memory; ForeignHandle for a memory of another store, Shared
    ///         for a shared one.
    [[nodiscard]] std::expected<std::span<std::byte>, MemoryAccessError> memoryView(
        Memory const& memory) noexcept;

    /// Where @p memory's bytes are read from, for the store's life: memoryView() with no look-up, for a
    /// caller that renews a view of the same memory on every call (a component call's plan, Task 23b).
    /// @param memory A memory of this store: an instance's export, or one defineMemory() added.
    /// @return Its source, which may outlive the store (its view() then answers StoreDeleted);
    ///         ForeignHandle for a memory of another store, Shared for a shared one.
    [[nodiscard]] std::expected<MemoryBytes, MemoryAccessError> memoryBytes(Memory const& memory) noexcept;

    /// A read-only view of @p length bytes of @p memory from @p offset, as memoryRange() gives, valid as
    /// long. What a poll observer may take (IPollObserver: it may read the store, never write it), where the
    /// writable view is refused.
    /// @param memory A memory of this store: an instance's export, or one defineMemory() added.
    /// @param offset The first byte's offset.
    /// @param length The number of bytes; 0 views nothing, at any offset.
    /// @return As memoryRange().
    [[nodiscard]] std::expected<std::span<std::byte const>, MemoryAccessError> memoryRange(
        Memory const& memory, uint64_t offset, uint64_t length) const noexcept;

    /// Grows @p memory by @p deltaPages zeroed pages, as memory.grow does: through the guest's own path,
    /// charged against StoreLimits::maxMemoryBytes alike, so that its limits and refusals are the guest's.
    /// @param memory A memory of this store: an instance's export, or one defineMemory() added.
    /// @param deltaPages The number of pages to add.
    /// @return The old size in pages; or, the memory unchanged: ForeignHandle for a memory of another
    ///         store, or the Refusal memory.grow would have met (TypeMaximum, Limit, Embedder,
    ///         HostMemory), every size checked before a byte is allocated. A refusal while a call into the
    ///         store runs (from a host function) is that call's: it is recorded in the call's
    ///         refusedGrowth.memory(), as a refused memory.grow of the guest's is.
    [[nodiscard]] std::expected<uint64_t, MemoryGrowthError> growMemory(Memory const& memory,
                                                                        uint64_t deltaPages) noexcept;

    /// The current value of @p global, which any instance of the store may have changed.
    ///
    /// An exnref value is escaped (runtime::Store::markEscaped()): the embedder holds it now, so it stays
    /// valid for the store's life.
    /// @param global A global of this store: an instance's export, or one defineGlobal() added.
    /// @return Its value; ForeignHandle for a global of another store.
    [[nodiscard]] std::expected<Value, GlobalAccessError> globalValue(Global const& global) noexcept;

    /// Assigns @p value to @p global, as global.set does. Never from a poll observer (IPollObserver,
    /// checked).
    /// @param global A global of this store: an instance's export, or one defineGlobal() added.
    /// @param value Its new value, of its type.
    /// @return Nothing, or, the global unchanged: ForeignHandle for a global of another store, Immutable
    ///         for a const one, ValueMismatch for a value not of its type (a reference of another heap,
    ///         or naming what the store does not hold, included).
    [[nodiscard]] std::expected<void, GlobalAccessError> setGlobal(Global const& global,
                                                                   Value value) noexcept;

    /// The type of @p global, in its store's form (a concrete heap names a TypeId of the store).
    /// @param global A global of this store: an instance's export, or one defineGlobal() added.
    /// @return Its type; ForeignHandle for a global of another store.
    [[nodiscard]] std::expected<GlobalType, GlobalAccessError> globalType(
        Global const& global) const noexcept;

    /// The current size of @p table, in elements, which a call into the store may grow.
    /// @param table A table of this store: an instance's export, or one defineTable() added.
    /// @return Its size; ForeignHandle for a table of another store.
    [[nodiscard]] std::expected<uint64_t, TableAccessError> tableSize(Table const& table) const noexcept;

    /// The element at @p index of @p table, as table.get reads it.
    ///
    /// An exnref element is escaped, as globalValue()'s is.
    /// @param table A table of this store: an instance's export, or one defineTable() added.
    /// @param index The element's index.
    /// @return The element; ForeignHandle for a table of another store, OutOfBounds for an index not
    ///         below its size.
    [[nodiscard]] std::expected<Ref, TableAccessError> tableGet(Table const& table, uint64_t index) noexcept;

    /// Assigns @p value to the element at @p index of @p table, as table.set does. Never from a poll observer
    /// (IPollObserver, checked).
    /// @param table A table of this store: an instance's export, or one defineTable() added.
    /// @param index The element's index.
    /// @param value The element's new value, of the table's element type.
    /// @return Nothing, or, the table unchanged: ForeignHandle for a table of another store, OutOfBounds
    ///         for an index not below its size, ValueMismatch for a reference not of its element type.
    [[nodiscard]] std::expected<void, TableAccessError> tableSet(Table const& table,
                                                                 uint64_t index,
                                                                 Ref value) noexcept;

    /// Grows @p table by @p delta elements holding @p init, as table.grow does: through the guest's
    /// own path, charged against StoreLimits::maxTableElements alike, so that its limits and refusals
    /// are the guest's.
    /// @param table A table of this store: an instance's export, or one defineTable() added.
    /// @param delta The number of elements to add.
    /// @param init What the new elements hold, of the table's element type.
    /// @return The old size; or, the table unchanged: ForeignHandle for a table of another store,
    ///         InitValueMismatch for an @p init not of its element type, or the Refusal table.grow would
    ///         have met (TypeMaximum, Limit, HostMemory). A refusal while a call into the store runs (from
    ///         a host function) is that call's: it is recorded in the call's refusedGrowth.table(), as a
    ///         refused table.grow of the guest's is.
    [[nodiscard]] std::expected<uint64_t, TableGrowthError> growTable(Table const& table,
                                                                      uint64_t delta,
                                                                      Ref init) noexcept;

    /// The type of @p table, in its store's form, its minimum the table's current size.
    /// @param table A table of this store: an instance's export, or one defineTable() added.
    /// @return Its type; ForeignHandle for a table of another store.
    [[nodiscard]] std::expected<TableType, TableAccessError> tableType(Table const& table) const noexcept;

    // --- GC objects (D9): every object reference below is a handle (isoline/api/Roots.hpp) ---

    /// Interns @p type as a recursion group of its own, final and with no supertype: the type a module
    /// declaring `(type (struct ...))` alone in its group has, so the guest's objects of it are of it too.
    /// @param type The struct type; its fields name abstract heaps only.
    /// @return Its handle; InvalidType{ObjectsUnrooted} in a store whose engine runs no GC (none since P20b
    ///         rooted every compiled frame's objects);
    ///         InvalidType{ConcreteTypeIndex} for a field of a concrete heap, which only a module's own types
    ///         may name; LimitExceeded past StoreLimits::maxTypes.
    [[nodiscard]] std::expected<StructTypeHandle, DefineError> defineStructType(StructType const& type);

    /// Interns @p type as defineStructType() interns a struct type.
    /// @param type The array type; its element names an abstract heap only.
    /// @return Its handle; refused as defineStructType() refuses.
    [[nodiscard]] std::expected<ArrayTypeHandle, DefineError> defineArrayType(ArrayType const& type);

    /// A handle to @p reference's object that survives every scope (OwnedRoot), charged against
    /// StoreLimits::maxHostRoots until it is destroyed. Completes a paused collection first (D7).
    /// @param reference A handle.
    /// @return The owned handle; NotAnObject for a reference that names no object; Released or WrongStore
    ///         for a handle that does not resolve; LimitExceeded past maxHostRoots.
    [[nodiscard]] std::expected<OwnedRoot, RefError> own(Ref const& reference) noexcept;

    /// A new struct of @p type, its fields @p fields, as struct.new makes one: allocated first, then each
    /// handle among @p fields resolved and stored (D9: a collection the allocation runs moves the objects
    /// they name). Outside an invocation the allocation polls nothing and charges no step. Completes a
    /// paused collection first (D7).
    /// @param type A struct type of this store.
    /// @param fields One value per field, of its type; an object as its handle.
    /// @return A handle to it in the innermost RootScope; WrongStore for another store's type;
    ///         TypeMismatch for a field count or a value not of its field's type; Released or WrongStore
    ///         for a handle among them that does not resolve; LimitExceeded past StoreLimits::maxGcHeapBytes
    ///         or maxHostRoots.
    [[nodiscard]] std::expected<Ref, RefError> newStruct(StructTypeHandle const& type,
                                                         std::span<Value const> fields) noexcept;

    /// A new array of @p type of @p length elements, each @p init, as array.new makes one: allocated first,
    /// then @p init resolved and stored.
    /// @param type An array type of this store.
    /// @param length Its element count.
    /// @param init Every element's value, of the element type; an object as its handle.
    /// @return A handle to it in the innermost RootScope; refused as newStruct() refuses.
    [[nodiscard]] std::expected<Ref, RefError> newArray(ArrayTypeHandle const& type,
                                                        uint32_t length,
                                                        Value const& init) noexcept;

    /// A new array of @p type whose elements are @p bytes, as array.new_data makes one of a data segment's:
    /// little-endian on every host, a float as its bits. It is allocated and filled in one step. In an
    /// invocation it polls once, at its allocation, as newArray() does; the copy itself polls nothing, and
    /// neither does an array whose header and elements exceed maxGcHeapBytes, which is refused before the
    /// allocation. One that exceeds the half of it that can be live is refused by the allocation, after its
    /// poll.
    /// @param type An array type of this store, its element type a number or packed.
    /// @param bytes The elements' bytes, a whole number of elements; read, never kept.
    /// @return A handle to it in the innermost RootScope; WrongStore for another store's type; TypeMismatch
    ///         for elements that are references or v128s, or for a size that is no whole number of elements;
    ///         LimitExceeded past StoreLimits::maxGcHeapBytes or maxHostRoots, or when the allocation's poll
    ///         stopped it (an interrupt, a spent step budget), nothing allocated.
    [[nodiscard]] std::expected<Ref, RefError> newArrayFromBytes(ArrayTypeHandle const& type,
                                                                 std::span<std::byte const> bytes) noexcept;

    /// Field @p field of the struct @p object names, as struct.get reads it: a packed field zero-extended
    /// (struct.get_u), an object as a handle in the innermost RootScope. Completes a paused collection first.
    /// @param object A handle to a struct.
    /// @param field The field's index.
    /// @return Its value; NotAnObject for a reference that names no object, TypeMismatch for an array;
    ///         Released or WrongStore for a handle that does not resolve; FieldIndex past its fields;
    ///         LimitExceeded past maxHostRoots for an object field.
    [[nodiscard]] std::expected<Value, RefError> structGet(Ref const& object, uint32_t field) noexcept;

    /// Sets field @p field of the struct @p object names to @p value, as struct.set does.
    /// @param object A handle to a struct.
    /// @param field The field's index.
    /// @param value Its new value, of its type; an object as its handle.
    /// @return Nothing; refused as structGet() refuses, Immutable for an immutable field, TypeMismatch for a
    ///         value not of its type.
    [[nodiscard]] std::expected<void, RefError> structSet(Ref const& object,
                                                          uint32_t field,
                                                          Value const& value) noexcept;

    /// The length of the array @p array names. Completes a paused collection first.
    /// @param array A handle to an array.
    /// @return Its length; NotAnObject, TypeMismatch for a struct, Released or WrongStore.
    [[nodiscard]] std::expected<uint32_t, RefError> arrayLength(Ref const& array) noexcept;

    /// Element @p index of the array @p array names, as array.get_u reads it.
    /// @param array A handle to an array.
    /// @param index The element's index.
    /// @return Its value, an object as a handle in the innermost RootScope; refused as arrayLength() refuses,
    ///         OutOfBounds past its length, LimitExceeded past maxHostRoots.
    [[nodiscard]] std::expected<Value, RefError> arrayGet(Ref const& array, uint32_t index) noexcept;

    /// Sets element @p index of the array @p array names to @p value, as array.set does.
    /// @param array A handle to an array.
    /// @param index The element's index.
    /// @param value Its new value, of the element type; an object as its handle.
    /// @return Nothing; refused as arrayGet() refuses, Immutable for an immutable array, TypeMismatch for a
    ///         value not of its type.
    [[nodiscard]] std::expected<void, RefError> arraySet(Ref const& array,
                                                         uint32_t index,
                                                         Value const& value) noexcept;

    /// Copies elements of the array @p array names, from element @p first on, into @p destination, whose
    /// size says how many: little-endian on every host, as linear memory holds them, a float as its bits.
    /// Completes a paused collection first.
    ///
    /// In an invocation, a copy of more than BulkPollBytes bytes polls before every BulkPollBytes of them
    /// (PollSite::HostBulk, a step each). A poll observer must not call it (IPollObserver, checked): it may
    /// run while a collection moves the array.
    /// @param array A handle to an array, its element type a number or packed.
    /// @param first The first element's index; at most the array's length.
    /// @param destination Receives the bytes, a whole number of elements; empty copies nothing.
    /// @return Nothing; refused, nothing copied, as arrayLength() refuses, TypeMismatch for elements that are
    ///         references or v128s or for a size that is no whole number of elements, OutOfBounds for a range
    ///         past the array's end; LimitExceeded when a poll stopped it (an interrupt, a spent step
    ///         budget), the bytes before that poll copied.
    [[nodiscard]] std::expected<void, RefError> arrayReadBytes(Ref const& array,
                                                               uint32_t first,
                                                               std::span<std::byte> destination) noexcept;

    /// Copies @p source into the elements of the array @p array names, from element @p first on: the
    /// inverse of arrayReadBytes(), in its byte order and with its polls. A poll observer must not call it
    /// either.
    /// @param array A handle to a mutable array, its element type a number or packed.
    /// @param first The first element's index; at most the array's length.
    /// @param source The elements' bytes, a whole number of elements; empty copies nothing.
    /// @return Nothing; refused as arrayReadBytes() refuses, Immutable for an immutable array.
    [[nodiscard]] std::expected<void, RefError> arrayWriteBytes(Ref const& array,
                                                                uint32_t first,
                                                                std::span<std::byte const> source) noexcept;

    /// Whether @p reference is of @p type, as ref.test asks it of a guest's value.
    /// @param reference A reference as the host holds it.
    /// @param type A reference type in store form: a concrete heap names a TypeId (StructTypeHandle::id()).
    /// @return Whether it is; Released or WrongStore for a handle that does not resolve.
    [[nodiscard]] std::expected<bool, RefError> matches(Ref const& reference, ValueType const& type) noexcept;

    /// Whether @p first and @p second are ref.eq: both null, equal i31 values, or the same object, however
    /// many handles were taken to it and whatever their views (runtime::referencesEqual() of what each
    /// resolves to now). What a host holding two handles asks, which compare unequal as values.
    /// @param first A reference as the host holds it.
    /// @param second Another.
    /// @return Whether they are; Released or WrongStore for a handle that does not resolve.
    [[nodiscard]] std::expected<bool, RefError> sameReference(Ref const& first, Ref const& second) noexcept;

    /// Collects the GC heap and the exception arena now (CollectionCause::HostRequest), completing a paused
    /// collection first; from a host function too, whose handles and the guest frames below it are roots.
    /// It polls in an invocation, as a collection does.
    /// @return Nothing; or the CallError of the trap of a poll that stopped it.
    [[nodiscard]] std::expected<void, CallError> collect() noexcept;

  private:
    friend class Instance;
    friend class Imports;
    friend class RootScope;
    friend class OwnedRoot;
    template <typename Signature>
    friend class TypedCall;
    friend struct testing::RuntimeAccess;

    /// Completes a paused collection without polling (D7): what every accessor that reads or writes the
    /// store's roots does first, having no trap channel.
    void completePausedCollection() noexcept;

    /// The object @p handle names, in store form, once a paused collection is complete: what every
    /// accessor of an object reads it through.
    /// @param handle A handle.
    /// @param kind The kind of object the access needs.
    /// @return It; NotAnObject, TypeMismatch for one of another kind, Released or WrongStore.
    [[nodiscard]] std::expected<Ref, RefError> objectOf(Ref const& handle, RefKind kind) noexcept;

    /// A range of an array's elements in the heap: what arrayReadBytes() and arrayWriteBytes() copy, valid
    /// until the store next allocates or collects. It never leaves the api.
    struct ArrayRange
    {
        std::span<std::byte> bytes; ///< The elements, in host byte order.
        uint32_t elementBytes;      ///< One element's size.
        Mutability mutability;      ///< Whether they may be written.
    };

    /// The @p byteCount bytes of the array @p array names from element @p first on.
    /// @return They; refused as arrayReadBytes() refuses.
    [[nodiscard]] std::expected<ArrayRange, RefError> arrayRange(Ref const& array,
                                                                 uint32_t first,
                                                                 std::size_t byteCount) noexcept;

    /// Copies @p from to @p to, as large, one of them elements of @p elementBytes bytes in the heap and the
    /// other their little-endian bytes, polling as arrayReadBytes() says.
    /// @return Nothing; LimitExceeded when a poll stopped it.
    [[nodiscard]] std::expected<void, RefError> copyElementBytes(std::span<std::byte const> from,
                                                                 std::span<std::byte> to,
                                                                 uint32_t elementBytes) noexcept;

    /// @p value, of @p type, ready to store: its handle resolved and its type checked.
    [[nodiscard]] std::expected<Value, RefError> storable(Value const& value, ValueType const& type) noexcept;

    /// @p values as the host holds them: each object a handle in the innermost RootScope.
    /// @return Nothing; LimitExceeded past maxHostRoots.
    [[nodiscard]] std::expected<void, RefError> toHandles(std::span<Value> values);

    /// Whether a debugger's call is in progress (callForDebugger()).
    enum class DebuggerCall : uint8_t
    {
        None,
        InProgress,
    };

    /// Whether the exnrefs a call gives its caller stay valid.
    enum class GivenExceptions : uint8_t
    {
        Lent,    ///< Until the next collection: a debugger's (callForDebugger()).
        Escaped, ///< For the store's life (runtime::Store::markEscaped()): the embedder's.
    };

    /// call(), out of line, its spans by reference. By value, with the error returned in memory, the
    /// results span is the seventh word and passes on the stack, where the caller's compiler writes it as
    /// two words and copies it as one sixteen-byte load no store forwards to: a stall of every call
    /// (perf: ls_bad_status2.stli_other) that the inline call() leaves to the caller's own locals.
    /// @param function A function of this store.
    /// @param args Its arguments.
    /// @param results Receives its results.
    /// @return As call().
    [[nodiscard]] std::expected<void, CallError> callThrough(Function const& function,
                                                             std::span<Value const> const& args,
                                                             std::span<Value> const& results) noexcept;

    /// callThrough() where the store has a struct or array type (runtime::Store::hasObjectTypes()), so an
    /// argument may be a handle (D9): a paused collection is completed and every handle resolved before the
    /// entry, so that no collection runs between the resolution and the entry. Out of line and cold: a store
    /// without GC types never reaches it.
    /// @param exceptions Whether the exnrefs the caller is given are escaped.
    /// @return As callThrough().
    [[nodiscard]] std::expected<void, CallError> callWithObjects(Function const& function,
                                                                 std::span<Value const> args,
                                                                 std::span<Value> results,
                                                                 GivenExceptions exceptions) noexcept;

    /// Hands a returned call's @p results to the embedder: each exnref escaped, and, in a store with a struct
    /// or array type, each object a handle in the innermost RootScope (toHandles()). Out of line: a call
    /// whose results are numbers alone needs none of it.
    /// @param results The call's results.
    /// @param refusedGrowth The call's own first refused grows, for its error.
    /// @param exceptions Whether the exnrefs are escaped.
    /// @return Nothing; AllocationLimitExceeded past maxHostRoots.
    [[nodiscard]] std::expected<void, CallError> holdResults(std::span<Value> results,
                                                             GrowthRecord const& refusedGrowth,
                                                             GivenExceptions exceptions) noexcept;

    /// The error of a call that @p invoked describes as failed: the mismatch of a refused call, else how it
    /// ended (callError()).
    /// @param invoked The failed invocation's outcome.
    /// @param exceptions Whether the exnrefs in an exception's payload are escaped.
    /// @return The error.
    [[nodiscard]] CallError failedCall(runtime::InvocationResult const& invoked,
                                       GivenExceptions exceptions) noexcept;

    /// The host functions of the store, by implementation and type: empty while an instantiation or
    /// define() has reserved the entry and not yet added the function.
    using HostFunctions = std::map<std::pair<IHostFunction const*, FuncType>, std::optional<FuncAddr>>;

    /// A host function an instantiation or define() binds: its reserved entry and what to add.
    struct PendingHost
    {
        HostFunctions::iterator entry;           ///< Its entry; empty until it is added.
        FuncType type;                           ///< Its type, copied before the store changes.
        std::shared_ptr<IHostFunction> function; ///< Its implementation.
    };

    /// Reserves the entry of host function @p function under @p type: everything binding it allocates,
    /// done before the store changes. May throw std::bad_alloc.
    /// @return What to add, or the entry of the function added already.
    [[nodiscard]] PendingHost reserveHost(FuncType const& type,
                                          std::shared_ptr<IHostFunction> const& function);

    /// Adds @p pending's function, unless its entry holds it already.
    /// @return Its address; LimitExceeded of Types when its type is new and over the store's budget.
    [[nodiscard]] std::expected<FuncAddr, runtime::AllocationError> commitHost(PendingHost& pending) noexcept;

    /// The shared memories the store imported (Imports::define() of a SharedMemory), by memory: empty while
    /// an instantiation has reserved the entry and not yet imported it. A memory is imported once, however
    /// many instantiations bind it, as a host function is added once.
    using SharedImports = std::map<runtime::SharedLinearMemory const*, std::optional<MemAddr>>;

    /// A shared memory an instantiation binds: its reserved entry and the memory.
    struct PendingShared
    {
        SharedImports::iterator entry;                       ///< Its entry; empty until it is imported.
        std::shared_ptr<runtime::SharedLinearMemory> memory; ///< The memory; never null.
    };

    /// Imports @p pending's memory (runtime::Store::importSharedMemory()), unless its entry holds it already
    /// or the store holds it as one of its own instances' memories, whose address it then records.
    /// @return Its address; LimitExceeded of Memories, AllocationFailure of Guard, or HostMemoryExhausted.
    [[nodiscard]] std::expected<MemAddr, InstantiateError> commitShared(PendingShared& pending) noexcept;

    /// What every instantiation checks before it links: @p module is of the store's engine
    /// (EngineMismatch), and its code has the observer-only poll sites the store's poll observer needs
    /// (ObserverPollsMissing).
    /// @param module The module.
    /// @return Nothing; or the first refusal.
    [[nodiscard]] std::expected<void, InstantiateError> checkInstantiable(
        Module const& module) const noexcept;

    /// Drops every reserved entry whose function was not added, or whose shared memory was not imported:
    /// what a refused instantiation or define() leaves behind otherwise.
    void discardReservations() noexcept;

    /// Drops the shared memories imported from @p firstMemory on, and their entries: what an instantiation
    /// refused before it changed the store otherwise leaves imported. They are the store's trailing memories,
    /// as nothing is added to it between their import and the refusal.
    /// @param firstMemory The store's memory count before the instantiation imported any.
    void releaseSharedImports(MemAddr firstMemory) noexcept;

    /// What an instantiation adds to the store before it links: the host functions and the shared memories
    /// its imports bind, each with the index of its extern, which receives its address.
    struct PendingImports
    {
        std::vector<std::pair<std::size_t, PendingHost>> hosts;    ///< The host functions to add.
        std::vector<std::pair<std::size_t, PendingShared>> shared; ///< The shared memories to import.
    };

    /// Instantiates @p module with @p externs, once every allocation before the store changes is done.
    /// @param pending What to add first; each extern it names receives its address.
    [[nodiscard]] std::expected<Instance, InstantiateError> link(Module const& module,
                                                                 std::vector<runtime::ExternValue> externs,
                                                                 PendingImports pending) noexcept;

    /// The handle of the memory at @p address, of its sharing.
    [[nodiscard]] Memory memoryHandle(MemAddr address) const noexcept;

    /// The address of @p memory, if its bytes may be a span: what memoryRange(), memoryView() and
    /// memoryBytes() check first.
    /// @return The address; ForeignHandle for a memory of another store, Shared for a shared one.
    [[nodiscard]] std::expected<MemAddr, MemoryAccessError> unsharedAddress(
        Memory const& memory) const noexcept;

    /// What every handle of the store keeps of it: the store and its alive-token.
    [[nodiscard]] detail::StoreLink handleLink() const noexcept
    {
        return detail::StoreLink { *this, _alive };
    }

    /// The store that made @p value. Precondition (checked, aborting): it is alive.
    [[nodiscard]] static Store const& ownerOf(Extern const& value) noexcept;

    /// The kind and address of the entity @p value names, in its store.
    [[nodiscard]] static runtime::ExternValue externValueOf(Extern const& value) noexcept;

    /// The type of the entity @p value names, as the store holds it now: what an Imports definition of
    /// it snapshots. May throw std::bad_alloc.
    [[nodiscard]] Imports::EntityType entityTypeOf(runtime::ExternValue value) const;

    /// Whether the host may define a function of @p type: the check define() reports as InvalidType,
    /// which Imports::define() of a host function requires.
    /// @return Nothing, or InvalidType of the first param or result type it may not define.
    [[nodiscard]] static std::expected<void, DefineError> checkHostFunctionType(
        FuncType const& type) noexcept;

    /// The handle of the entity @p value names.
    [[nodiscard]] Extern externOf(runtime::ExternValue value) const noexcept;

    /// Whether @p value is of @p type in this store, as runtime::checkValues() checks a value crossing
    /// the host boundary.
    /// @return Nothing, or the mismatch.
    [[nodiscard]] std::expected<void, ValueMismatch> checkValue(Value const& value,
                                                                ValueType const& type) const noexcept;

    /// How a typed call reaches @p function, of this store; null where Store::call()'s path alone does.
    [[nodiscard]] execution::TypedTarget const* typedTarget(Function const& function);

    /// Ends a typed call that @p lane did not settle (execution::TypedLane::abandon()).
    /// @return How it failed; none where it returned after all.
    [[nodiscard]] std::optional<CallError> abandonTypedCall(execution::TypedLane& lane) noexcept;

    /// What a call ended with, as the embedder is told: an exception copied out of the store, the
    /// exnrefs in its payload escaped.
    /// @param abrupt How the call ended.
    /// @param refusedGrowth The call's own first refused grows.
    /// @param exceptions Whether those exnrefs are escaped.
    /// @return The error.
    [[nodiscard]] CallError callError(Abrupt const& abrupt,
                                      GrowthRecord const& refusedGrowth,
                                      GivenExceptions exceptions) noexcept;

    /// The constructor's store, its collector built by @p collector rather than its engine's
    /// (EngineConfig::collector): what a test makes a store under the stress collector with
    /// (testing::RuntimeAccess::storeWithCollector()).
    Store(Engine const& engine,
          IMemoryAllocator& allocator,
          StoreOptions const& options,
          CollectorFactory collector);

    /// Detaches a store's debugger (DebuggerLease).
    struct DebuggerDetacher
    {
        /// @param debugger The debugger, attached to the store; not null.
        void operator()(debug::Debugger* debugger) const noexcept;
    };

    /// A store's debugger, attached for as long as this lives; null for none.
    using DebuggerLease = std::unique_ptr<debug::Debugger, DebuggerDetacher>;

    /// What a store has of its debugger.
    struct AttachedDebugger
    {
        DebuggerLease lease;                 ///< The debugger; null for none.
        runtime::IDebugHook* hook = nullptr; ///< What its engine tells it; null for none.
    };

    /// Attaches the debugger @p options names, if any, for a store of @p engine.
    /// @return It; or DebugCodeMissing, DebuggerWithObserver or DebuggerInUse.
    [[nodiscard]] static std::expected<AttachedDebugger, StoreError> attachDebugger(
        Engine const& engine, StoreOptions const& options) noexcept;

    /// attachDebugger(), which must succeed (checked): the constructor's, which has no refusal to return.
    [[nodiscard]] static AttachedDebugger requiredDebugger(Engine const& engine,
                                                           StoreOptions const& options) noexcept;

    /// A store whose executor @p executor is, and whose dispatch rows @p dispatchRows are (none where its
    /// engine keeps none, runtime::DispatchRows), with @p debugger attached: what create() and the
    /// constructors make.
    Store(Engine const& engine,
          IMemoryAllocator& allocator,
          StoreOptions const& options,
          std::shared_ptr<execution::IStackBounds const> stackBounds,
          std::unique_ptr<runtime::ICodeExecutor> executor,
          std::optional<runtime::DispatchRowTable> dispatchRows,
          CollectorFactory collector,
          AttachedDebugger debugger);

    EngineIdentity _identity;           ///< The identity of the engine it was made for.
    std::shared_ptr<StoreId const> _id; ///< Its identity; shared with the Imports that name it.
    /// What its waits park through when neither StoreOptions::waitEnvironment nor _futexWaitEnvironment is
    /// set: slices of its engine's EngineConfig::waitInterruptSlice, held inline, so a store that never waits
    /// allocates nothing and calls no system for it. Declared before _runtime, which refers to it.
    runtime::SystemWaitEnvironment _slicedWaitEnvironment;
    /// What its waits park through unless StoreOptions::waitEnvironment names another, where its engine's
    /// features include Threads and the host has the futex row (runtime::SystemWaitEnvironment::
    /// futexForOneStore()); null otherwise. Declared before _runtime, which refers to it.
    std::unique_ptr<runtime::SystemWaitEnvironment> _futexWaitEnvironment;
    /// Reserves its shared memories: its engine's (Engine::sharedMemoryAllocator()), held so that it outlives
    /// the store whatever becomes of the engine. Declared before _runtime, which refers to it.
    std::shared_ptr<runtime::ISharedMemoryAllocator> _sharedAllocator;
    /// Its tag in its handles (D9), leased for its life. Declared before _runtime, which is made with it.
    detail::StoreTagLease _tag;
    /// Its debugger. Declared before _runtime, whose instances read the debugger's state.
    DebuggerLease _debugger;
    IDebuggerStops* _debuggerStops; ///< StoreOptions::debuggerStops.
    DebuggerCall _debuggerCall = DebuggerCall::None;
    runtime::Store _runtime; ///< The store proper.
    /// Where its threads' stacks end, which its executor refers to: its engine's, else the system's.
    std::shared_ptr<execution::IStackBounds const> _stackBounds;
    std::unique_ptr<runtime::ICodeExecutor> _executor; ///< Runs its code: one per store.

    HostFunctions _hostFunctions; ///< The host functions added so far, by implementation and type.
    SharedImports _sharedImports; ///< The shared memories imported so far.

    /// The alive-token its handles and instances keep a weak reference to: declared last, so that it
    /// is destroyed first, and anything torn down after it already sees the store as gone.
    std::shared_ptr<void> _alive;
};

// Inline: every direct component call opens one (Task 23b).
inline BoundInvocationScope Store::openBoundInvocation([[maybe_unused]] BoundInvocationKey key) noexcept
{
    return BoundInvocationScope { _runtime };
}

/// An instance of a module in a store: a handle, cheap to copy.
///
/// It keeps its store's alive-token: once the store is destroyed, every operation of the instance
/// reports it (StoreDeleted) and reads nothing, and its by-name lookups find nothing. A deleted store
/// names no export.
///
/// Calls into it are re-entrant: a host function may call() back into this or another instance of the
/// store, from within the call that called it.
class Instance
{
  public:
    /// Its exported function @p name.
    /// @param name The export's name.
    /// @return The function; nothing when it exports no function of that name, or its store is gone.
    [[nodiscard]] std::optional<Function> function(std::string_view name) const noexcept;

    /// Its exported memory @p name.
    /// @param name The export's name.
    /// @return The memory; nothing when it exports no memory of that name, or its store is gone.
    [[nodiscard]] std::optional<Memory> memory(std::string_view name) const noexcept;

    /// Its exported shared memory @p name: the memory itself, which outlives the store, to read and write
    /// through the shared primitives, or to bind to another store's import (Imports::define()).
    /// @param name The export's name.
    /// @return The memory; nothing when it exports no shared memory of that name, or its store is gone.
    [[nodiscard]] std::optional<SharedMemory> sharedMemory(std::string_view name) const noexcept;

    /// Its exported global @p name.
    /// @param name The export's name.
    /// @return The global; nothing when it exports no global of that name, or its store is gone.
    [[nodiscard]] std::optional<Global> global(std::string_view name) const noexcept;

    /// Its exported table @p name.
    /// @param name The export's name.
    /// @return The table; nothing when it exports no table of that name, or its store is gone.
    [[nodiscard]] std::optional<Table> table(std::string_view name) const noexcept;

    /// Its exported tag @p name, whose address() an UncaughtException's tag compares with.
    /// @param name The export's name.
    /// @return The tag; nothing when it exports no tag of that name, or its store is gone.
    [[nodiscard]] std::optional<Tag> tag(std::string_view name) const noexcept;

    /// Its export at @p index, in the module's export order (Module::exports()), whatever its kind.
    /// @param index The export's index.
    /// @return The entity, as the alternative of its kind; OutOfRange for an index not below the number
    ///         of exports, StoreDeleted when its store is gone.
    [[nodiscard]] std::expected<Extern, ExportAccessError> exportAt(uint32_t index) const noexcept;

    /// Its exported function @p name as a C++ function of @p Signature (Store::typed()).
    /// @param name The export's name.
    /// @return The typed call; StoreDeleted when its store is gone, NotExported when it exports no function
    /// of that
    ///         name, SignatureMismatch as Store::typed() says it.
    /// @throws std::bad_alloc As Store::typed().
    template <typename Signature>
    [[nodiscard]] std::expected<TypedCall<Signature>, TypedCallError> typed(std::string_view name) const;

    /// Calls @p function, as Store::call() does once the instance's store is found alive. A poll observer
    /// must not call it (runtime::IPollObserver, checked): an invocation re-enters the guest.
    ///
    /// Exnrefs among the results are escaped, valid for the store's life. noexcept: the call changes
    /// the store, so running out of memory midway terminates (see Store).
    /// @param function A function of this instance's store.
    /// @param args Its arguments, of its params' types.
    /// @param results Receives its results; one slot per result.
    /// @return Nothing, or how it failed: StoreDeleted, reading nothing, when the instance's store is
    ///         gone; ForeignHandle, without entering the guest, for a function of another store;
    ///         ArgumentMismatch, without entering the guest, when @p args are not of its params' types or
    ///         @p results has the wrong size; or how the call ended (CallError).
    [[nodiscard]] std::expected<void, CallError> call(Function const& function,
                                                      std::span<Value const> args,
                                                      std::span<Value> results) const noexcept
    {
        return callThrough(function, args, results);
    }

    /// A view of @p size bytes of @p memory from @p address, valid until the memory grows or the next call
    /// into the store, either of which may move it. A writable view: a poll observer must not take it
    /// (runtime::IPollObserver, checked); the store's const memoryRange() is the read-only one.
    /// @param memory A memory of this instance's store; Store::memoryRange() reaches one without an
    ///               instance.
    /// @param address The first byte's address.
    /// @param size The number of bytes; 0 views nothing, at any address.
    /// @return The view; OutOfBounds when a byte of it lies outside the memory, ForeignHandle for a
    ///         memory of another store, StoreDeleted when the instance's store is gone.
    [[nodiscard]] std::expected<std::span<std::byte>, MemoryAccessError> memoryRange(
        Memory const& memory, uint64_t address, uint64_t size) const noexcept;

    /// The current size of @p memory, which a call into the store may grow.
    /// @param memory A memory of this instance's store; Store::memorySize() reaches one without an
    ///               instance.
    /// @return Its size in pages and in bytes; ForeignHandle for a memory of another store, StoreDeleted
    ///         when the instance's store is gone.
    [[nodiscard]] std::expected<MemorySize, MemoryAccessError> memorySize(
        Memory const& memory) const noexcept;

  private:
    friend class Store;
    friend class Imports;
    friend struct testing::RuntimeAccess;

    /// call(), out of line, its spans by reference, as Store::callThrough() takes them, and for its reason.
    /// @param function A function of this instance's store.
    /// @param args Its arguments.
    /// @param results Receives its results.
    /// @return As call().
    [[nodiscard]] std::expected<void, CallError> callThrough(Function const& function,
                                                             std::span<Value const> const& args,
                                                             std::span<Value> const& results) const noexcept;

    /// The instance at @p address of @p store.
    Instance(Store& store, uint32_t address) noexcept;

    /// Whether its store is still alive: whether the store's alive-token has not expired.
    [[nodiscard]] bool isAlive() const noexcept { return !_alive.expired(); }

    /// Its export @p name, when it is of @p kind and its store is alive.
    [[nodiscard]] std::optional<runtime::ExternValue> exported(std::string_view name,
                                                               ExternKind kind) const noexcept;

    Store* _store;              ///< The store it lives in; never null, valid while it is alive.
    uint32_t _address;          ///< Its module instance's address in that store.
    std::weak_ptr<void> _alive; ///< The store's alive-token; expired once the store is destroyed.
};

} // namespace isoline::api
