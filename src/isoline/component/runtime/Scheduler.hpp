// SPDX-License-Identifier: Apache-2.0
#pragma once
// The component scheduler (P12 D1, D9; definitions.py's Store.tick and the thread switches): it makes each
// stackful component thread on a fiber of its own and gives each callback-lifted one a worker fiber per core
// call, resumes threads in one loop per resumer, and ticks the waiting ones in FIFO order.

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <list>
#include <optional>
#include <tuple>

#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/runtime/CallSides.hpp>
#include <isoline/component/runtime/Completions.hpp>
#include <isoline/component/runtime/Threads.hpp>
#include <isoline/fiber/Fiber.hpp>
#include <isoline/fiber/FiberBackend.hpp>
#include <isoline/fiber/FiberStack.hpp>
#include <isoline/fiber/FiberStackAllocator.hpp>
#include <isoline/runtime/ExecutionContext.hpp>

namespace isoline::component::runtime
{

/// Whether a ComponentStore may still run guest code (D6, Component Invariant #1).
enum class StoreState : uint8_t
{
    Live,          ///< It may.
    Instantiating, ///< It may, and an instantiate() runs: a nested one is refused (Reentrant).
    LockedDown,    ///< A trap ended a call or an instantiation: no guest code of it runs again.
};

/// Whether a wait was refused while a scheduler's threads were held (Scheduler::hold()).
enum class WaitRefusal : uint8_t
{
    None,    ///< None was.
    Refused, ///< One was.
};

/// Whether a block is a yield: it waits for the thread's turn, and for nothing else.
enum class WaitsForTurn : uint8_t
{
    No,  ///< It waits for more.
    Yes, ///< It is.
};

/// Whether a tick found a thread to run.
enum class TickOutcome : uint8_t
{
    Idle, ///< No waiting thread was ready, and no host completion can make one so.
    Ran,  ///< It resumed one.
    /// No waiting thread was ready; a host completion outstanding, or an atomic wait suspended on a fiber
    /// (which a notify from any thread, an interrupt or its deadline ends), may make one so.
    AwaitingHost,
};

/// How Scheduler::runUntil() ended.
enum class RunOutcome : uint8_t
{
    Idle,     ///< No thread is ready nor a host completion outstanding, and what it waited for does not hold.
    Done,     ///< What it waited for holds.
    TimedOut, ///< Its deadline passed while it awaited the host, and what it waited for does not hold.
};

namespace testing
{
    struct ConcurrencyAccess;
} // namespace testing

/// When a store runs a call on a fiber (P12 D3).
enum class FiberPolicy : uint8_t
{
    Static, ///< Only where the call may block.
    Always, ///< Every call: what the spec suite's force-fibers variant runs (test only).
};

/// The order a tick picks among the ready threads (D9: definitions.py picks one at random; Isoline's
/// default is deterministic).
enum class SchedulingOrder : uint8_t
{
    Fifo,         ///< The first to begin waiting: DETERMINISTIC_PROFILE's order.
    SeededRandom, ///< One at random from a seeded generator, reproducible by its seed (test only: the
                  ///< fuzzer).
};

/// The key to ConcurrencyConfig's test-only knobs, a passkey: only testing::ConcurrencyAccess makes one, in a
/// header Isoline does not install (component/runtime/testing/Concurrency.hpp), so that the tests, the spec
/// runner and the fuzzer force every call onto a fiber or shuffle the ticks, and an embedder cannot.
class ConcurrencyTestingKey
{
  private:
    friend struct testing::ConcurrencyAccess;

    constexpr ConcurrencyTestingKey() noexcept = default;
};

/// How a store runs its calls and orders its threads, fixed at its construction. The default is the only
/// one an embedder makes: a call on a fiber only where it may block, ticks in FIFO order; the others are
/// the tests' (ConcurrencyTestingKey).
class ConcurrencyConfig
{
  public:
    /// The embedder's: FiberPolicy::Static, SchedulingOrder::Fifo.
    constexpr ConcurrencyConfig() noexcept = default;

    /// A test's.
    /// @param key The key only the testing header makes (ConcurrencyTestingKey).
    /// @param fibers When a call runs on a fiber.
    /// @param order The order ticks pick ready threads in.
    /// @param seed SchedulingOrder::SeededRandom's seed.
    constexpr ConcurrencyConfig([[maybe_unused]] ConcurrencyTestingKey key,
                                FiberPolicy fibers,
                                SchedulingOrder order,
                                uint64_t seed) noexcept:
        _fibers { fibers }, _order { order }, _seed { seed }
    {
    }

