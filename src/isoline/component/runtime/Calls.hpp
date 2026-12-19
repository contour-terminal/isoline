// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Inline.hpp>
#include <isoline/api/Extern.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/component/canonical/GuestMemory.hpp>
#include <isoline/component/canonical/Layout.hpp>
#include <isoline/component/canonical/LiftLower.hpp>
#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/runtime/CallSides.hpp>
#include <isoline/component/runtime/ComponentStore.hpp>
#include <isoline/component/runtime/PassedValues.hpp>
#include <isoline/component/runtime/Resources.hpp>
#include <isoline/component/runtime/Scheduler.hpp>
#include <isoline/component/runtime/Threads.hpp>
#include <isoline/component/types/TypeArena.hpp>

namespace isoline::component::runtime
{
class DirectCall;
class ComponentStore;
} // namespace isoline::component::runtime

namespace isoline::component::api
{
class Component;
} // namespace isoline::component::api

namespace isoline::api
{

/// The component runtime's access to what the core API keeps for it alone (declared in api/Store.hpp): its
/// members are private, so only runtime::DirectCall, whose caller checked the store is alive, makes a key to
/// a bound invocation; only runtime::ComponentStore, which binds the imports its plans prove forwarded, a key
/// to Store::bindForwarder(); and only those two read a module's code: api::Component plans the forwarding
/// from it, and runtime::ComponentStore asks whether it has a start function.
struct ComponentRuntimeAccess
{
  private:
    friend class isoline::component::runtime::DirectCall;
    friend class isoline::component::runtime::ComponentStore;
    friend class isoline::component::api::Component;

    /// A key to Store::openBoundInvocation(), for a direct call's scope (runtime::DirectCall).
    /// @return The key.
    [[nodiscard]] static BoundInvocationKey boundInvocationKey() noexcept { return {}; }

    /// A key to Store::bindForwarder(), for a plan's forwarded imports (runtime::ComponentStore).
    /// @return The key.
    [[nodiscard]] static ForwarderKey forwarderKey() noexcept { return {}; }

    /// A key to Store::resumeFiber(), for a store's scheduler (runtime::ComponentStore).
    /// @return The key.
    [[nodiscard]] static ExecutionContextKey executionContextKey() noexcept { return {}; }

    /// A key to the Store constructor that takes a collector, for a core store under the collector its tests
    /// chose (runtime::ComponentStore, CoreCollector).
    /// @return The key.
    [[nodiscard]] static CollectorKey collectorKey() noexcept { return {}; }

    /// The decoded module @p module was loaded from: the code a plan's forwarding is read from (Component),
    /// and whether it has a start function (runtime::ComponentStore).
    /// @param module The module.
    /// @return Its decoded module, valid while any copy of @p module lives.
    [[nodiscard]] static isoline::binary::Module const& binaryOf(Module const& module) noexcept;
};

} // namespace isoline::api

namespace isoline::component::runtime
{

class AsyncLowerSubtask;

/// A non-owning reference to a callable: what canonLift() calls back, for the one call it runs. It binds
/// only to an lvalue, so it never outlives a temporary.
template <typename Signature>
class CallbackRef;

/// A non-owning reference to a callable returning @p R from @p Args.
template <typename R, typename... Args>
class CallbackRef<R(Args...)>
{
  public:
    /// Refers to @p callable, which must outlive the reference.
    /// @param callable The callable.
    template <typename F>
        requires(!std::is_same_v<std::remove_cvref_t<F>, CallbackRef>
                 && std::is_invocable_r_v<R, F&, Args...>)
    CallbackRef(F& callable) noexcept:
        _object { std::addressof(callable) }, _call { [](void* object, Args... args) -> R {
            return std::invoke(*static_cast<F*>(object), std::forward<Args>(args)...);
        } }
    {
    }

    /// Calls the callable.
    R operator()(Args... args) const { return _call(_object, std::forward<Args>(args)...); }

