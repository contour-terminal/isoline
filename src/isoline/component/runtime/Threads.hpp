// SPDX-License-Identifier: Apache-2.0
#pragma once
// Component threads and tasks (P12 D1, D9; definitions.py's Thread, Task and Table): a thread runs on a fiber
// of its own and blocks by suspending it; the Scheduler resumes it. A call on its caller's stack runs under a
// seatless thread, a record with no fiber of its own. A task is a component call in progress, as its borrows
// and its threads name it.

#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <functional>
#include <list>
#include <memory>
#include <optional>
#include <unordered_map>
#include <variant>
#include <vector>

#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/runtime/CallSides.hpp>
#include <isoline/component/runtime/GuestThreads.hpp>
#include <isoline/component/runtime/HandleTable.hpp>
#include <isoline/component/runtime/PassedValues.hpp>
#include <isoline/fiber/Fiber.hpp>
#include <isoline/runtime/ContextSlot.hpp>
#include <isoline/runtime/ExecutionContext.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Waiting.hpp>

namespace isoline::component::runtime
{

class IStackSwitcher;
class Scheduler;
class Subtask;
class Task;
class Thread;
class Waitable;
class WaitableSet;
struct ComponentInstanceState;
struct LiftedFunction;
class TaskTable;

/// Where a thread is (definitions.py's Thread: running, suspended, waiting on its ready function, or done).
enum class ThreadState : uint8_t
{
    Suspended, ///< Blocked with no ready function: only an explicit resume continues it.
    Waiting,   ///< Blocked on a ready function, in the scheduler's waiting list.
    Running,   ///< Its fiber runs, or resumed another thread that runs.
    Exited,    ///< Its entry returned.
};

/// Whether a blocked thread may be woken by a cancellation (definitions.py's Thread.cancellable). Only the
/// callback loop's YIELD and WAIT block Yes; every built-in, `waitable-set.wait` among them, blocks No.
enum class Cancellable : uint8_t
{
    No,  ///< It may not: a cancellation neither wakes it nor is delivered by its wait.
    Yes, ///< It may.
};

/// How a blocked thread's wait ended. Cancelled comes only of a wait blocked Cancellable::Yes, that is of the
/// callback loop's YIELD or WAIT; a built-in's wait is always Resumed (or Unwound).
enum class WaitOutcome : uint8_t
{
    Resumed,   ///< It was resumed: what it waited for came, or a resume continued it.
    Cancelled, ///< It blocked cancellable, and its task's pending cancellation was delivered to it.
};

/// What Task::deliverPendingCancel() found.
enum class CancelDelivery : uint8_t
{
    NonePending, ///< No cancellation was pending: nothing changed.
    Delivered,   ///< One was pending, and is delivered now.
};

/// Whether a task runs under its instance's exclusive lock (definitions.py's needs_exclusive: a synchronous
/// callee, or a callback-lifted one).
enum class TaskExclusivity : uint8_t
{
    Shared,    ///< A stackful async callee: others of the instance may run beside it.
    Exclusive, ///< It holds the instance's exclusive lock while it runs.
};

/// Ready always: a yield.
struct Always
{
};

/// Ready once the task may enter its instance: no backpressure, and the exclusive lock free if it needs it.
struct NoBackpressure
{
    Task const* task = nullptr;                       ///< The task entering.
    ComponentInstanceState const* instance = nullptr; ///< Its instance's state.
};

/// Ready once the instance's exclusive lock is free.
struct ExclusiveFree
{
    ComponentInstanceState const* instance = nullptr; ///< The instance.
};

/// Ready once a callback's WAIT may deliver: the exclusive lock free, and an event in the set or a
/// cancellation of the task pending.
struct CallbackWait
{
    ComponentInstanceState const* instance = nullptr; ///< The callee's instance.
    Task const* task = nullptr;                       ///< The task waiting.
    WaitableSet const* set = nullptr;                 ///< The set waited on.
};

/// Ready once the set has a pending event.
struct SetHasEvent
{
    WaitableSet const* set = nullptr; ///< The set.
};

/// Ready once the waitable has a pending event.
struct WaitableHasEvent
{
    Waitable const* waitable = nullptr; ///< The waitable.
};

/// Ready once the subtask resolved.
struct SubtaskResolved
{
    Subtask const* subtask = nullptr; ///< The subtask.
};

/// Ready once the task resolved, or ended: the resumer of a thread that ended it unresolved reports that
/// thread's error. No thread waits for it, but the host's loop alone, on the host's stack
/// (Scheduler::runUntil()): so no GuestThread is ever listed with it, and no test of the list has it.
struct TaskResolved
{
    TaskTable const* tasks = nullptr; ///< The table the task is in.
    TaskId task {};                   ///< The task: by id, as a task on threads of its own ends with them.
};

/// Ready once an atomic wait suspended on the thread's fiber may end (WaitPolicy::Suspend, FiberWaiter): its
/// record left the queue (a notify, from any OS thread), its store was interrupted, or its finite deadline
/// passed on its clock. What it names lives on the waiting fiber's stack, or with the store.
struct AtomicWaitEnded
{
    isoline::runtime::WaitRecord const* record = nullptr;       ///< The wait's record.
    isoline::runtime::ParkDeadline const* deadline = nullptr;   ///< Its deadline.
    isoline::runtime::Interrupter const* interrupter = nullptr; ///< Its store's interrupter.
    isoline::runtime::IMonotonicClock const* clock = nullptr;   ///< What its deadline is measured on.
};

/// What a waiting thread waits for (definitions.py's ready functions, as data). Each alternative names what
/// it reads, all of which outlive the wait.
using ReadyPredicate = std::variant<Always,
                                    NoBackpressure,
                                    ExclusiveFree,
                                    CallbackWait,
                                    SetHasEvent,
                                    WaitableHasEvent,
                                    SubtaskResolved,
                                    TaskResolved,
                                    AtomicWaitEnded>;

/// Whether @p predicate holds now.
/// @param predicate The predicate.
/// @return Whether it holds.
[[nodiscard]] bool isReady(ReadyPredicate const& predicate) noexcept;

/// What a thread runs on its fiber: its outcome is the thread's, which the resume that saw it exit returns.
/// A std::function, since Apple's libc++ has no std::move_only_function.
using ThreadEntry = std::function<std::expected<void, CallError>(Thread&)>;

/// Where one core call of a worker-fiber thread left it (D1): waiting on @c ready, with no fiber, until a
/// resume gives it a worker fiber for its next core call.
struct Park
{
    ReadyPredicate ready;                      ///< What it waits for.
    Cancellable cancellable = Cancellable::No; ///< Whether a cancellation may wake it.
};

/// What a worker-fiber thread runs for each core call, on a worker fiber of its own for that call (D1): a
/// callback-lifted implicit thread's next step of its loop, whose state between calls lives in the callable,
/// never on a fiber. Its outcome is where the call left the thread: parked, or exited (nullopt), or the
/// error the resume that saw it returns. A std::function, as ThreadEntry is.
using ThreadStep = std::function<std::expected<std::optional<Park>, CallError>(Thread&)>;

/// What a seatless thread runs: nothing of its own. It is the thread of a call on its caller's stack (an
/// inline call, a guest destructor, a `realloc`), which runs there, never on a fiber of its own: its context
/// slots, its index, and the thread the built-ins asking for the current one find (Wasmtime 51's
/// GuestThread, which every task has, with or without a fiber). It never blocks: it has no fiber to suspend.
struct Seatless
{
};

/// What a thread runs: a stackful thread's entry, on the fiber it keeps for life, a worker-fiber thread's
/// step, on a worker fiber per core call (D1), or nothing, on its caller's stack (Seatless).
using ThreadBody = std::variant<ThreadEntry, ThreadStep, Seatless>;

/// Names an asynchronous host call of a store (HostCallTable): never reused.
struct HostCallId
{
    uint64_t value = 0; ///< Its number; 0 for none.

