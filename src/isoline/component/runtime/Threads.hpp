// SPDX-License-Identifier: Apache-2.0
#pragma once
// Component threads and tasks (P12 D1, D9; definitions.py's Thread, Task and Table): a thread runs on a fiber
// of its own and blocks by suspending it; the Scheduler resumes it. A task is a component call in progress,
// as its borrows and its threads name it.

#include <array>
#include <cstddef>
#include <cstdint>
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
#include <isoline/component/runtime/HandleTable.hpp>
#include <isoline/fiber/Fiber.hpp>
#include <isoline/runtime/ExecutionContext.hpp>

namespace isoline::component::runtime
{

class Scheduler;
class Subtask;
class Task;
class Thread;
class Waitable;
class WaitableSet;
struct ComponentInstanceState;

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

/// Ready once the task resolved.
struct TaskResolved
{
    Task const* task = nullptr; ///< The task.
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
                                    TaskResolved>;

/// Whether @p predicate holds now.
/// @param predicate The predicate.
/// @return Whether it holds.
[[nodiscard]] bool isReady(ReadyPredicate const& predicate) noexcept;

/// What a thread runs on its fiber: its outcome is the thread's, which the resume that saw it exit returns.
/// A std::function, since Apple's libc++ has no std::move_only_function.
using ThreadEntry = std::function<std::expected<void, CallError>(Thread&)>;

/// Who made a task's call (definitions.py's on_start and on_resolve): it supplies the arguments and takes
/// the results. Owned by whoever made the call, and outlives the task's use of it.
class ITaskCaller
{
  public:
    virtual ~ITaskCaller() = default;

    /// definitions.py's on_start: the arguments, one root per parameter of the callee's type.
    /// @return Them; or why the caller cannot supply them.
    [[nodiscard]] virtual std::expected<CallArguments, CallError> start() = 0;

    /// definitions.py's on_resolve: the call returned or was cancelled.
    /// @param results The results, one root per result of the callee's type; nullopt when it was cancelled.
    /// @return Nothing; or why the caller cannot take them.
    [[nodiscard]] virtual std::expected<void, CallError> resolve(
        std::optional<canonical::Values> results) = 0;

  protected:
    ITaskCaller() = default;
    ITaskCaller(ITaskCaller const&) = default;
    ITaskCaller& operator=(ITaskCaller const&) = default;
    ITaskCaller(ITaskCaller&&) = default;
    ITaskCaller& operator=(ITaskCaller&&) = default;
};

/// What a caller cancels a call through (definitions.py's OnCancel, as data): the task it names.
struct CancelHandle
{
    TaskId task {}; ///< The callee's task.

    /// Two handles are equal when they name one task.
    bool operator==(CancelHandle const&) const = default;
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

    /// Binds the thread it began on, once (checked).
    /// @param thread The thread.
    void bindImplicitThread(Thread& thread) noexcept;

    /// Marks it started: the callee runs. For a call with no caller, which supplies its arguments itself.
    void markStarted() noexcept { _state = State::Started; }

    /// definitions.py's Task.start: marks it started and asks its caller for the arguments.
    /// @return The caller's arguments, or its error. Precondition (checked): it has a caller and has not
    ///         started.
    [[nodiscard]] std::expected<CallArguments, CallError> start();

    /// definitions.py's Task.return_ (`task.return`): hands @p result to its caller and resolves it.
    /// @param result The results.
    /// @return Nothing; TaskResolved when it resolved already, or BorrowOutstanding while a borrow lent to it
    ///         is held, the caller not called and the task unchanged; or the caller's error, the task
    ///         unresolved. Precondition (checked): it has a caller.
    /// @throws std::bad_alloc When a trap's message cannot be stored.
    [[nodiscard]] std::expected<void, CallError> returnResult(canonical::Values result);

    /// definitions.py's Task.cancel (`task.cancel`): tells its caller it was cancelled and resolves it.
    /// @return Nothing; TaskNotCancelled unless its cancellation was delivered, or BorrowOutstanding while a
    ///         borrow lent to it is held, the caller not called and the task unchanged; or the caller's
    ///         error, the task unresolved. Precondition (checked): it has a caller.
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

    /// The task @p id names, if in progress.
    /// @param id Any id.
    /// @return It; null when it ended or never was.
    [[nodiscard]] Task* find(TaskId id) noexcept;

    /// Task::resolve() of the task @p id names.
    /// @param id A task in progress (checked).
    /// @return As Task::resolve().
    /// @throws std::bad_alloc When a trap's message cannot be stored.
    [[nodiscard]] std::expected<void, canonical::Trap> resolve(TaskId id);

    /// Ends a task, returned or trapped: a borrow handle that still names it is a borrow that outlived its
    /// call.
    /// @param id A task in progress with no live thread (checked: it outlives its threads).
    void end(TaskId id) noexcept;

    /// Ends every task still in progress: what a store's teardown does once it unwound their threads (D13),
    /// which left them unresolved. Precondition (checked): none has a live thread.
    void endAll() noexcept;

    /// @return The tasks in progress.
    [[nodiscard]] std::size_t size() const noexcept { return _tasks.size(); }

    /// @return The freed records kept for reuse.
    [[nodiscard]] std::size_t recycled() const noexcept { return _free.size(); }