  private:
    void* _object;
    R (*_call)(void*, Args...);
};

/// definitions.py's on_start: supplies the arguments, one root per parameter of the callee's type.
using OnStart = CallbackRef<std::expected<PassedValues, CallError>()>;

/// definitions.py's on_resolve: takes the results, one root per result of the callee's type, lifted in
/// the callee's arena; it runs before `post-return`. One that keeps them past the call keeps the
/// PassedValues, and takes the values once the call succeeded: the call may still fail after it, and then
/// nobody has them.
using OnResolve = CallbackRef<std::expected<void, CallError>(PassedValues)>;

/// Calls a lifted function through the canonical ABI (definitions.py's canon_lift) for a caller that waits
/// for it: the embedder, a host function, or a resource destructor's drop.
///
/// A call that does not runsInline() runs through liftCall() with @p onStart and @p onResolve as its caller,
/// and is waited for: on the host's stack, an async-typed callee by the store's top-level loop
/// (Scheduler::runUntil(), reconciliation item 10), which traps Deadlock when no thread is ready before it
/// resolves; on a component thread, by waiting on its fiber. Every failure locks the store down. The rest
/// of this describes the inline call.
///
/// It refuses a locked-down store first (CannotEnter, no guest code runs). In one InvocationScope, so
/// that argument `realloc`s, the callee and `post-return` share one step budget and one GrowthRecord, it
/// starts a Task, asks @p onStart for the arguments, lowers them into the callee (its `realloc` with
/// `may_leave` cleared; arguments and results the other side never takes give their owns back to their
/// holder, PassedValues), destroys owned arguments,
/// calls the core function, lifts the results, ends the task (BorrowOutstanding while a borrow lent to it is
/// held), hands the results to @p onResolve, then runs `post-return` with `may_leave` cleared. After the
/// callee, every `realloc` and the `post-return` it re-checks the store: locked down (a host swallowed a
/// nested trap) is CannotEnter, even after success. Every failure locks the store down. The host running out
/// of memory (std::bad_alloc from a lift, a lower or a ValueBuilder) terminates the process, as a core call's
/// does (api::Store).
/// @param store The store.
/// @param function The function, of @p store.
/// @param onStart Supplies the arguments.
/// @param onResolve Takes the results.
/// @return Nothing, or the trap or host failure the call ended in.
[[nodiscard]] std::expected<void, CallError> canonLift(ComponentStore& store,
                                                       LiftedFunction const& function,
                                                       OnStart onStart,
                                                       OnResolve onResolve) noexcept;

/// Whether a call of @p function runs inline, on its caller's stack, with no thread of its own (P12 D2): a
/// synchronous function, lifted without `async`, of an instance that cannot block. Every other call runs
/// on a component thread (liftCall()).
/// @param store The store.
/// @param function The function, of @p store.
/// @return Whether it runs inline.
[[nodiscard]] bool runsInline(ComponentStore& store, LiftedFunction const& function) noexcept;

/// Calls a lifted function as the caller @p caller asks (definitions.py's canon_lift, 2056-2125): the
/// asynchronous half's entry, which async lowers, sync lowers of a callee that may block, and canonLift()
/// share. Locked down: CannotEnter. A call that runsInline() runs at once, as canonLift() runs it. Any
/// other starts a Task, which ends with its last thread, tells @p caller (ITaskCaller::callBegun()), and
/// makes its implicit thread, which it resumes: the thread enters (backpressure, the exclusive lock, the
/// instance's thread table), takes the arguments from @p caller (Task::start()), lowers them, and calls the
/// core function: synchronously (then returns the results through Task::returnResult() and runs
/// `post-return`) or stackful, on a fiber the thread keeps, or in the callback loop, each core call on a
/// worker fiber the thread gives back where the loop waits (D1, reconciliation item 14). For a sync-typed
/// callee it then runs the callee instance's ready threads until the task resolves (D10's sync-callee
/// loop), BlockSync when none is ready; an async-typed callee's caller waits as it may.
/// @param store The store.
/// @param function The function, of @p store.
/// @param caller Who made the call: what the task reports to, until it resolves or detachCaller(); told the
///        task before the callee runs.
/// @return The task's cancel handle; or the trap or host failure the call, its thread or a thread its loop
///         ran ended in. Locking the store down is the caller's.
[[nodiscard]] std::expected<CancelHandle, CallError> liftCall(ComponentStore& store,
                                                              LiftedFunction const& function,
                                                              ITaskCaller& caller) noexcept;

/// Starts an asynchronous host callee for the caller @p caller (P12 D11), as liftCall() calls a lifted
/// function. Locked down: CannotEnter. It opens the call's record first (LiveValueBytes when the store's
/// budget refuses it, the caller not asked for its arguments and the host not called), tells @p caller the
/// call began (ITaskCaller::callBegun()), takes the arguments from it and starts the host. What the host
/// settled by the time it returned is delivered before this returns; anything later, by the store's loops.
/// @param store The store.
/// @param callee The host's function.
/// @param resultSide The types the results are built in: the caller's.
/// @param resultType The caller's view of the function's type.
/// @param caller Who made the call: what it reports to, until it resolves or detachCaller().
/// @return The call's handle; or the trap or host failure it ended in. Locking the store down is the
///         caller's.
[[nodiscard]] std::expected<CancelHandle, CallError> startHostCall(
    ComponentStore& store,
    std::shared_ptr<IAsyncHostCallee> const& callee,
    InstanceSide const& resultSide,
    types::FunctionTypeId resultType,
    ITaskCaller& caller) noexcept;

/// The results a host function's @p produce builds, checked of their types and by @p callee
/// (IHostFunctionPolicy::checkResults()), which takes their owns from the host.
/// @param store The store, re-checked after @p produce, which is host code.
/// @param callee The host function.
/// @param side The types they are built in.
/// @param type The caller's view of the function's type.
/// @param produce Builds them.
/// @return They, the host's until delivered; or the host's failure, or LiveValueBytes.
[[nodiscard]] std::expected<PassedValues, CallError> hostResults(
    ComponentStore& store,
    IHostFunctionPolicy& callee,
    InstanceSide const& side,
    types::FunctionTypeId type,
    CallbackRef<std::expected<void, isoline::api::HostFailure>(canonical::ValueBuilder&)> produce);

/// Tells the call @p handle names that its caller goes: it is resolved by nobody then, and nothing of its
/// caller is read again. Nothing for a call that ended.
/// @param store The store.
/// @param handle The call's handle.
void detachCaller(ComponentStore& store, CancelHandle handle) noexcept;

/// Requests the cancellation of the call @p handle names. An asynchronous host call's callback
/// (HostCompletion::onCancel()) runs now, and what the host settled the call with by then is delivered. For a
/// lifted callee (definitions.py's Task.request_cancellation,
/// 467-476): a task not yet started (waiting to enter its instance) has its implicit thread resumed at once,
/// which delivers the cancellation and resolves it cancelled; a started one keeps the cancellation pending,
/// and its implicit thread is resumed only when it blocks cancellable and is ready, which only the callback
/// loop's YIELD and WAIT do: a stackful thread is never cancellable, and learns of no cancellation. A task
/// that resolved or ended already, or had a cancellation requested before, is left as it is.
/// @param store The store.
/// @param handle The callee's cancel handle.
/// @return Nothing; or the failure of a thread the resume ran (its resolution's included).
[[nodiscard]] std::expected<void, CallError> requestCancellation(ComponentStore& store,
                                                                 CancelHandle handle) noexcept;

/// lift_flat_values out of a guest, @p types from the core values @p flat: the one way values leave a guest's
/// table. The owns among them are the result's to deliver or give back; those lifted before a failure go back
/// to the guest at once (ComponentStore::undeliver()).
/// @param store The store.
/// @param context The guest's side, over @p handles.
/// @param handles The guest's handle operations.
/// @param types The types lifted.
/// @param flat Their flat values, or a pointer to them past @p maxFlat.
/// @param maxFlat The most core values that pass flat.
/// @param content The handles the types may hold.
/// @return The values; or the trap the lift ended in.
[[nodiscard]] std::expected<PassedValues, CallError> liftFromGuest(ComponentStore& store,
                                                                   canonical::LiftContext& context,
                                                                   ResourceOperations& handles,
                                                                   std::span<types::TypeId const> types,
                                                                   std::span<isoline::api::Value const> flat,
                                                                   uint32_t maxFlat,
                                                                   types::HandleContent content);

/// The core values of a direct call, which its caller owns, sized by its plan: as many arguments as the
/// callee's core function takes, and as many results as it returns.
struct DirectValues
{
    std::span<isoline::api::Value> args;    ///< The core arguments, which the lowering fills.
    std::span<isoline::api::Value> results; ///< The core results, which the lift reads.
};

/// Whether a call's values pass as flat core values, or in memory behind one pointer.
enum class Passing : uint8_t
{
    Flat,     ///< As their flattening.
    Indirect, ///< In memory, as a tuple one i32 points at: more than MaxFlatParams or MaxFlatResults.
};

/// Whether a call keeps a Task (definitions.py's one per call) for what may observe it.
enum class NeedsTask : uint8_t
{
    No,  ///< Nothing can observe it: the call pushes none (Task 23b).
    Yes, ///< A borrow may be lent to it, a handle may name it, or a built-in may ask for it.
};

/// Whether a call of a function of @p type keeps a Task, decided from its type and the built-ins: one is
/// observed only through a handle (a borrow lent to the task, which its resolve checks; a borrow handle
/// naming it, which resource.drop finds it by) or a built-in that asks for the current task, which only an
/// async call may reach (P12's task.return, context.get and context.set, and backpressure).
/// @param type The function's type.
/// @return Yes for a type that holds a handle or is async, else No.
[[nodiscard]] NeedsTask needsTaskOf(types::FunctionTypeInfo const& type) noexcept;

/// Whether a lifted function's `post-return` runs once its results are lifted.
enum class PostReturn : uint8_t
{
    None, ///< It has none.
    Runs, ///< It has one, which runs.
};

/// The plan of a direct call (D7's typed route, Task 23b): one row per bound function, decided once at
/// bind from its type and canonical options, which each call checks and nothing else. Only directPlanOf()
/// (ComponentInstance::planDirect()) makes one, and nothing changes it after: a call trusts each field (a
/// `post-return` it runs, the instance whose `may_leave` it clears) without checking it again.
class DirectPlan
{
  public:
    /// An empty plan, of no function: a direct call with it is refused (ForeignFunction, StoreDeleted) or a
    /// contract violation (checked), never run.
    DirectPlan() noexcept = default;