    /// Two ids are equal when their numbers are.
    bool operator==(HostCallId const&) const = default;
};

/// What a caller reaches the call it made through (definitions.py's OnCancel, as data): it asks for its
/// cancellation (requestCancellation()) and detaches itself when it goes (detachCaller()). It names the call
/// by id, so one that ended is simply not found.
struct CancelHandle
{
    std::variant<TaskId, HostCallId> callee {}; ///< A lifted callee's task, or a host callee's call.

    /// Two handles are equal when they name one call.
    bool operator==(CancelHandle const&) const = default;
};

/// Who made a call that may outlive the frames that made it, a lifted function's task's or an asynchronous
/// host call's (definitions.py's on_start and on_resolve): it supplies the arguments and takes the results.
/// Owned by whoever made the call, and outlives the callee's use of it, which detachCaller() ends.
class ITaskCaller
{
  public:
    virtual ~ITaskCaller() = default;

    /// The call began with this as its caller, before the callee runs (definitions.py's OnCancel, as the
    /// caller gets it): one whose frames hold it detaches itself when it goes (detachCaller()).
    /// @param handle The call's cancel handle.
    virtual void callBegun(CancelHandle handle) noexcept = 0;

    /// definitions.py's on_start: the arguments, one root per parameter of the callee's type; the owns among
    /// them go back to who passed them if the callee never takes them (PassedValues).
    /// @return Them; or why the caller cannot supply them.
    [[nodiscard]] virtual std::expected<PassedValues, CallError> start() = 0;