    /// @return When a call runs on a fiber.
    [[nodiscard]] constexpr FiberPolicy fibers() const noexcept { return _fibers; }
    /// @return The order ticks pick ready threads in.
    [[nodiscard]] constexpr SchedulingOrder order() const noexcept { return _order; }
    /// @return SchedulingOrder::SeededRandom's seed.
    [[nodiscard]] constexpr uint64_t seed() const noexcept { return _seed; }

  private:
    FiberPolicy _fibers = FiberPolicy::Static;
    SchedulingOrder _order = SchedulingOrder::Fifo;
    uint64_t _seed = 0;
};

/// Runs a fiber on its own execution context: what the scheduler resumes a thread's fiber through, so that a
/// store's guest calls on the fiber count on the fiber's stack (P12 D6), and what a test fakes. It makes each
/// fiber's context too, in the store whose context it switches.
class IStackSwitcher
{
  public:
    virtual ~IStackSwitcher() = default;

    /// The execution context of a fiber on @p stack, in the store resume() switches in.
    /// @param stack The fiber's stack; it is not referenced afterwards.
    /// @param nestingCap The context's nesting cap.
    /// @return The context, idle; the switcher's store outlives it.
    [[nodiscard]] virtual isoline::runtime::ExecutionContext fiberContext(
        fiber::FiberStack const& stack, std::optional<uint32_t> nestingCap) const = 0;

    /// Makes @p context current, resumes @p fiber with @p signal, and, once the fiber suspends or finishes,
    /// makes current again the context that was current before.
    /// @param context The fiber's context.
    /// @param fiber The fiber: neither running nor finished.
    /// @param signal What its suspend() returns.
    /// @return Whether it suspended again or finished.
    [[nodiscard]] virtual fiber::FiberState resume(isoline::runtime::ExecutionContext& context,
                                                   fiber::Fiber& fiber,
                                                   fiber::ResumeSignal signal) = 0;

    /// Makes @p slots what the guest code that runs next reads and writes with `context.get` and
    /// `context.set`, in the store resume() switches in (runtime::Store::setContextSlots()).
    /// @param slots The context slots of the thread whose code runs (Thread::storage()), alive until the next
    ///        call has returned, which may write the live ones back to them; null when none does.
    virtual void publishContextSlots(uint64_t* slots) noexcept = 0;

  protected:
    IStackSwitcher() = default;
    IStackSwitcher(IStackSwitcher const&) = default;
    IStackSwitcher& operator=(IStackSwitcher const&) = default;
    IStackSwitcher(IStackSwitcher&&) = default;
    IStackSwitcher& operator=(IStackSwitcher&&) = default;
};

/// How a scheduler sizes and caps its threads.
struct SchedulerConfig
{
    uint32_t maxThreads = 0;       ///< The most live threads (ComponentLimits::maxThreads).
    uint64_t stackBytes = 0;       ///< Each fiber's usable stack: the guest part plus the host part.
    uint64_t stackBudgetBytes = 0; ///< What the stacks' budget allows (maxFiberStackBytes), as its trap says.
    std::optional<uint32_t> nestingCap {}; ///< Each fiber context's nesting cap (fittedNesting()).
    ConcurrencyConfig concurrency {};      ///< The order ticks pick ready threads in, and its seed.
};

/// The scheduler of one component store. Neither copied nor moved: its threads point at it.
class Scheduler
{
  public:
    /// A scheduler with no threads.
    /// @param config Its sizes and caps.
    /// @param switcher Runs a fiber on its context; outlives it.
    /// @param backend How fibers switch; outlives it.
    /// @param stacks Where fiber stacks come from: the store's pool, whose budget charges each; outlives it.
    /// @param completions The host's completions, which its loops drain and wait for; outlives it.
    Scheduler(SchedulerConfig config,
              IStackSwitcher& switcher,
              fiber::IFiberBackend& backend,
              fiber::IFiberStackAllocator& stacks,
              IHostCompletions& completions) noexcept:
        _config { config },
        _switcher { &switcher },
        _backend { &backend },
        _stacks { &stacks },
        _completions { &completions },
        _random { config.concurrency.seed() }
    {
    }