    /// The function it is the plan of, in the store its plan was made in: what each call checks it is
    /// given with (ComponentInstance::callDirect()), and what it calls without looking it up again.
    [[nodiscard]] LiftedFunction const* function() const noexcept { return _function; }
    /// @return The store the function belongs to.
    [[nodiscard]] ComponentStore const* store() const noexcept { return _store; }
    /// @return The function's number there, which identifies it.
    [[nodiscard]] LiftedRef lifted() const noexcept { return _lifted; }
    /// The state of the function's instance, whose `may_leave` `post-return` clears: the store keeps every
    /// instance's state where it is for as long as it lives.
    [[nodiscard]] ComponentInstanceState* instance() const noexcept { return _instance; }
    /// Where the callee's memory's bytes are read from, when its options give one: a call renews its view
    /// from it with no look-up.
    [[nodiscard]] isoline::api::MemoryBytes const* memory() const noexcept
    {
        return _memory ? &*_memory : nullptr;
    }
    /// @return The core arguments: flattened, or one pointer.
    [[nodiscard]] uint32_t params() const noexcept { return _params; }
    /// @return The core results: flattened, one pointer, or none.
    [[nodiscard]] uint32_t results() const noexcept { return _results; }
    /// @return How the parameters pass.
    [[nodiscard]] Passing parameters() const noexcept { return _parameters; }
    /// @return How the result passes back.
    [[nodiscard]] Passing result() const noexcept { return _result; }
    /// @return Whether `post-return` runs.
    [[nodiscard]] PostReturn postReturn() const noexcept { return _postReturn; }
    /// Whether the call keeps a Task (needsTaskOf()): the proof that it may push none travels with the plan.
    [[nodiscard]] NeedsTask needsTask() const noexcept { return _needsTask; }

  private:
    friend std::optional<DirectPlan> directPlanOf(ComponentStore& store,
                                                  LiftedRef function,
                                                  canonical::CoreSignature const& signature);