    /// definitions.py's on_resolve: the call returned or was cancelled.
    /// @param results The results, one root per result of the callee's type; nullopt when it was cancelled.
    ///        The caller says it has them (PassedValues::delivered()), or they go back to the callee.
    /// @return Nothing; or why the caller cannot take them.
    [[nodiscard]] virtual std::expected<void, CallError> resolve(std::optional<PassedValues> results) = 0;

  protected:
    ITaskCaller() = default;
    ITaskCaller(ITaskCaller const&) = default;
    ITaskCaller& operator=(ITaskCaller const&) = default;
    ITaskCaller(ITaskCaller&&) = default;
    ITaskCaller& operator=(ITaskCaller&&) = default;
};

/// A component call in progress (definitions.py's Task): what its borrows count on and its threads belong to.
/// A TaskTable holds it.
class Task
{
  public:
    /// Where the call is.
    enum class State : uint8_t
    {
        Initial,         ///< Not started.
        Started,         ///< In the callee.
        PendingCancel,   ///< Cancelled, not yet delivered.
        CancelDelivered, ///< Cancelled and told.
        Resolved,        ///< Returned or cancelled: its results are delivered.
    };

    /// A task of @p instance.
    /// @param id Its id.
    /// @param instance The callee's component instance.
    /// @param exclusivity Whether it runs under the instance's exclusive lock.
    /// @param caller Who made the call: what start(), returnResult() and cancel() report to; null for a
    ///        synchronous call on the caller's stack, which lowers its arguments and results itself.
    Task(TaskId id, uint32_t instance, TaskExclusivity exclusivity, ITaskCaller* caller) noexcept:
        _id { id }, _instance { instance }, _exclusivity { exclusivity }, _caller { caller }
    {
    }

    /// The task of a call of @p function on threads of its own, which ends with its last thread.
    /// @param id Its id.
    /// @param exclusivity Whether it runs under the instance's exclusive lock.
    /// @param caller Who made the call.
    /// @param function The lifted function called: its type and options, which `task.return` checks.
    /// @param table The table it ends itself in when its last thread is released.
    /// @param instance The callee's component instance, @p function's.
    Task(TaskId id,
         uint32_t instance,
         TaskExclusivity exclusivity,
         ITaskCaller& caller,
         LiftedFunction const& function,
         TaskTable& table) noexcept:
        _id { id },
        _instance { instance },
        _exclusivity { exclusivity },
        _caller { &caller },
        _function { &function },
        _endsIn { &table }
    {
    }