    Scheduler(Scheduler const&) = delete;
    Scheduler(Scheduler&&) = delete;
    Scheduler& operator=(Scheduler const&) = delete;
    Scheduler& operator=(Scheduler&&) = delete;
    /// Precondition (checked): no thread lives (unwindAll() released them).
    ~Scheduler();

    /// The thread whose fiber runs now.
    /// @return It; null on the host's stack.
    [[nodiscard]] Thread* currentThread() const noexcept { return _current; }

    /// The thread whose code runs now (definitions.py's current_thread()): the innermost on the current
    /// stack. A call on its caller's stack (an inline call, a guest destructor, a `realloc`, a core start
    /// function) runs under a seatless thread of its own (TaskInProgress), innermost while it runs, so it is
    /// never mistaken for the thread whose stack it borrows.
    /// @return It; the current thread when no such call runs on its stack; null on the host's stack outside
    ///         one.
    [[nodiscard]] Thread* innermostThread() const noexcept;

    /// The task whose code runs now (definitions.py's current_task()): innermostThread()'s.
    /// @return It; null on the host's stack outside a call.
    [[nodiscard]] Task* currentTask() const noexcept;

    /// Makes @p seatless the innermost thread of the current stack (innermostThread()), for a call on its
    /// caller's stack.
    /// @param seatless The call's seatless thread; null to restore "none".
    /// @return The seatless thread the stack had innermost before, to restore when the call ends: null for
    ///         none.
    [[nodiscard]] Thread* exchangeInnermost(Thread* seatless) noexcept;

    /// Makes a thread of @p task that runs @p entry on a fiber of its own, not started (Suspended).
    /// @param task Its task; outlives it.
    /// @param entry What it runs.
    /// @return It, until it exits; or Threads past maxThreads, FiberStackBytes past the stack budget, or
    ///         FiberUnavailable when the system refused the fiber; a refusal leaves nothing behind.
    /// @throws std::bad_alloc When it cannot be stored; that leaves nothing behind either, its stack back in
    ///         the pool with its charge.
    [[nodiscard]] std::expected<std::reference_wrapper<Thread>, canonical::Trap> createThread(
        Task& task, ThreadEntry entry);

    /// Makes a worker-fiber thread of @p task (D1, reconciliation item 14), not started (Suspended), with no
    /// fiber: each resume gives it a worker fiber from the stacks' pool for one run of @p step, and takes the
    /// fiber back when the step parks (the thread then waits, holding no stack) or exits (it is released).
    /// @param task Its task; outlives it.
    /// @param step What it runs for each core call.
    /// @return It, until it exits; or Threads past maxThreads; a refusal leaves nothing behind. A worker
    ///         fiber refused later (FiberStackBytes, FiberUnavailable) is the error of the resume that asked
    ///         for it, and the thread is released.
    /// @throws std::bad_alloc When it cannot be stored; that leaves nothing behind either.
    [[nodiscard]] std::expected<std::reference_wrapper<Thread>, canonical::Trap> createWorkerThread(
        Task& task, ThreadStep step);

    /// Makes a staged thread of @p task (#246, Wasmtime 51's stage_call()): one that runs @p entry on a fiber
    /// of its own, as createThread()'s, but may not start yet. It waits on @p ready (Cancellable::No) with no
    /// fiber, and takes its fiber from the stacks' pool only when a resume starts it, keeping it from then
    /// on. A stackful call waiting to enter its instance so holds no stack.
    /// @param task Its task; outlives it.
    /// @param entry What it runs once started.
    /// @param ready What it waits for before it starts.
    /// @return It, until it exits; or Threads past maxThreads; a refusal leaves nothing behind. A fiber
    ///         refused later (FiberStackBytes, FiberUnavailable) is the error of the resume that asked for
    ///         it, and the thread is released, its task ending unresolved. That is the tick that starts it
    ///         (a waiting call's loop, or the embedder's tick() or runUntil()), whose entry locks the store
    ///         down, not the caller's `canon lower`, which returned STARTING when the call was staged: a
    ///         stackful call made under backpressure traps where it starts, not where it was made.
    /// @throws std::bad_alloc When it cannot be stored; that leaves nothing behind either.
    [[nodiscard]] std::expected<std::reference_wrapper<Thread>, canonical::Trap> createStagedThread(
        Task& task, ThreadEntry entry, ReadyPredicate ready);