    LiftedFunction const* _function = nullptr;
    ComponentStore const* _store = nullptr;
    LiftedRef _lifted {};
    ComponentInstanceState* _instance = nullptr;
    std::optional<isoline::api::MemoryBytes> _memory {};
    uint32_t _params = 0;
    uint32_t _results = 0;
    Passing _parameters = Passing::Flat;
    Passing _result = Passing::Flat;
    PostReturn _postReturn = PostReturn::None;
    NeedsTask _needsTask = NeedsTask::Yes;
};

/// The plan of a direct call of @p function, whose core signature its caller computed as @p signature
/// from its own types: none for a function whose type holds a handle, whose owns and borrows only the
/// canonical::Values route tracks, and none for one lifted with a 64-bit memory, which the typed ABI does
/// not lay out (P12 D16).
/// @param store The store.
/// @param function A lifted function of @p store.
/// @param signature The caller's flattening of it (checked: equal to the function's).
/// @return The plan, or none.
/// @throws std::bad_alloc When the function's flattening cannot be stored.
[[nodiscard]] std::optional<DirectPlan> directPlanOf(ComponentStore& store,
                                                     LiftedRef function,
                                                     canonical::CoreSignature const& signature);

/// Calls any component function: canonLift() for a lifted one; for a host one, its IHostCallee with the
/// arguments as @p onStart supplies them and results built in @p resultSide's types; for an asynchronous host
/// one, startHostCall(), and then the wait for it as canonLift() waits for an async-typed callee.
/// @param store The store.
/// @param function The function.
/// @param resultSide The types the results are built in, for a host function: the caller's.
/// @param resultType The caller's view of the function's type, for a host function.
/// @param onStart Supplies the arguments.
/// @param onResolve Takes the results.
/// @return Nothing, or how the call failed; the store is locked down then. As canonLift(), the host
///         running out of memory terminates the process.
[[nodiscard]] std::expected<void, CallError> callComponentFunction(ComponentStore& store,
                                                                   ComponentFunction const& function,
                                                                   InstanceSide const& resultSide,
                                                                   types::FunctionTypeId resultType,
                                                                   OnStart onStart,
                                                                   OnResolve onResolve) noexcept;

/// Clears an instance's `may_leave` while it lives (definitions.py's realloc and post-return), and
/// restores what it was, so a nested clearing never sets it where an outer one cleared it.
class MayLeaveCleared
{
  public:
    explicit MayLeaveCleared(ComponentInstanceState& state) noexcept:
        _state { &state }, _previous { std::exchange(state.mayLeave, MayLeave::No) }
    {
    }
    MayLeaveCleared(MayLeaveCleared const&) = delete;
    MayLeaveCleared& operator=(MayLeaveCleared const&) = delete;
    MayLeaveCleared(MayLeaveCleared&&) = delete;
    MayLeaveCleared& operator=(MayLeaveCleared&&) = delete;
    ~MayLeaveCleared() { _state->mayLeave = _previous; }

  private:
    ComponentInstanceState* _state;
    MayLeave _previous;
};

/// Whether a GuestMemory's accesses go through a view of the whole memory (Task 23b).
enum class MemoryViewing : uint8_t
{
    /// Each access looks the memory up: a canonical::Values call's, where guest code runs between its
    /// lowering and its lift with no point that drops a view.
    None,
    /// A direct call's: the first access after guest code looks the memory up once and keeps the view,
    /// which every `realloc` renews and the call drops after its callee or its host body
    /// (IGuestMemoryAccess::dropView()).
    Whole,
};

/// An instance's linear memory and `realloc` reached through its store (A2, R4): every access copies,
/// bounds-checked against the memory's size at that moment, and `realloc` runs with the instance's
/// `may_leave` cleared, the store re-checked after it.
class GuestMemory final: public canonical::IGuestMemoryAccess
{
  public:
    /// @param store The store holding the memory; outlives this.
    /// @param memory The memory; outlives this, as the canonical options holding it do.
    /// @param realloc The instance's `realloc`, if its options give one; outlives this.
    /// @param pointer The memory's pointer type, which `realloc` takes and returns.
    /// @param instance The state of the component instance whose `may_leave` the `realloc` clears; outlives
    ///        this, as the store keeps it.
    /// @param viewing Whether its accesses go through a view of the whole memory (a direct call's).
    /// @param bytes Where a view is renewed from, the store's memoryBytes() of @p memory, which a direct
    ///        call's plan holds and which outlives this; null to look the memory up at each renewal.
    GuestMemory(ComponentStore& store,
                isoline::api::Memory const& memory,
                std::optional<isoline::api::Function> const& realloc,
                canonical::PointerType pointer,
                ComponentInstanceState& instance,
                MemoryViewing viewing,
                isoline::api::MemoryBytes const* bytes = nullptr) noexcept:
        _store { &store },
        _memory { &memory },
        _realloc { &realloc },
        _pointer { pointer },
        _instance { &instance },
        _viewing { viewing },
        _bytes { bytes }
    {
    }

    /// @return As IGuestMemoryAccess::reallocate(); CannotLeave from its own check is the callee's
    ///         (a lowered import it calls), and CannotEnter when the store locked down meanwhile. A view
    ///         is renewed after it, as the write that follows a `realloc` needs one. In an instance that
    ///         reads its thread (ThreadUse::Reads) it runs under a task and seatless thread of its own
    ///         (TaskInProgress), so it traps Threads, calling nothing, when the instance's thread table
    ///         holds its limit.
    ///         Precondition (checked): the options gave a `realloc`, which validation requires wherever
    ///         one is called.
    [[nodiscard]] ISOLINE_HOT std::expected<uint64_t, canonical::Trap> reallocate(uint64_t old,
                                                                                  uint64_t oldSize,
                                                                                  uint64_t alignment,
                                                                                  uint64_t newSize) override;
    [[nodiscard]] std::expected<void, canonical::Trap> poll() override;

    /// Gives the accesses a view of the whole memory, when viewing and the memory is not empty: one look-up,
    /// or none with the plan's MemoryBytes, for a caller that knows accesses follow.
    void renewView() noexcept
    {
        if (_viewing != MemoryViewing::Whole)
            return;
        if (_bytes != nullptr)
        {
            auto const whole = _bytes->view();
            Require(whole.has_value()); // a direct call runs while its store lives
            view(*whole);
        }
        else
            renewViewFromStore();
    }

    /// The @p length bytes at @p address, when they lie in the memory and are not empty; else none. They stay
    /// valid until guest code runs or the memory grows.
    [[nodiscard]] std::span<std::byte> range(uint64_t address, std::size_t length);

  protected:
    [[nodiscard]] std::expected<void, canonical::Trap> readAccess(uint64_t address,
                                                                  std::span<std::byte> out) override;
    [[nodiscard]] std::expected<void, canonical::Trap> writeAccess(uint64_t address,
                                                                   std::span<std::byte const> bytes) override;
    [[nodiscard]] uint64_t sizeAccess() override;