    /// @return Its id.
    [[nodiscard]] TaskId id() const noexcept { return _id; }
    /// @return Where the call is.
    [[nodiscard]] State state() const noexcept { return _state; }
    /// @return The callee's component instance.
    [[nodiscard]] uint32_t instance() const noexcept { return _instance; }
    /// @return The thread it began on; null when none (a synchronous call on the caller's stack), or once
    ///         that thread was released.
    [[nodiscard]] Thread* implicitThread() const noexcept { return _implicitThread; }
    /// @return Its live threads (definitions.py's Task.threads), which it outlives.
    [[nodiscard]] uint32_t threadCount() const noexcept { return _threadCount; }
    /// @return Whether it runs under its instance's exclusive lock.
    [[nodiscard]] bool needsExclusive() const noexcept { return _exclusivity == TaskExclusivity::Exclusive; }
    /// @return The lifted function a call on threads of its own calls; null for any other task.
    [[nodiscard]] LiftedFunction const* function() const noexcept { return _function; }
    /// @return Whether it has a caller to report to: false for a synchronous call on its caller's stack, and
    ///         once detachCaller() ran.
    [[nodiscard]] bool hasCaller() const noexcept { return _caller != nullptr; }

    /// Forgets its caller, which goes away (Review Focus B1): a caller whose frames unwind, as a sync lower's
    /// stack Subtask, is never resolved after; a resolution of the task still unresolved then traps
    /// CannotEnter, one of the task resolved already TaskResolved.
    void detachCaller() noexcept { _caller = nullptr; }

    /// Binds the thread it began on, once (checked).
    /// @param thread The thread.
    void bindImplicitThread(Thread& thread) noexcept;

    /// Marks it started: the callee runs. For a call with no caller, which supplies its arguments itself.
    void markStarted() noexcept { _state = State::Started; }

    /// definitions.py's Task.start: marks it started and asks its caller for the arguments.
    /// @return The caller's arguments, or its error. Precondition (checked): it has a caller and has not
    ///         started.
    [[nodiscard]] std::expected<PassedValues, CallError> start();

    /// definitions.py's Task.return_ (`task.return`): hands @p result to its caller and resolves it.
    /// @param result The results: on a failure their owns go back to the callee's table (PassedValues).
    /// @return Nothing; TaskResolved when it resolved already, or BorrowOutstanding while a borrow lent to it
    ///         is held, then CannotEnter when its caller went (detachCaller()), the caller not called and the
    ///         task unchanged; or the caller's error, the task unresolved.
    /// @throws std::bad_alloc When a trap's message cannot be stored.
    [[nodiscard]] std::expected<void, CallError> returnResult(PassedValues result);

    /// definitions.py's Task.cancel (`task.cancel`): tells its caller it was cancelled and resolves it.
    /// @return Nothing; TaskNotCancelled unless its cancellation was delivered, TaskResolved or
    ///         BorrowOutstanding as returnResult(), then CannotEnter when its caller went, the caller not
    ///         called and the task unchanged; or the caller's error, the task unresolved.
    /// @throws std::bad_alloc When a trap's message cannot be stored.
    [[nodiscard]] std::expected<void, CallError> cancel();

    /// The state half of definitions.py's request_cancellation: a task not yet resolved has a cancellation
    /// pending. Resuming its implicit thread is the caller's (Task 5's requestCancellation()).
    /// Precondition (checked): it is Initial or Started.
    void markPendingCancel() noexcept;

    /// @return Whether a cancellation is pending, not yet delivered (definitions.py's has_pending_cancel).
    [[nodiscard]] bool hasPendingCancel() const noexcept { return _state == State::PendingCancel; }

    /// definitions.py's deliver_pending_cancel: a pending cancellation becomes delivered.
    /// @return Delivered when one was pending, and is delivered now; NonePending otherwise.
    [[nodiscard]] CancelDelivery deliverPendingCancel() noexcept;

    /// definitions.py's Task.return_: the callee returned.
    /// @return Nothing; TaskResolved when it resolved already; or BorrowOutstanding while a borrow lent to it
    ///         is held, the task unchanged.
    /// @throws std::bad_alloc When the trap's message cannot be stored.
    [[nodiscard]] std::expected<void, canonical::Trap> resolve();

    uint32_t borrowCount = 0; ///< The borrow handles lent to it that the callee holds (num_borrows).

  private:
    friend class TaskTable;
    friend class Thread;

    /// The checks of a resolution: none returned or cancelled before, and no borrow outstanding.
    /// @return Nothing; or TaskResolved, or BorrowOutstanding.
    [[nodiscard]] std::expected<void, canonical::Trap> checkResolvable() const;