  private:
    /// begin() of a task @p caller made, if any.
    [[nodiscard]] Task& start(uint32_t instance, TaskExclusivity exclusivity, ITaskCaller* caller);

    using Records = std::unordered_map<uint64_t, Task>;

    Records _tasks {};                        ///< In progress, by id.
    std::vector<Records::node_type> _free {}; ///< Freed records for reuse, at most RecycledRecords.
    uint64_t _next = 1;
};

/// A component thread (definitions.py's Thread): a fiber, its execution context, and where it stands. Made
/// and released by a Scheduler, which resumes it; it blocks itself, on its own fiber, through the members
/// below, each of which checks that it runs before it changes anything. Neither copied nor moved: its fiber
/// and its scheduler hold its address.
class Thread
{
  public:
    /// A thread of @p task, not started (Suspended), on a fiber of @p stack; @p task counts it until it is
    /// released.
    /// @param scheduler The scheduler that runs it; outlives it.
    /// @param task Its task; outlives it.
    /// @param stack Its fiber's stack, which its execution context covers.
    /// @param nestingCap Its execution context's nesting cap.
    /// @param entry What it runs on its fiber.
    Thread(Scheduler& scheduler,
           Task& task,
           fiber::FiberStack const& stack,
           std::optional<uint32_t> nestingCap,
           ThreadEntry entry) noexcept;

    Thread(Thread const&) = delete;
    Thread(Thread&&) = delete;
    Thread& operator=(Thread const&) = delete;
    Thread& operator=(Thread&&) = delete;
    /// Leaves its task: one thread fewer, and no longer its implicit thread.
    ~Thread();

    /// @return Where it is.
    [[nodiscard]] ThreadState state() const noexcept { return _state; }
    /// @return Its task.
    [[nodiscard]] Task& task() const noexcept { return *_task; }
    /// @return Its index in its instance's thread table, once registered.
    [[nodiscard]] std::optional<uint32_t> index() const noexcept { return _index; }
    /// @return Its two context slots (`context.get`/`context.set`).
    [[nodiscard]] std::array<uint64_t, 2>& storage() noexcept { return _storage; }
    /// @return Whether a cancellation may wake it: Yes while it is blocked cancellable, No otherwise
    ///         (definitions.py's Thread.cancellable).
    [[nodiscard]] Cancellable cancellable() const noexcept { return _cancellable; }

    /// Whether it waits and its predicate holds (definitions.py's Thread.ready).
    /// @return Whether a tick could resume it.
    [[nodiscard]] bool ready() const noexcept;

    /// Suspends it until an explicit resume (definitions.py's suspend). Each blocking member below checks
    /// that it runs (it is the scheduler's current thread) before it changes anything; one that blocks
    /// @p cancellable returns Cancelled at once when its task has a cancellation pending, and on its resume
    /// when one came meanwhile, delivering it either way.
    /// @param cancellable Whether a cancellation may wake it.
    /// @return Resumed or Cancelled; or Unwound when the resume unwinds it (or the scheduler unwinds
    ///         already).
    [[nodiscard]] std::expected<WaitOutcome, canonical::Trap> suspend(Cancellable cancellable);

    /// Waits until @p ready holds (definitions.py's wait_until). It always suspends, even when @p ready holds
    /// already (D9: a wait never returns early), and a tick resumes it once it holds.
    /// @param ready The predicate.
    /// @param cancellable Whether a cancellation may wake it.
    /// @return As suspend().
    [[nodiscard]] std::expected<WaitOutcome, canonical::Trap> waitUntil(ReadyPredicate ready,
                                                                        Cancellable cancellable);

    /// waitUntil(Always): lets every other ready thread run first.
    /// @param cancellable Whether a cancellation may wake it.
    /// @return As suspend().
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
    /// @return As suspend().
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

    /// Switches out of its fiber, to the loop that resumed it, which resumes @p switchTo next if given.
    /// Checks that it runs before it changes anything; then, unless the scheduler unwinds or a pending
    /// cancellation is delivered, waits on @p ready (Waiting) or, without one, suspends (Suspended).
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
    isoline::runtime::ExecutionContext _context; ///< Its fiber's context.
    ThreadEntry _entry;                          ///< What it runs on its fiber.
    std::unique_ptr<fiber::Fiber> _fiber {};     ///< Its fiber; set once made.
    std::list<Thread>::iterator _place {};       ///< Where its scheduler keeps it.
    ThreadState _state = ThreadState::Suspended;
    ReadyPredicate _ready {};                   ///< What it waits for, while Waiting.
    Thread* _resumer = nullptr;                 ///< The thread whose loop resumed it; null for the host.
    Thread* _switchTo = nullptr;                ///< The thread its loop resumes next, if any.
    Thread* _waitPrevious = nullptr;            ///< The thread before it in the waiting list.
    Thread* _waitNext = nullptr;                ///< The thread after it in the waiting list.
    std::expected<void, CallError> _outcome {}; ///< Its entry's outcome, once Exited.
    std::optional<uint32_t> _index {};          ///< Its index in its instance's thread table.
    std::array<uint64_t, 2> _storage {};        ///< Its context slots.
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