  private:
    /// renewView() through the store's memoryView(), for a memory no plan holds the bytes of.
    void renewViewFromStore() noexcept;

    /// The trap a `realloc` that failed with @p error ends the lowering in: out of line, as reallocate()'s
    /// common case never reaches it.
    /// @throws std::bad_alloc When its message cannot be stored.
    [[nodiscard]] ISOLINE_COLD canonical::Trap failedRealloc(isoline::api::CallError const& error);

    /// reallocate() with @p args under a task and seatless thread of its own (TaskInProgress), for an
    /// instance that reads its thread (ThreadUse::Reads): out of line, so that reallocate()'s common case
    /// (ThreadUse::None) holds no task to begin and end. The task ends once the `realloc` returned, before
    /// reallocated().
    /// @return As reallocate(); or Threads, calling nothing, when the instance's thread table holds its
    /// limit.
    /// @throws std::bad_alloc When the task or the thread cannot be stored.
    [[nodiscard]] ISOLINE_COLD std::expected<uint64_t, canonical::Trap> reallocateInTask(
        std::span<isoline::api::Value const> args);

    /// Calls the `realloc` with @p args into @p result, with may_leave cleared, and drops the view, as the
    /// `realloc` may have grown and moved the memory, whether it returned or trapped.
    /// @return Nothing; or the trap it failed with.
    [[nodiscard]] ISOLINE_ALWAYS_INLINE inline std::expected<void, canonical::Trap> callRealloc(
        std::span<isoline::api::Value const> args, isoline::api::Value& result);

    /// What follows a `realloc` that returned @p result: the store re-checked, the view renewed.
    /// @return The block's address; or the trap the re-check failed with.
    [[nodiscard]] ISOLINE_ALWAYS_INLINE inline std::expected<uint64_t, canonical::Trap> reallocated(
        isoline::api::Value const& result);

    ComponentStore* _store;
    isoline::api::Memory const* _memory; ///< Referred to, not copied: a copy counts its link.
    std::optional<isoline::api::Function> const* _realloc; ///< As _memory.
    canonical::PointerType _pointer;                       ///< What `realloc` takes and returns.
    ComponentInstanceState* _instance;
    MemoryViewing _viewing;
    isoline::api::MemoryBytes const* _bytes; ///< Where views are renewed from; null to look it up.
};

/// The handle operations of a direct call, whose type holds no handle (directPlanOf(),
/// IHostCallee::directFor()), and so of a call that may push no Task: none of them is ever asked for, and
/// one asked for would observe a task the call does not have, a contract violation (checked).
class NoHandleOps final: public canonical::HandleOps
{
  public:
    [[nodiscard]] std::expected<canonical::ResourceValue, canonical::Trap> liftOwn(
        types::ResourceTypeId type, uint32_t index) noexcept override;
    [[nodiscard]] std::expected<canonical::ResourceValue, canonical::Trap> liftBorrow(
        types::ResourceTypeId type, uint32_t index) noexcept override;
    [[nodiscard]] std::expected<uint32_t, canonical::Trap> lowerOwn(
        types::ResourceTypeId type, canonical::ResourceValue value) noexcept override;
    [[nodiscard]] std::expected<uint32_t, canonical::Trap> lowerBorrow(
        types::ResourceTypeId type, canonical::ResourceValue value) noexcept override;
    [[nodiscard]] std::expected<canonical::EndValue, canonical::Trap> liftEnd(
        types::TypeArena const& arena, types::TypeId type, uint32_t index) noexcept override;
    [[nodiscard]] std::expected<uint32_t, canonical::Trap> lowerEnd(
        types::TypeArena const& arena, types::TypeId type, canonical::EndValue value) noexcept override;
};

/// One direct call in progress (D7's typed route), whose caller lowers the arguments and lifts the results
/// itself, between its steps and with no call through a function pointer: canonLift()'s invocation scope,
/// task (when its plan needs one), re-checks, `post-return` and lockdown, for the function of the plan.
/// canonLiftDirect() runs the steps in order.
class DirectCall
{
  public:
    /// Opens the invocation and counts the store's call. Precondition (its caller's, which
    /// ComponentInstance::callDirect() checks): the store is not locked down, and @p plan is of it.
    /// @param store The store; outlives the call.
    /// @param plan The plan of the function called (directPlanOf()); outlives the call.
    /// @throws std::bad_alloc When the task cannot be stored.
    ISOLINE_ALWAYS_INLINE DirectCall(ComponentStore& store, DirectPlan const& plan);
    DirectCall(DirectCall const&) = delete;
    DirectCall& operator=(DirectCall const&) = delete;
    DirectCall(DirectCall&&) = delete;
    DirectCall& operator=(DirectCall&&) = delete;
    ~DirectCall();

    /// Runs @p step, the caller's lowering or lifting, on the callee's side, the store marked as running
    /// caller code (CallerCode::Running) meanwhile: code that may not call into the store, whose memory
    /// the call holds a view of (ComponentStore::enterCall() checks).
    /// @param step `std::expected<void, CallError>(canonical::LiftContext&)`.
    /// @return What it returned.
    template <typename Step>
    [[nodiscard]] ISOLINE_ALWAYS_INLINE std::expected<void, CallError> runCallerCode(Step& step)
    {
        _store->setCallerCode(CallerCode::Running);
        auto ran = step(_context);
        _store->setCallerCode(CallerCode::Outside);
        return ran;
    }

    /// Calls the callee's core function with @p values, which the caller lowered (checked: as many each
    /// way as the plan says). Every host function of the store re-checks after its host returns, and every
    /// realloc after itself, so a core call that succeeded left the store as it found it.
    /// @return Nothing, or the trap or host failure it ended in.
    [[nodiscard]] ISOLINE_ALWAYS_INLINE std::expected<void, CallError> callCallee(DirectValues values);