    TaskId _id;
    uint32_t _instance;
    TaskExclusivity _exclusivity;
    ITaskCaller* _caller; ///< Who made the call; null for a synchronous call on the caller's stack.
    LiftedFunction const* _function = nullptr; ///< The function a call on threads of its own calls.
    TaskTable* _endsIn = nullptr; ///< Where it ends itself with its last thread; null to be ended by end().
    State _state = State::Initial;
    Thread* _implicitThread = nullptr;
    uint32_t _threadCount = 0; ///< Its live threads.
};

/// The tasks in progress of one store, by id. A TaskId stays unique for the store's life, so a borrow handle
/// naming a task that ended finds none. Tasks begin, end and are found in O(1), in any order; up to
/// RecycledRecords freed records are kept for reuse, so a synchronous call allocates nothing in the steady
/// state.
class TaskTable
{
  public:
    /// The most freed task records kept for reuse.
    static constexpr std::size_t RecycledRecords = 16;

    /// Starts the task of a synchronous call on the caller's stack, which has no ITaskCaller: it lowers its
    /// arguments and results itself.
    /// @param instance The callee's component instance.
    /// @param exclusivity Whether it runs under the instance's exclusive lock.
    /// @return It; it lives until end().
    /// @throws std::bad_alloc When it cannot be stored.
    [[nodiscard]] Task& begin(uint32_t instance, TaskExclusivity exclusivity);

    /// Starts the task of a call @p caller made.
    /// @param instance The callee's component instance.
    /// @param exclusivity Whether it runs under the instance's exclusive lock.
    /// @param caller Who made the call; outlives the task.
    /// @return It; it lives until end().
    /// @throws std::bad_alloc When it cannot be stored.
    [[nodiscard]] Task& begin(uint32_t instance, TaskExclusivity exclusivity, ITaskCaller& caller);

    /// Starts the task of a call of @p function that @p caller made, run on threads of its own (P12 Task
    /// 4c's liftCall()): it ends itself when its last thread is released, resolved or not, and end() is
    /// called only for one that never had a thread.
    /// @param instance The callee's component instance, @p function's.
    /// @param exclusivity Whether it runs under the instance's exclusive lock.
    /// @param caller Who made the call; until detachCaller(), it outlives the task's resolution.
    /// @param function The lifted function called; outlives the task.
    /// @return It.
    /// @throws std::bad_alloc When it cannot be stored.
    [[nodiscard]] Task& begin(uint32_t instance,
                              TaskExclusivity exclusivity,
                              ITaskCaller& caller,
                              LiftedFunction const& function);

    /// The task @p id names, if in progress.
    /// @param id Any id.
    /// @return It; null when it ended or never was.
    [[nodiscard]] Task* find(TaskId id) noexcept;

    /// The task @p id names, if in progress.
    /// @param id Any id.
    /// @return It; null when it ended or never was.
    [[nodiscard]] Task const* find(TaskId id) const noexcept;

    /// Task::resolve() of the task @p id names.
    /// @param id A task in progress (checked).
    /// @return As Task::resolve().
    /// @throws std::bad_alloc When a trap's message cannot be stored.
    [[nodiscard]] std::expected<void, canonical::Trap> resolve(TaskId id);

    /// Ends a task, returned or trapped: a borrow handle that still names it is a borrow that outlived its
    /// call.
    /// @param id A task in progress with no live thread (checked: it outlives its threads).
    void end(TaskId id) noexcept;

    /// Ends a task whose call on its caller's stack ended (TaskInProgress): at once, or, while threads it
    /// made live on (a guest destructor's `thread.new-indirect`), with the last of them, as a task on threads
    /// of its own ends.
    /// @param id A task in progress whose seatless thread was released (checked).
    void endWhenThreadless(TaskId id) noexcept;

    /// Ends every task still in progress: what a store's teardown does once it unwound their threads (D13),
    /// which left them unresolved. Precondition (checked): none has a live thread.
    void endAll() noexcept;

    /// @return The tasks in progress.
    [[nodiscard]] std::size_t size() const noexcept { return _tasks.size(); }

    /// @return The freed records kept for reuse.
    [[nodiscard]] std::size_t recycled() const noexcept { return _free.size(); }

  private:
    /// Keeps @p task, whose id is the next one, as begin() does.
    /// @param task The task.
    /// @return It, kept.
    [[nodiscard]] Task& insert(Task const& task);