    /// Releases @p thread, which waits with no fiber (a staged thread, or a parked worker-fiber thread),
    /// without resuming it: what it runs never continues. Its task ends with it if it was its last thread.
    /// @param thread A waiting thread with no fiber (checked).
    void releaseFiberless(Thread& thread) noexcept;

    /// Resumes @p thread, and every thread it switches to in turn, in one loop (D1): when it suspends with a
    /// thread to switch to, the loop resumes that one, never a host frame per hop. A thread that exits is
    /// released; a thread with no fiber (a staged one, or a worker-fiber thread) gets one first, and a
    /// worker-fiber thread gives it back when its step parks.
    /// @param thread A thread neither running nor exited (checked).
    /// @return Nothing; or the outcome of the first thread of the chain that exited with an error.
    /// @throws Whatever a thread of the chain threw out of its body, once that thread is released.
    [[nodiscard]] std::expected<void, CallError> resume(Thread& thread);

    /// definitions.py's Store.tick: runs the host completions posted (reconciliation item 8), then resumes a
    /// waiting thread that is ready, the one its SchedulingOrder picks: the first to begin waiting (FIFO), or
    /// one from its seeded generator. It never waits. Precondition (checked): on the host's stack. Its
    /// caller counts as an entry (ActiveCall) while it runs: a completion or a thread may trap, and the
    /// lockdown of a call under it must not unwind what the tick still uses.
    /// @return Whether it ran one; or its error, or a completion's.
    [[nodiscard]] std::expected<TickOutcome, CallError> tick();

    /// Ticks until @p done holds or nothing can change: with no thread ready and a host completion
    /// outstanding, or an atomic wait suspended on a fiber, it waits for one (IHostCompletions::wait()),
    /// until the earliest deadline of those waits at the latest, again after each wake, as only what is
    /// posted, still outstanding or still suspended tells whether it goes on. Its caller counts as an entry,
    /// as tick()'s.
    /// @param done What to run until.
    /// @return Done or Idle; or a thread's or a completion's error, or Interrupted.
    [[nodiscard]] std::expected<RunOutcome, CallError> runUntil(ReadyPredicate done);

    /// runUntil(), giving up at @p deadline: its waits for the host end no later than it, and once it passed
    /// while the loop awaits the host, the loop returns TimedOut instead of parking. What is posted or ready
    /// still runs first, so a deadline already passed runs what it can without waiting.
    /// @param done What to run until.
    /// @param deadline When to give up, on the clock of the completions' waits (IHostCompletions::now());
    ///        MonotonicForever never passes.
    /// @return Done, Idle or TimedOut; or a thread's or a completion's error, or Interrupted.
    [[nodiscard]] std::expected<RunOutcome, CallError> runUntil(ReadyPredicate done,
                                                                isoline::runtime::MonotonicTime deadline);

    /// Resumes the ready threads of @p instance until @p done holds: a synchronous wait that may not run
    /// another instance's threads, wherever its caller is (D10), and a call's loop nested under host code
    /// (D12). It runs the host completions posted before it looks, and waits for an outstanding host call
    /// made from the instance's side (IHostCompletions::outstandingOf()), as runUntil() waits for any.
    /// @param instance The instance.
    /// @param done What to run until.
    /// @return Nothing; BlockSync when no thread of it is ready while @p done does not hold and none of its
    ///         host calls is outstanding; or a thread's or a completion's error, or Interrupted.
    [[nodiscard]] std::expected<void, CallError> runInstanceUntil(uint32_t instance, ReadyPredicate done);

    /// runInstanceUntil() resuming no thread: the loop of a host callee's call nested under host code (D12),
    /// which has no instance of its own to run.
    /// @param instance The caller's instance, whose host calls it waits for.
    /// @param done What to run until.
    /// @return As runInstanceUntil()'s.
    [[nodiscard]] std::expected<void, CallError> runHostCallsUntil(uint32_t instance, ReadyPredicate done);

    /// The first waiting thread that is ready, in FIFO order.
    /// @param instance Only threads of this instance's tasks that entered it (Thread::index()), if given.
    /// @return It; null for none.
    [[nodiscard]] Thread* firstReady(std::optional<uint32_t> instance) const noexcept;