    /// How the core call of the callee failed, for the caller: arguments the caller's lower wrote that are
    /// not of the plan's core types are the caller's ArgumentMismatch, which
    /// the core store refused before anything ran; anything else as fromCallError().
    [[nodiscard]] ISOLINE_COLD CallError calleeError(isoline::api::CallError const& error);

    /// Ends the call once its results are lifted: resolves the task, re-checks the store (the lift is the
    /// caller's code), and runs `post-return` with @p values, re-checking after it.
    /// @return Nothing, or the trap it ended in.
    [[nodiscard]] ISOLINE_ALWAYS_INLINE std::expected<void, CallError> finish(DirectValues values);

    /// Runs the call's steps in order: @p lower, the callee with @p values, @p lift and finish(), up to
    /// the first that fails. One straight run, each failure a branch away from it (Task 23b: the lines a
    /// call fetches, not only the instructions it runs, set its cycles).
    /// @return Nothing, or the first step's error.
    template <typename Lower, typename Lift>
    [[nodiscard]] ISOLINE_ALWAYS_INLINE std::expected<void, CallError> run(DirectValues values,
                                                                           Lower& lower,
                                                                           Lift& lift)
    {
        if (auto lowered = runCallerCode(lower); !lowered) [[unlikely]]
            return lowered;
        if (auto called = callCallee(values); !called) [[unlikely]]
            return called;
        if (auto lifted = runCallerCode(lift); !lifted) [[unlikely]]
            return lifted;
        return finish(values);
    }

    /// Locks the store down, as a failed canon_lift does.
    void lockDown() noexcept;

  private:
    /// The callee's memory, given a view of the whole of it, when its options give one.
    [[nodiscard]] GuestMemory* viewingMemory(ComponentStore& store, DirectPlan const& plan) noexcept;

    ComponentStore* _store;
    DirectPlan const* _plan;
    isoline::api::BoundInvocationScope _scope; ///< The store outlives the call.
    std::optional<TaskId> _task;
    NoHandleOps _handles {};
    std::optional<GuestMemory> _memory;
    canonical::LiftContext _context;
};

/// canonLift() for a caller that lowers the arguments and lifts the results itself, from and into its own
/// values, with no canonical::Values between (D7's typed route), calling @p lower and @p lift directly: the
/// steps of DirectCall, for the function of @p plan, whose type holds no handle, so that no own or borrow
/// crosses the call and no handle table is touched. Precondition (its caller's, which
/// ComponentInstance::callDirect() checks): the store is not locked down, and @p plan is of it. Neither
/// @p lower nor @p lift calls into the store (checked: DirectCall::runCallerCode()).
/// @param store The store.
/// @param plan The plan of the function called (directPlanOf()).
/// @param values Its core values (checked: as many each way as @p plan says).
/// @param lower Lowers the arguments into them: `std::expected<void, CallError>(canonical::LiftContext&)`.
/// @param lift Lifts the results from them, as @p lower.
/// @return Nothing, or the trap or host failure the call ended in; the store is locked down then, and the
///         caller, for which the call no longer counts as an entry, unwinds what that left blocked
///         (ComponentStore::unwindIfLockedDown(), D13): a second test of the outcome here, once the call
///         ended, would cost every call that succeeds (D19). On a component thread's fiber that includes
///         Threads, before @p lower runs, when the callee's instance's thread table holds its limit and so
///         has no room for the call's seatless thread.
template <typename Lower, typename Lift>
[[nodiscard]] ISOLINE_ALWAYS_INLINE inline std::expected<void, CallError> canonLiftDirect(
    ComponentStore& store, DirectPlan const& plan, DirectValues values, Lower& lower, Lift& lift) noexcept
{
    // On a component thread's fiber, the call's synchronous task and seatless thread, innermost while it
    // runs (as liftedCall()'s): a `task.return` under it traps TaskSynchronous rather than find the fiber's
    // own task. On the host's stack none (D19: no change without fibers): the innermost task there, if any,
    // is an inline call's, which has no function either.
    auto innermost = std::optional<TaskInProgress> {};
    if (store.scheduler().currentThread() != nullptr) [[unlikely]]
    {
        if (auto begun = TaskInProgress::beginIn(
                innermost, store.resources().tasks(), store.scheduler(), *plan.instance());
            !begun)
        {
            store.lockDown();
            return std::unexpected { CallError { std::move(begun.error()) } };
        }
    }
    auto call = DirectCall { store, plan };
    auto outcome = call.run(values, lower, lift);
    if (!outcome) [[unlikely]]
        call.lockDown();
    return outcome;
}

/// Where the memory of @p options is read from, when they give one: the store's memoryBytes() of it, looked
/// up once for a caller that renews its views from it (DirectPlan::memory, LoweredFunction's direct route).
/// @param store The store whose memory it is (checked).
/// @param options The canonical options.
/// @return Its bytes; none when the options give no memory.
[[nodiscard]] std::optional<isoline::api::MemoryBytes> memoryBytesOf(ComponentStore& store,
                                                                     ResolvedOptions const& options) noexcept;

/// How a LoweredFunction calls its callee, decided at its construction.
enum class LoweringMode : uint8_t
{
    Direct, ///< A host callee's typed route, with no canonical::Values (Task 23b).
    Inline, ///< On the caller's stack, through canonical::Values: a sync call of a callee that runs inline.
    Concurrent, ///< definitions.py's canon_lower in full: an async type or `async`, or a callee that may
                ///< block.
};

/// The core function `canon lower` makes of a component function (definitions.py's canon_lower): a host
/// function of the core store. A Concurrent one follows definitions.py's canon_lower (2149-2214): with sync
/// options its stack Subtask is the callee's caller, and it waits for it on its thread, BlockSync on a
/// seatless one (D10); with `async` its Subtask comes from the store's WaitableStore and, unresolved, is
/// added to the caller's table, the lower returning `state | index << 4`, else Returned. The rest of this
/// describes the synchronous call. It traps CannotEnter in a locked-down store and CannotLeave while its
/// caller's `may_leave` is cleared; it starts a Subtask, lifts its arguments from the caller, calls the
/// callee (canonLift(), or the host's IHostCallee), lowers the results into the caller, and ends the
/// subtask's lends. A trap crosses the core frames as canonical::carrierTrap(), stored in the store's
/// PendingTrap, and locks the store down; a host failure ends the core call as itself. A core start function
/// calls it too, during instantiation, under the start function's task. Its call() is noexcept, as
/// IHostFunction's: the host running out of memory in it terminates the process.
class LoweredFunction final: public isoline::api::IHostFunction
{
  public:
    /// @param store The store; outlives the function.
    /// @param caller The instance whose core code calls it, its types and bindings.
    /// @param type The lowered function's type, in the caller's arena.
    /// @param options The caller's canonical options.
    /// @param callee The component function called.
    LoweredFunction(ComponentStore& store,
                    InstanceSide caller,
                    types::FunctionTypeId type,
                    ResolvedOptions options,
                    ComponentFunction callee) noexcept:
        _store { &store },
        _caller { caller },
        _type { type },
        _options { std::move(options) },
        _callee { std::move(callee) },
        _direct { directOf(caller, type, _options, _callee) },
        _mode { modeOf(store, caller, type, _options, _callee, _direct) },
        _directCap { _direct == nullptr
                         ? std::nullopt
                         : std::get<std::shared_ptr<IHostCallee>>(_callee)->maxArgumentBytes() },
        _memoryBytes { _direct == nullptr ? std::nullopt : memoryBytesOf(store, _options) },
        _result { resultPassing(caller, type) }
    {
    }