    using Records = std::unordered_map<uint64_t, Task>;

    Records _tasks {};                        ///< In progress, by id.
    std::vector<Records::node_type> _free {}; ///< Freed records for reuse, at most RecycledRecords.
    uint64_t _next = 1;
};

/// A component thread (definitions.py's Thread): what it runs, the fiber it runs on while it has one, with
/// that fiber's execution context, and where it stands. Made and released by a Scheduler, which resumes it
/// and gives it its fiber; it blocks itself, on its fiber, through the members below, each of which checks
/// that it runs before it changes anything. A seatless thread (Seatless) is made by the call on its caller's
/// stack it belongs to (TaskInProgress), runs while that call does, and never blocks. Neither copied nor
/// moved: its fiber and its scheduler hold its address.
class Thread
{
  public:
    /// A thread of @p task, not started (Suspended), with no fiber yet; or, Seatless, running on its
    /// caller's stack. @p task counts it until it is released.
    /// @param scheduler The scheduler that runs it; outlives it.
    /// @param task Its task; outlives it.
    /// @param body What it runs: an entry on a fiber of its own, a step on a worker fiber per core call, or
    ///        nothing (Seatless).
    Thread(Scheduler& scheduler, Task& task, ThreadBody body) noexcept;

    Thread(Thread const&) = delete;
    Thread(Thread&&) = delete;
    Thread& operator=(Thread const&) = delete;
    Thread& operator=(Thread&&) = delete;
    /// Destroys what it runs first (a step's loop state may name it), then leaves its task: one thread fewer,
    /// and no longer its implicit thread.
    ~Thread();

    /// @return Where it is.
    [[nodiscard]] ThreadState state() const noexcept { return _state; }
    /// @return Its task.
    [[nodiscard]] Task& task() const noexcept { return *_task; }
    /// @return Its index in its instance's thread table, once registered.
    [[nodiscard]] std::optional<uint32_t> index() const noexcept { return _index; }
    /// Where its context slots are kept while it is not the innermost thread (Scheduler::innermostThread()):
    /// the innermost one's may live elsewhere, and are read through runtime::Store::contextSlots().
    /// @return Its two context slots (`context.get`/`context.set`).
    [[nodiscard]] std::array<uint64_t, isoline::runtime::ContextSlotCount>& storage() noexcept
    {
        return _storage;
    }
    /// @return Whether a cancellation may wake it: Yes while it is blocked cancellable, No otherwise
    ///         (definitions.py's Thread.cancellable).
    [[nodiscard]] Cancellable cancellable() const noexcept { return _cancellable; }

    /// @return Whether it has a fiber now: a staged thread has none until it starts, a worker-fiber thread
    ///         only within a core call, a seatless thread never.
    [[nodiscard]] bool hasFiber() const noexcept { return _seat.has_value(); }

    /// @return Its name to a debugger's client; none for a seatless one.
    [[nodiscard]] GuestThreadId id() const noexcept { return _id; }
    /// @return The stack it has now, its fiber's; none without a fiber.
    [[nodiscard]] std::optional<isoline::api::StackId> stack() const noexcept;
    /// @return What it waits for, unless its fiber runs or it is ready().
    [[nodiscard]] GuestWait waitsFor() const noexcept;

    /// Whether it waits and its predicate holds (definitions.py's Thread.ready).
    /// @return Whether a tick could resume it.
    [[nodiscard]] bool ready() const noexcept;

    /// Suspends it until an explicit resume (definitions.py's suspend). Each blocking member below checks
    /// that it runs (it is the scheduler's current thread, with no call on its stack besides its own) before
    /// it changes anything; one that blocks @p cancellable returns Cancelled on its resume when its task has
    /// a cancellation pending then, delivering it. A seatless thread blocks never: BlockSync, as Wasmtime 51
    /// traps a synchronous task's (CannotBlockSyncTask).
    /// @param cancellable Whether a cancellation may wake it.
    /// @return Resumed or Cancelled; or Unwound when the resume unwinds it (or the scheduler unwinds
    ///         already), or BlockSync for a seatless thread, nothing changed.
    [[nodiscard]] std::expected<WaitOutcome, canonical::Trap> suspend(Cancellable cancellable);