    /// The atomic waits suspended on fibers (AtomicWaitEnded) that have not ended yet: what a loop parks for
    /// besides the host's completions, until the earliest of their deadlines.
    /// @param instance Only threads of this instance's tasks that entered it, if given, as firstReady()
    /// picks.
    /// @return Their count and earliest finite deadline.
    [[nodiscard]] SuspendedWaits suspendedWaits(std::optional<uint32_t> instance) const noexcept;

    /// Wakes the loop parked for the host's completions, from any OS thread, or makes its next park return at
    /// once (IHostCompletions::wake()): what a notify of an atomic wait suspended on a fiber does, so that
    /// the loop resumes the fiber, on the store's thread, never on the notifier's.
    void wakeLoop() noexcept { _completions->wake(); }

    /// Unwinds every live thread, in the order they were made, until none lives: a store's release, once it
    /// is locked down and its outermost host entry returned, or at its end (D13).
    /// Each started one with a fiber is resumed with ResumeSignal::Unwind, so its block returns Unwound and
    /// its frames end; a fresh one, and a parked worker-fiber thread, which has no frames, is released. Each
    /// thread's outcome is dropped, as the entry already reported the trap that locked the store down.
    /// Precondition (checked): on the host's stack.
    void unwindAll() noexcept;

    /// Whether the scheduler unwinds its threads (unwindAll()): a block then returns Unwound at once.
    /// @return Whether it does.
    [[nodiscard]] bool isUnwinding() const noexcept { return _mode == Mode::Unwinding; }

    /// Holds the threads for a stop of a debugger, whose client may call the guest on the current stack:
    /// until letGo(), only that stack and the threads such a call makes run. What would wait for the host or
    /// for another thread is refused (BlockSync) instead of suspending the stopped thread, or of parking the
    /// store's thread, on which the host may have to run; a yield returns at once. Precondition (checked):
    /// the store neither unwinds nor is held.
    void hold() noexcept;

    /// Ends hold().
    void letGo() noexcept;

    /// Whether the threads are held (hold()).
    /// @return Whether they are.
    [[nodiscard]] bool isHeld() const noexcept { return _mode == Mode::Held; }

    /// Refuses a wait while the threads are held, and notes it (takeRefusal()).
    /// @return BlockSync.
    /// @throws std::bad_alloc When the trap cannot be stored.
    [[nodiscard]] canonical::Trap refuseWait();

    /// Unwinds the threads made since hold(), or since keepMadeSinceHold(), as unwindAll() does all: those of
    /// a call that failed. Precondition (checked): the threads are held.
    void unwindMadeSinceHold() noexcept;

    /// Counts the threads made so far among those from before hold(): a call that returned leaves them to the
    /// guest. Precondition (checked): the threads are held.
    void keepMadeSinceHold() noexcept;

    /// Whether a wait was refused (refuseWait()) since the last time this was asked, or since hold().
    /// @return Whether one was.
    [[nodiscard]] WaitRefusal takeRefusal() noexcept;

    /// Calls @p visit with each live thread and what it does, in the order they were made. A call on its
    /// caller's stack is not one of them: it is that stack's thread's.
    template <typename Visit>
    void forEachThread(Visit const& visit) const
    {
        for (auto const& thread: _threads)
            visit(thread, stateOf(thread));
    }

    /// @return The live threads.
    [[nodiscard]] std::size_t liveThreads() const noexcept { return _threads.size(); }

  private:
    friend class Thread;

    /// Which threads runOnlyUntil() resumes.
    enum class Resumes : uint8_t
    {
        Nothing,         ///< None: it only runs host completions.
        InstanceThreads, ///< The ready threads of its instance.
    };

    /// runInstanceUntil() and runHostCallsUntil().
    /// @param instance The instance whose host calls it waits for, and whose threads it may resume.
    /// @param resumes Whether it resumes them.
    /// @param done What to run until.
    /// @return As runInstanceUntil()'s.
    [[nodiscard]] std::expected<void, CallError> runOnlyUntil(uint32_t instance,
                                                              Resumes resumes,
                                                              ReadyPredicate done);

    /// Whether the threads may run and wait.
    enum class Mode : uint8_t
    {
        Running,   ///< They may.
        Unwinding, ///< unwindAll() runs.
        Held,      ///< A debugger's client is asked (hold()).
    };

    /// What hold() keeps.
    struct Hold
    {
        Thread* stopped = nullptr; ///< The thread whose fiber was stopped; null for the host's stack.
        Thread* newest = nullptr;  ///< The last thread made before; null for none.
        WaitRefusal refusal = WaitRefusal::None; ///< takeRefusal().
    };