    [[nodiscard]] std::expected<void, isoline::api::Abrupt> call(
        isoline::api::HostContext& context,
        std::span<isoline::api::Value const> args,
        std::span<isoline::api::Value> results) noexcept override;

  private:
    friend class AsyncLowerSubtask;

    [[nodiscard]] std::expected<void, CallError> run(std::span<isoline::api::Value const> args,
                                                     std::span<isoline::api::Value> results);
    /// run() for a host callee's direct route, given the state of @p caller, the calling instance, which
    /// run() looked up for its own check.
    [[nodiscard]] std::expected<void, CallError> runDirect(std::span<isoline::api::Value const> args,
                                                           std::span<isoline::api::Value> results,
                                                           ComponentInstanceState& caller);
    /// The Values route's lift of the arguments and lowering of the results, around @p call, which calls the
    /// callee with them as on_start and on_resolve: the Inline and the synchronous Concurrent modes'.
    template <typename Call>
    [[nodiscard]] std::expected<void, CallError> runValues(std::span<isoline::api::Value const> args,
                                                           std::span<isoline::api::Value> results,
                                                           Call&& call);
    /// The Concurrent mode's call with synchronous options.
    [[nodiscard]] std::expected<void, CallError> runConcurrentSync(std::span<isoline::api::Value const> args,
                                                                   std::span<isoline::api::Value> results);
    /// The Concurrent mode's call with `async`.
    [[nodiscard]] std::expected<void, CallError> runConcurrentAsync(std::span<isoline::api::Value const> args,
                                                                    std::span<isoline::api::Value> results);

    /// Calls the callee for @p caller, which may not have resolved once it returns: the Concurrent mode's
    /// dispatch. A synchronous host callee resolves it at once.
    [[nodiscard]] std::expected<void, CallError> callConcurrently(ITaskCaller& caller);

    /// How a lowering calls @p callee, decided once: Concurrent for an async type or `async`, or a lifted
    /// callee whose instance may block; else Direct when @p direct is a typed route, else Inline.
    [[nodiscard]] static LoweringMode modeOf(ComponentStore& store,
                                             InstanceSide const& caller,
                                             types::FunctionTypeId type,
                                             ResolvedOptions const& options,
                                             ComponentFunction const& callee,
                                             IDirectHostCallee const* direct) noexcept;
    /// The direct route of @p callee for a caller of @p type on @p caller: a host callee's, or null. A call
    /// that keeps a Task (needsTaskOf()) takes the Values route, which pushes one: the direct route pushes
    /// none, so a type P12 makes need one leaves it here alone. A caller with a 64-bit memory takes the
    /// Values route too: the direct route's typed ABI is 32-bit only (P12 D16).
    [[nodiscard]] static IDirectHostCallee* directOf(InstanceSide const& caller,
                                                     types::FunctionTypeId type,
                                                     ResolvedOptions const& options,
                                                     ComponentFunction const& callee) noexcept
    {
        // An asynchronous host callee has an async type, which keeps a task (needsTaskOf()).
        auto const* const host = std::get_if<std::shared_ptr<IHostCallee>>(&callee);
        auto const& info = (*caller.arena)[type];
        if (host == nullptr || needsTaskOf(info) == NeedsTask::Yes
            || options.pointer != canonical::PointerType::I32 || options.abi != canonical::AsyncOption::Sync)
            return nullptr;
        return (*host)->directFor(*caller.arena, info);
    }

    /// How the results of a function of @p type on @p caller pass back: flat, or where its last argument
    /// points (lower_flat_values's out_param).
    [[nodiscard]] static Passing resultPassing(InstanceSide const& caller,
                                               types::FunctionTypeId type) noexcept;

    /// The budget the arguments are lifted into: a host callee's own cap within the store's, or the
    /// store's.
    [[nodiscard]] std::shared_ptr<canonical::LiveBytesBudget> argumentBudget() const;