    /// Waits until @p ready holds (definitions.py's wait_until). It always suspends, even when @p ready holds
    /// already (D9: a wait never returns early; WaitableSet::wait() looks first), and a tick resumes it once
    /// it holds.
    /// @param ready The predicate.
    /// @param cancellable Whether a cancellation may wake it.
    /// @return As suspend().
    [[nodiscard]] std::expected<WaitOutcome, canonical::Trap> waitUntil(ReadyPredicate ready,
                                                                        Cancellable cancellable);

    /// waitUntil(Always): lets every other ready thread run first. A seatless thread's returns Resumed at
    /// once, having no fiber to suspend (definitions.py's wait_until may return at once when ready).
    /// @param cancellable Whether a cancellation may wake it.
    /// @return As suspend(); Resumed at once for a seatless thread.
    [[nodiscard]] std::expected<WaitOutcome, canonical::Trap> yield(Cancellable cancellable);

    /// Suspends it and runs @p other in its place (definitions.py's suspend_then_resume): the scheduler's
    /// loop that resumed this thread resumes @p other next, never one host frame per hop (D1).
    /// @param other A suspended thread (checked).
    /// @param cancellable Whether a cancellation may wake it.
    /// @return As suspend().
    [[nodiscard]] std::expected<WaitOutcome, canonical::Trap> suspendThenResume(Thread& other,
                                                                                Cancellable cancellable);

    /// yield() and runs @p other in its place.
    /// @param other A suspended thread (checked).
    /// @param cancellable Whether a cancellation may wake it.
    /// @return As suspend().
    [[nodiscard]] std::expected<WaitOutcome, canonical::Trap> yieldThenResume(Thread& other,
                                                                              Cancellable cancellable);

    /// suspendThenResume(@p other) if @p other is ready; suspend() otherwise.
    /// @param other Any other thread.
    /// @param cancellable Whether a cancellation may wake it.
    /// @return As suspend().
    [[nodiscard]] std::expected<WaitOutcome, canonical::Trap> suspendThenPromote(Thread& other,
                                                                                 Cancellable cancellable);

    /// yieldThenResume(@p other) if @p other is ready; yield() otherwise.
    /// @param other Any other thread.
    /// @param cancellable Whether a cancellation may wake it.
    /// @return As suspend(); as yield() when @p other is not ready.
    [[nodiscard]] std::expected<WaitOutcome, canonical::Trap> yieldThenPromote(Thread& other,
                                                                               Cancellable cancellable);

    /// Makes a suspended thread (checked) wait on Always: a later tick resumes it.
    void resumeLater() noexcept;

  private:
    friend class Scheduler;
    friend class ThreadIndexTable;

    /// Whether its fiber ever ran: a fresh one is released without an unwind.
    enum class Life : uint8_t
    {
        Fresh,   ///< Never resumed.
        Started, ///< Resumed at least once.
    };

    /// The fiber it runs on, and that fiber's execution context (D6), made together from one stack.
    struct FiberSeat
    {
        /// The context of a fiber on @p stack, made by @p switcher, before the fiber is made.
        /// @param switcher What runs the fiber, which makes its context (IStackSwitcher::fiberContext()).
        /// @param stack The fiber's stack; it is not referenced afterwards.
        /// @param nestingCap The context's nesting cap.
        FiberSeat(IStackSwitcher const& switcher,
                  fiber::FiberStack const& stack,
                  std::optional<uint32_t> nestingCap);

        isoline::runtime::ExecutionContext context; ///< Its stack's context.
        std::unique_ptr<fiber::Fiber> fiber {};     ///< The fiber; set once made.
    };

    /// Runs its body once on its fiber: an entry to its end (it exits), or a step for one core call.
    /// @return Where it left the thread: parked, or exited (nullopt); or its error.
    [[nodiscard]] std::expected<std::optional<Park>, CallError> run();

    /// The innermost thread of its stack (Scheduler::innermostThread()).
    /// @return The seatless thread of the innermost call on its stack; itself when none is in progress there.
    [[nodiscard]] Thread* innermostThread() noexcept { return _innermost != nullptr ? _innermost : this; }