    /// Whether @p thread was made since hold().
    [[nodiscard]] bool isMadeSinceHold(Thread const& thread) const noexcept;

    /// The first ready thread of @p instance that was made since hold(); null for none.
    [[nodiscard]] Thread* firstReadySinceHold(uint32_t instance) const noexcept;

    /// Ends @p thread, whose frames' blocks return Unwound, or which never runs, and releases it. The threads
    /// unwind (Mode::Unwinding).
    void unwind(Thread& thread) noexcept;

    /// How a thread's block ends at once, where the threads unwind or are held (Thread::block()).
    /// @param thread The thread that would block.
    /// @param waitsForTurn Whether it would wait for its turn alone, a yield.
    /// @param switchTo The thread it would switch to; null for none.
    /// @return Its end; nothing where it blocks after all, a thread made since hold().
    /// @throws std::bad_alloc When a trap cannot be stored.
    [[nodiscard]] std::optional<std::expected<WaitOutcome, canonical::Trap>> endBlockAtOnce(
        Thread const& thread, WaitsForTurn waitsForTurn, Thread const* switchTo);

    /// Publishes the context slots of innermostThread() (IStackSwitcher::publishContextSlots()): called
    /// wherever that changes, and nowhere is it changed without.
    void publishInnermost() noexcept;

    /// resume() with @p signal for the first thread of the chain.
    [[nodiscard]] std::expected<void, CallError> resumeWith(Thread& thread, fiber::ResumeSignal signal);

    /// What @p thread, a live one, does.
    [[nodiscard]] GuestThreadState stateOf(Thread const& thread) const noexcept;

    /// Tells the thread at @p place, just made, where it is kept, and names it.
    void admit(std::list<Thread>::iterator place) noexcept;

    /// Appends @p thread to the waiting list.
    void startWaiting(Thread& thread) noexcept;

    /// Takes @p thread out of the waiting list.
    void stopWaiting(Thread& thread) noexcept;

    /// The ready thread a tick resumes, by the configured order.
    /// @return It; null when none is ready.
    [[nodiscard]] Thread* pickReady() noexcept;

    /// One of the ready threads, by the seeded generator.
    /// @return It; null when none is ready.
    [[nodiscard]] Thread* randomReady() noexcept;

    /// The next number of the seeded generator (SplitMix64).
    [[nodiscard]] uint64_t nextRandom() noexcept;

    /// Releases an exited, parked or never started thread: its fiber's stack, if it has one, back to the
    /// pool, its record freed.
    void release(Thread& thread) noexcept;

    /// A fiber stack from the pool, charged to the budget.
    /// @return It; or FiberStackBytes past the budget, or FiberUnavailable when the system refused it.
    [[nodiscard]] std::expected<fiber::FiberStack, canonical::Trap> allocateStack();

    /// Gives @p thread a fiber on @p stack that runs its body once (Thread::run()), and the fiber's context.
    /// @param thread A thread with no fiber.
    /// @param stack The fiber's stack: the fiber's from here on, back in the pool on any failure.
    /// @return Nothing; or FiberUnavailable when the system refused the fiber, the thread left with none.
    /// @throws std::bad_alloc When the fiber cannot be stored; the thread is left with none.
    [[nodiscard]] std::expected<void, canonical::Trap> seat(Thread& thread, fiber::FiberStack stack);

    /// Takes back the worker fiber of @p thread, whose step parked on @p park: the stack goes back to the
    /// pool, and the thread waits on the park's predicate with no fiber.
    void park(Thread& thread, Park const& park) noexcept;