    ComponentStore* _store;
    InstanceSide _caller;
    types::FunctionTypeId _type;
    ResolvedOptions _options;
    ComponentFunction _callee;
    /// The host callee's direct route for this caller (IHostCallee::directFor()), decided once; null for a
    /// lifted callee, or one the Values route reaches.
    IDirectHostCallee* _direct;
    LoweringMode _mode;                 ///< How it calls its callee, decided once (modeOf()).
    std::optional<uint64_t> _directCap; ///< The direct route's IHostCallee::maxArgumentBytes(), asked once.
    /// Where the direct route renews its view of the caller's memory from, looked up once: none for no
    /// memory, or off the direct route.
    std::optional<isoline::api::MemoryBytes> _memoryBytes;
    Passing _result; ///< How the results pass back (resultPassing()), decided once.
};

/// The error of a store that locked down or holds a pending trap after guest or host code returned: what a
/// host swallowed reaches the caller still (D6). Nothing when it is live and nothing is pending.
/// @param store The store.
/// @return Nothing; or the pending trap, or CannotEnter.
[[nodiscard]] ISOLINE_COLD std::expected<void, CallError> recheckFailure(ComponentStore& store);

/// recheckStore()'s common case inline: a live store with nothing pending; else recheckFailure().
[[nodiscard]] inline std::expected<void, CallError> recheckStore(ComponentStore& store)
{
    if (!store.pendingTrap().isPending() && store.state() != StoreState::LockedDown)
        return {};
    return recheckFailure(store);
}

/// The core function type a lowered function of @p type has (canonical::flattenFunction, Lower).
/// @param side The caller's types.
/// @param type The function's type there.
/// @param options The canonical options it is lowered with.
/// @return Its core type.
/// @throws std::bad_alloc When it cannot be stored.
[[nodiscard]] isoline::api::FuncType loweredCoreType(InstanceSide const& side,
                                                     types::FunctionTypeId type,
                                                     canonical::AbiOptions const& options);

/// The core function type of @p signature.
/// @param signature A core signature.
/// @return Its function type.
/// @throws std::bad_alloc When it cannot be stored.
[[nodiscard]] isoline::api::FuncType coreFunctionType(canonical::CoreSignature const& signature);

/// The component trap a failed core call is (canon lift's step 4): a carrier HostTrap is the trap waiting
/// in @p pending; an uncaught exception is UncaughtException; any other trap fromCore(); a host failure
/// stays one.
/// @param error The core call's error.
/// @param pending The store's carrier.
/// @return The call's error.
/// @throws std::bad_alloc When a trap's message cannot be stored.
[[nodiscard]] ISOLINE_COLD CallError fromCallError(isoline::api::CallError const& error,
                                                   canonical::PendingTrap& pending);

/// The trap a call error is where only a trap can be reported (a `realloc`, a destructor): a host
/// failure becomes the core HostTrap's trap.
/// @param error The error.
/// @return The trap.
/// @throws std::bad_alloc When its message cannot be stored.
[[nodiscard]] ISOLINE_COLD canonical::Trap asTrap(CallError error);

// DirectCall's steps, inline: a direct caller's call runs them with no call of its own (Task 23b).

inline DirectCall::DirectCall(ComponentStore& store, DirectPlan const& plan):
    _store { &store },
    _plan { &plan },
    _scope { store.coreStore().openBoundInvocation(
        isoline::api::ComponentRuntimeAccess::boundInvocationKey()) },
    _task { plan.needsTask() == NeedsTask::Yes
                ? std::optional { store.resources()
                                      .tasks()
                                      .begin(plan.function()->side.instance, TaskExclusivity::Exclusive)
                                      .id() }
                : std::nullopt },
    _memory {},
    _context { .arena = *plan.function()->side.arena,
               .layouts = plan.function()->side.layouts->all(),
               .memory = viewingMemory(store, plan),
               .encoding = plan.function()->options.encoding,
               .budget = store.liveBytes(),
               .handles = _handles,
               .scratch = store.scratch() }
{
    store.enterCall();
}

inline DirectCall::~DirectCall()
{
    if (_task)
        _store->resources().tasks().end(*_task); // uncovered(kept-task)
    _store->leaveCall();
}

inline GuestMemory* DirectCall::viewingMemory(ComponentStore& store, DirectPlan const& plan) noexcept
{
    auto const& options = plan.function()->options;
    if (!options.memory)
        return nullptr;
    return &_memory.emplace(store,
                            *options.memory,
                            options.realloc,
                            options.pointer,
                            *plan.instance(),
                            MemoryViewing::Whole,
                            plan.memory());
}

inline std::expected<void, CallError> DirectCall::callCallee(DirectValues values)
{
    Require(values.args.size() == _plan->params() && values.results.size() == _plan->results());
    auto const called = _store->coreStore().call(_plan->function()->core, values.args, values.results);
    // The callee is guest code, which may have grown and moved the memory its results are lifted from:
    // renewed at once where they are read from it.
    if (_memory)
    {
        _memory->dropView();
        if (_plan->result() == Passing::Indirect)
            _memory->renewView();
    }
    if (!called)
        return std::unexpected { calleeError(called.error()) };
    return {};
}

inline std::expected<void, CallError> DirectCall::finish(DirectValues values)
{
    if (_task)
        // uncovered-begin(kept-task)
        if (auto resolved = _store->resources().tasks().resolve(*_task); !resolved)
            return std::unexpected { CallError { std::move(resolved.error()) } };
    // uncovered-end(kept-task)
    // As liftedCall() before post-return: the lift is the caller's code.
    if (auto checked = recheckStore(*_store); !checked)
        return checked; // uncovered(defence)
    if (_plan->postReturn() == PostReturn::None)
        return {};
    {
        auto const cleared = MayLeaveCleared { *_plan->instance() };
        if (auto called =
                _store->coreStore().call(*_plan->function()->options.postReturn, values.results, {});
            !called)
            return std::unexpected { fromCallError(called.error(), _store->pendingTrap()) };
    }
    return recheckStore(*_store);
}

inline void DirectCall::lockDown() noexcept
{
    _store->lockDown();
}

} // namespace isoline::component::runtime