    /// Switches out of its fiber, to the loop that resumed it, which resumes @p switchTo next if given.
    /// Refuses a seatless thread (BlockSync) and checks that it runs before it changes anything; then,
    /// unless the scheduler unwinds, waits on @p ready (Waiting) or, without one, suspends (Suspended).
    /// @param ready What it waits for; nullopt to suspend until an explicit resume.
    /// @param switchTo The thread to run next; null for none.
    /// @param cancellable Whether a cancellation may wake it.
    /// @return As suspend().
    [[nodiscard]] std::expected<WaitOutcome, canonical::Trap> block(std::optional<ReadyPredicate> ready,
                                                                    Thread* switchTo,
                                                                    Cancellable cancellable);

    /// Puts it in the scheduler's waiting list on @p ready.
    void startWaiting(ReadyPredicate ready) noexcept;

    Scheduler* _scheduler;
    Task* _task;
    ThreadBody _body;                  ///< What it runs.
    std::optional<FiberSeat> _seat {}; ///< Its fiber while it has one: a staged thread's once it started, a
                                       ///< worker thread's only in a core call.
    std::list<Thread>::iterator _place {}; ///< Where its scheduler keeps it.
    GuestThreadId _id {};                  ///< Its name to a debugger's client; none for a seatless one.
    /// The seatless thread of the innermost call on its stack, if one runs there besides its own.
    Thread* _innermost = nullptr;
    ThreadState _state = ThreadState::Suspended;
    ReadyPredicate _ready {};        ///< What it waits for, while Waiting.
    Thread* _resumer = nullptr;      ///< The thread whose loop resumed it; null for the host.
    Thread* _switchTo = nullptr;     ///< The thread its loop resumes next, if any.
    Thread* _waitPrevious = nullptr; ///< The thread before it in the waiting list.
    Thread* _waitNext = nullptr;     ///< The thread after it in the waiting list.
    /// Its body's last outcome: an entry's once Exited, a step's once its core call ended.
    std::expected<std::optional<Park>, CallError> _outcome {};
    /// What its body threw out of its fiber's entry, until the loop that resumed it rethrows it.
    std::exception_ptr _escaped {};
    std::optional<uint32_t> _index {}; ///< Its index in its instance's thread table.
    std::array<uint64_t, isoline::runtime::ContextSlotCount> _storage {}; ///< Its context slots.
    Cancellable _cancellable = Cancellable::No; ///< Whether a cancellation may wake it, while it blocks.
    Life _life = Life::Fresh;                   ///< Whether its fiber ever ran.
};

/// An instance's thread table (definitions.py's Table of threads): indices from 1, slot 0 reserved, freed
/// slots reused last-freed first, at most a limit live.
class ThreadIndexTable
{
  public:
    /// An empty table of at most @p limit threads.
    /// @param limit Its cap (ComponentLimits::maxThreads).
    explicit ThreadIndexTable(uint32_t limit) noexcept: _limit { limit } {}

    /// Makes room for one more thread: once it succeeded, the next add() succeeds without allocating.
    /// @return Nothing; or Threads when the table holds its limit.
    /// @throws std::bad_alloc When the table cannot grow; nothing changed.
    [[nodiscard]] std::expected<void, canonical::Trap> reserveOne();

    /// Registers @p thread, setting its index.
    /// @param thread A thread with no index (checked).
    /// @return Its index; or Threads when the table holds its limit.
    /// @throws std::bad_alloc When the table cannot grow.
    [[nodiscard]] std::expected<uint32_t, canonical::Trap> add(Thread& thread);

    /// The thread at @p index.
    /// @param index Any index.
    /// @return It; null for none.
    [[nodiscard]] Thread* at(uint32_t index) const noexcept;

    /// Unregisters @p thread, clearing its index.
    /// @param thread A registered thread (checked).
    void remove(Thread& thread) noexcept;

    /// @return The threads registered.
    [[nodiscard]] uint32_t size() const noexcept { return _live; }

  private:
    uint32_t _limit;
    uint32_t _live = 0;
    std::vector<Thread*> _slots { nullptr }; ///< By index; slot 0 reserved.
    std::vector<uint32_t> _free {};          ///< Freed indices, the last freed last.
};

} // namespace isoline::component::runtime