    SchedulerConfig _config;
    IStackSwitcher* _switcher;
    fiber::IFiberBackend* _backend;
    fiber::IFiberStackAllocator* _stacks;
    IHostCompletions* _completions;
    std::list<Thread> _threads {}; ///< The live threads, in the order they were made: O(1) to add and remove.
    Thread* _current = nullptr;    ///< The running thread; null on the host's stack.
    Thread* _hostThread = nullptr; ///< The innermost call's seatless thread on the host's stack, if any.
    Thread* _waitFirst = nullptr;  ///< The thread that began to wait first.
    Thread* _waitLast = nullptr;   ///< The thread that began to wait last.
    Mode _mode = Mode::Running;
    Hold _hold {};                            ///< What hold() keeps, while Held.
    uint64_t _random;                         ///< The seeded generator's state.
    uint64_t _lastId = HostStackThread.value; ///< The number of the thread made last.
};

/// A call on its caller's stack in progress while it lives (an inline call, a guest destructor, a `realloc`,
/// a core start function): its Task, begun on construction and ended (returned or trapped) on destruction,
/// and its seatless thread (Seatless), registered in its instance's thread table with its context slots [0,0]
/// (definitions.py's implicit thread of the call, Wasmtime 51's GuestThread). While it lives, the thread is
/// the innermost of the stack the call runs on (Scheduler::innermostThread()), and its task the current one:
/// the call borrows its caller's stack, never its caller's thread or task. Its task has no function, so a
/// `task.return` under it traps (TaskSynchronous): a sync-lifted export's, a start function's, and a guest
/// destructor's, which definitions.py's canon_resource_drop lifts synchronously. A thread its task made (a
/// destructor's `thread.new-indirect`) outlives it, and the task ends with the last of them
/// (TaskTable::endWhenThreadless()).
class TaskInProgress
{
    /// The key of the constructor, which only begin() and beginIn() make, once they made room for the thread:
    /// made by nobody else, and spent by the one construction it was made for.
    class Admitted
    {
        friend class TaskInProgress;
        Admitted() = default;

      public:
        Admitted(Admitted const&) = delete;
        Admitted(Admitted&&) = default;
        Admitted& operator=(Admitted const&) = delete;
        Admitted& operator=(Admitted&&) = delete;
        ~Admitted() = default;
    };

  public:
    /// Begins an exclusive task of @p instance in @p tasks, with its seatless thread, and makes that thread
    /// @p scheduler's innermost.
    /// @param tasks The table the task lives in; outlives it.
    /// @param scheduler The scheduler whose current stack the call runs on; outlives it.
    /// @param instance The callee's component instance, whose thread table the thread joins; outlives it.
    /// @return It; or Threads when that table holds its limit.
    /// @throws std::bad_alloc When the task or the thread cannot be stored; nothing is left behind.
    [[nodiscard]] static std::expected<TaskInProgress, canonical::Trap> begin(
        TaskTable& tasks, Scheduler& scheduler, ComponentInstanceState& instance);

    /// Begins what begin() does in @p slot, for a caller that keeps the TaskInProgress in place.
    /// @param slot Where it lives; empty.
    /// @param tasks The table the task lives in; outlives it.
    /// @param scheduler The scheduler whose current stack the call runs on; outlives it.
    /// @param instance The callee's component instance, whose thread table the thread joins; outlives it.
    /// @return Nothing; or Threads when that table holds its limit, @p slot left empty.
    /// @throws std::bad_alloc When the task or the thread cannot be stored; nothing is left behind.
    [[nodiscard]] static std::expected<void, canonical::Trap> beginIn(std::optional<TaskInProgress>& slot,
                                                                      TaskTable& tasks,
                                                                      Scheduler& scheduler,
                                                                      ComponentInstanceState& instance);

    /// What begin() and beginIn() make, once the instance's thread table has room for the thread; public for
    /// std::optional::emplace() and std::expected's in-place construction only, as nobody else has a key.
    TaskInProgress(Admitted, TaskTable& tasks, Scheduler& scheduler, ComponentInstanceState& instance);
    TaskInProgress(TaskInProgress const&) = delete;
    TaskInProgress& operator=(TaskInProgress const&) = delete;
    TaskInProgress(TaskInProgress&&) = delete;
    TaskInProgress& operator=(TaskInProgress&&) = delete;
    ~TaskInProgress();

    /// @return The task's id.
    [[nodiscard]] TaskId id() const noexcept { return _task->id(); }

  private:
    /// Makes room for the thread of a call of @p instance (definitions.py's register_thread: the table's room
    /// first, so that nothing is left behind a refusal).
    /// @return Nothing; or Threads when the instance's thread table holds its limit.
    [[nodiscard]] static std::expected<void, canonical::Trap> admit(ComponentInstanceState& instance);

    TaskTable* _tasks;
    Scheduler* _scheduler;
    ComponentInstanceState* _instance;
    Task* _task;
    std::optional<Thread> _thread; ///< Its seatless thread; released before the task ends.
    Thread* _enclosing; ///< The stack's innermost seatless thread before, restored when the call ends.
};

} // namespace isoline::component::runtime
