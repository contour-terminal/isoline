// SPDX-License-Identifier: Apache-2.0
#include <isoline/component/runtime/Scheduler.hpp>

#include <core/Assert.hpp>

#include <algorithm>
#include <cstdint>
#include <exception>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <ranges>
#include <tuple>
#include <utility>
#include <variant>

#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/runtime/Resources.hpp>
#include <isoline/fiber/FiberError.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::component::runtime
{

using canonical::Trap;
using canonical::TrapCode;
using canonical::trapOf;

namespace
{

    /// The trap of a refused fiber stack or fiber: the budget's, or the system's.
    [[nodiscard]] Trap refusalOf(fiber::FiberError error, uint64_t budgetBytes)
    {
        if (error == fiber::FiberError::BudgetSpent)
            return trapOf(TrapCode::FiberStackBytes, budgetBytes);
        return trapOf(TrapCode::FiberUnavailable, fiber::describe(error));
    }

} // namespace

Scheduler::~Scheduler()
{
    ISOLINE_PRECONDITION(_threads.empty());
    // No thread's context slots stay published: the store outlives them.
    ISOLINE_PRECONDITION(innermostThread() == nullptr);
}

Thread* Scheduler::innermostThread() const noexcept
{
    return _current != nullptr ? _current->innermostThread() : _hostThread;
}

Task* Scheduler::currentTask() const noexcept
{
    auto const* const thread = innermostThread();
    return thread != nullptr ? &thread->task() : nullptr;
}

Thread* Scheduler::exchangeInnermost(Thread* seatless) noexcept
{
    ISOLINE_PRECONDITION(seatless == nullptr || std::holds_alternative<Seatless>(seatless->_body));
    auto* const enclosing = std::exchange(_current != nullptr ? _current->_innermost : _hostThread, seatless);
    publishInnermost();
    return enclosing;
}

void Scheduler::publishInnermost() noexcept
{
    auto* const thread = innermostThread();
    _switcher->publishContextSlots(thread != nullptr ? thread->storage().data() : nullptr);
}

std::expected<std::reference_wrapper<Thread>, Trap> Scheduler::createThread(Task& task, ThreadEntry entry)
{
    if (_threads.size() >= _config.maxThreads)
        return std::unexpected { trapOf(TrapCode::Threads, _config.maxThreads) };
    auto stack = allocateStack();
    if (!stack)
        return std::unexpected { std::move(stack.error()) };
    auto place = _threads.end();
    try
    {
        place = _threads.emplace(
            _threads.end(), *this, task, ThreadBody { std::in_place_type<ThreadEntry>, std::move(entry) });
    }
    catch (...)
    {
        // The stack goes back with its charge.
        _stacks->release(std::move(*stack));
        throw;
    }
    admit(place);
    // From here on the stack is the fiber's: seat() gives it back to the pool on any failure.
    auto seated = std::expected<void, Trap> {};
    try
    {
        seated = seat(*place, std::move(*stack));
    }
    catch (...)
    {
        _threads.erase(place);
        throw;
    }
    if (!seated)
    {
        _threads.erase(place);
        return std::unexpected { std::move(seated.error()) };
    }
    return std::ref(*place);
}

std::expected<std::reference_wrapper<Thread>, Trap> Scheduler::createWorkerThread(Task& task, ThreadStep step)
{
    if (_threads.size() >= _config.maxThreads)
        return std::unexpected { trapOf(TrapCode::Threads, _config.maxThreads) };
    auto const place = _threads.emplace(
        _threads.end(), *this, task, ThreadBody { std::in_place_type<ThreadStep>, std::move(step) });
    admit(place);
    return std::ref(*place);
}

std::expected<std::reference_wrapper<Thread>, Trap> Scheduler::createStagedThread(Task& task,
                                                                                  ThreadEntry entry,
                                                                                  ReadyPredicate ready)
{
    if (_threads.size() >= _config.maxThreads)
        return std::unexpected { trapOf(TrapCode::Threads, _config.maxThreads) };
    auto const place = _threads.emplace(
        _threads.end(), *this, task, ThreadBody { std::in_place_type<ThreadEntry>, std::move(entry) });
    admit(place);
    place->startWaiting(ready);
    return std::ref(*place);
}

void Scheduler::releaseFiberless(Thread& thread) noexcept
{
    ISOLINE_PRECONDITION(thread._state == ThreadState::Waiting && !thread._seat);
    release(thread);
}

std::expected<fiber::FiberStack, Trap> Scheduler::allocateStack()
{
    auto stack = _stacks->allocate(fiber::FiberStackConfig { .usableBytes = _config.stackBytes });
    if (!stack)
        return std::unexpected { refusalOf(stack.error(), _config.stackBudgetBytes) };
    return std::move(*stack);
}

std::expected<void, Trap> Scheduler::seat(Thread& thread, fiber::FiberStack stack)
{
    Require(!thread._seat.has_value());
    // It holds only the thread's address, which every standard library keeps in place: nothing is allocated.
    auto main = std::function<void(fiber::Fiber&)> { [self = &thread](fiber::Fiber& /*fiber*/) {
        // Nothing may leave a fiber's entry (Fiber::run() is noexcept): what its body throws crosses the
        // switch in an exception_ptr, which resumeWith() rethrows on the resuming side (#240 item 4).
        try
        {
            self->_outcome = self->run();
            if (!self->_outcome || !*self->_outcome)
                self->_state = ThreadState::Exited;
        }
        catch (...)
        {
            self->_escaped = std::current_exception();
            self->_state = ThreadState::Exited;
        }
    } };
    thread._seat.emplace(*_switcher, stack, _config.nestingCap);
    // Fiber::create() gives the stack back to the pool on any failure, a throw included.
    auto made = std::expected<std::unique_ptr<fiber::Fiber>, fiber::FiberError> {};
    try
    {
        made = fiber::Fiber::create(*_backend, std::move(stack), std::move(main), *_stacks);
    }
    catch (...)
    {
        thread._seat.reset();
        throw;
    }
    if (!made)
    {
        thread._seat.reset();
        return std::unexpected { refusalOf(made.error(), _config.stackBudgetBytes) };
    }
    thread._seat->fiber = std::move(*made);
    return {};
}

void Scheduler::park(Thread& thread, Park const& park) noexcept
{
    _stacks->release(fiber::Fiber::retire(std::move(thread._seat->fiber)));
    thread._seat.reset();
    thread._cancellable = park.cancellable;
    thread.startWaiting(park.ready);
}

std::expected<void, CallError> Scheduler::resume(Thread& thread)
{
    return resumeWith(thread, fiber::ResumeSignal::Continue);
}

ISOLINE_FIBER_SWITCH_SITE std::expected<void, CallError> Scheduler::resumeWith(Thread& thread,
                                                                               fiber::ResumeSignal signal)
{
    // D1: one loop per resumer. A thread that suspends with a thread to switch to hands it to this loop,
    // which resumes it next: the host stack never grows by a frame per hop.
    auto* next = &thread;
    while (next != nullptr)
    {
        auto& current = *next;
        Require(current._state == ThreadState::Suspended || current._state == ThreadState::Waiting);
        if (current._state == ThreadState::Waiting)
        {
            // Out of the waiting list once: a release of it below must not unlink it again.
            stopWaiting(current);
            current._state = ThreadState::Suspended;
        }
        if (!current._seat)
        {
            // A staged thread starting, or a worker-fiber thread between core calls (D1): a fiber from the
            // pool, the staged thread's for life, the worker's for this core call.
            current._cancellable = Cancellable::No;
            auto seated = allocateStack().and_then(
                [&](fiber::FiberStack stack) { return seat(current, std::move(stack)); });
            if (!seated)
            {
                release(current);
                return std::unexpected { CallError { std::move(seated.error()) } };
            }
        }
        current._state = ThreadState::Running;
        current._life = Thread::Life::Started;
        current._resumer = _current;
        auto* const previous = std::exchange(_current, &current);
        publishInnermost();
        auto const state = _switcher->resume(current._seat->context, *current._seat->fiber, signal);
        _current = previous;
        publishInnermost();
        signal = fiber::ResumeSignal::Continue;
        next = std::exchange(current._switchTo, nullptr);
        if (state == fiber::FiberState::Finished)
        {
            if (auto escaped = std::exchange(current._escaped, nullptr))
            {
                release(current);
                // At teardown it is dropped, as an outcome is: unwindAll() is noexcept.
                if (_mode != Mode::Unwinding)
                    std::rethrow_exception(escaped);
                continue;
            }
            auto outcome = std::move(current._outcome);
            if (outcome && *outcome)
            {
                // A worker-fiber thread's step parked: its fiber goes back, and it waits with none.
                park(current, **outcome);
                continue;
            }
            release(current);
            if (!outcome)
                return std::unexpected { std::move(outcome.error()) };
        }
    }
    return {};
}

std::expected<TickOutcome, CallError> Scheduler::tick()
{
    Require(_current == nullptr);
    if (auto drained = _completions->drain(); !drained)
        return std::unexpected { std::move(drained.error()) };
    auto* const ready = pickReady();
    if (ready == nullptr)
    {
        // Read after the drain: a posted completion stays outstanding until its work ends it. A wait
        // suspended on a fiber may end without the host: a notify from another thread, or its deadline.
        auto const awaiting = _completions->outstanding() != 0 || suspendedWaits(std::nullopt).count != 0;
        return awaiting ? TickOutcome::AwaitingHost : TickOutcome::Idle;
    }
    if (auto resumed = resume(*ready); !resumed)
        return std::unexpected { std::move(resumed.error()) };
    return TickOutcome::Ran;
}

std::expected<RunOutcome, CallError> Scheduler::runUntil(ReadyPredicate done)
{
    return runUntil(done, isoline::runtime::MonotonicForever);
}

std::expected<RunOutcome, CallError> Scheduler::runUntil(ReadyPredicate done,
                                                         isoline::runtime::MonotonicTime deadline)
{
    while (!isReady(done))
    {
        auto const ticked = tick();
        if (!ticked)
            return std::unexpected { ticked.error() };
        // A tick that resumed nothing may have run the completion that made it hold.
        if (*ticked == TickOutcome::Ran || isReady(done))
            continue;
        if (*ticked == TickOutcome::Idle)
            return RunOutcome::Idle;
        // Read only for a finite deadline: a loop that never times out reads no clock.
        if (deadline != isoline::runtime::MonotonicForever && _completions->now() >= deadline)
            return RunOutcome::TimedOut;
        auto suspended = suspendedWaits(std::nullopt);
        suspended.earliestDeadline = std::min(suspended.earliestDeadline, deadline);
        if (auto waited = _completions->wait(suspended); !waited)
            return std::unexpected { std::move(waited.error()) };
    }
    return RunOutcome::Done;
}

std::expected<void, CallError> Scheduler::runInstanceUntil(uint32_t instance, ReadyPredicate done)
{
    return runOnlyUntil(instance, Resumes::InstanceThreads, done);
}

std::expected<void, CallError> Scheduler::runHostCallsUntil(uint32_t instance, ReadyPredicate done)
{
    return runOnlyUntil(instance, Resumes::Nothing, done);
}

std::expected<void, CallError> Scheduler::runOnlyUntil(uint32_t instance,
                                                       Resumes resumes,
                                                       ReadyPredicate done)
{
    while (!isReady(done))
    {
        if (_mode == Mode::Held) [[unlikely]]
        {
            // What the host completed is for after the stop, and no thread from before it runs.
            auto* const made = resumes == Resumes::InstanceThreads ? firstReadySinceHold(instance) : nullptr;
            if (made == nullptr)
                return std::unexpected { CallError { refuseWait() } };
            if (auto resumed = resume(*made); !resumed)
                return resumed;
            continue;
        }
        if (auto drained = _completions->drain(); !drained)
            return drained;
        if (isReady(done))
            break;
        auto* const ready = resumes == Resumes::InstanceThreads ? firstReady(instance) : nullptr;
        if (ready != nullptr)
        {
            if (auto resumed = resume(*ready); !resumed)
                return resumed;
            continue;
        }
        // Another instance's host call may make only its own threads ready, which this loop does not run; a
        // wait suspended on one of the instance's fibers may end without the host, if the loop resumes them.
        auto const suspended =
            resumes == Resumes::InstanceThreads ? suspendedWaits(instance) : SuspendedWaits {};
        if (_completions->outstandingOf(instance) == 0 && suspended.count == 0)
            return std::unexpected { CallError { trapOf(TrapCode::BlockSync) } };
        if (auto waited = _completions->wait(suspended); !waited)
            return waited;
    }
    return {};
}

void Scheduler::hold() noexcept
{
    ISOLINE_PRECONDITION(_mode == Mode::Running);
    _mode = Mode::Held;
    _hold = Hold { .stopped = _current, .newest = _threads.empty() ? nullptr : &_threads.back() };
}

void Scheduler::letGo() noexcept
{
    ISOLINE_PRECONDITION(_mode == Mode::Held);
    _mode = Mode::Running;
}

Trap Scheduler::refuseWait()
{
    Require(_mode == Mode::Held);
    _hold.refusal = WaitRefusal::Refused;
    return trapOf(TrapCode::BlockSync);
}

void Scheduler::unwindMadeSinceHold() noexcept
{
    ISOLINE_PRECONDITION(_mode == Mode::Held);
    _mode = Mode::Unwinding;
    // No older one is released meanwhile, as none runs.
    while (!_threads.empty() && &_threads.back() != _hold.newest)
        unwind(_threads.back());
    _mode = Mode::Held;
}

void Scheduler::keepMadeSinceHold() noexcept
{
    ISOLINE_PRECONDITION(_mode == Mode::Held);
    _hold.newest = _threads.empty() ? nullptr : &_threads.back();
}

WaitRefusal Scheduler::takeRefusal() noexcept
{
    return std::exchange(_hold.refusal, WaitRefusal::None);
}

bool Scheduler::isMadeSinceHold(Thread const& thread) const noexcept
{
    // In the order they were made; no older one is released while they are held, as none runs.
    for (auto const& each: _threads | std::views::reverse)
    {
        if (&each == _hold.newest)
            return false;
        if (&each == &thread)
            return true;
    }
    return false; // uncovered(unreachable)
}

Thread* Scheduler::firstReadySinceHold(uint32_t instance) const noexcept
{
    auto const isOne = [&](Thread const& thread) {
        return thread.task().instance() == instance && thread.index().has_value() && isReady(thread._ready)
               && isMadeSinceHold(thread);
    };
    auto* thread = _waitFirst;
    while (thread != nullptr && !isOne(*thread))
        thread = thread->_waitNext;
    return thread;
}

std::optional<std::expected<WaitOutcome, Trap>> Scheduler::endBlockAtOnce(Thread const& thread,
                                                                          WaitsForTurn waitsForTurn,
                                                                          Thread const* switchTo)
{
    using Ended = std::expected<WaitOutcome, Trap>;
    // The store unwinds: no frame of a thread suspends again.
    if (_mode == Mode::Unwinding)
        return Ended { std::unexpect, trapOf(TrapCode::Unwound) };
    if (switchTo != nullptr && !isMadeSinceHold(*switchTo))
        return Ended { std::unexpect, refuseWait() };
    if (&thread != _hold.stopped)
        return std::nullopt;
    if (waitsForTurn == WaitsForTurn::Yes && switchTo == nullptr)
        return Ended { WaitOutcome::Resumed };
    return Ended { std::unexpect, refuseWait() };
}

GuestThreadState Scheduler::stateOf(Thread const& thread) const noexcept
{
    if (&thread == _current)
        return GuestThreadState::Running;
    if (thread.ready())
        return GuestThreadState::Ready;
    // One that runs without being the current one resumed that, and waits for it.
    return thread.state() == ThreadState::Suspended ? GuestThreadState::Suspended : GuestThreadState::Waiting;
}

void Scheduler::admit(std::list<Thread>::iterator place) noexcept
{
    place->_place = place;
    place->_id = GuestThreadId { .value = ++_lastId };
}

Thread* Scheduler::firstReady(std::optional<uint32_t> instance) const noexcept
{
    // With an instance, definitions.py picks from inst.threads (2122-2125): only a thread that entered it,
    // which has an index there; one still waiting to enter has none.
    for (auto* thread = _waitFirst; thread != nullptr; thread = thread->_waitNext)
        if (isReady(thread->_ready)
            && (!instance || (thread->task().instance() == *instance && thread->index().has_value())))
            return thread;
    return nullptr;
}

SuspendedWaits Scheduler::suspendedWaits(std::optional<uint32_t> instance) const noexcept
{
    auto waits = SuspendedWaits {};
    for (auto const* thread = _waitFirst; thread != nullptr; thread = thread->_waitNext)
    {
        auto const* const wait = std::get_if<AtomicWaitEnded>(&thread->_ready);
        if (wait == nullptr
            || (instance && (thread->task().instance() != *instance || !thread->index().has_value())))
            continue;
        ++waits.count;
        if (wait->deadline->isFinite())
            waits.earliestDeadline = std::min(waits.earliestDeadline, wait->deadline->until);
    }
    return waits;
}

Thread* Scheduler::pickReady() noexcept
{
    switch (_config.concurrency.order())
    {
        case SchedulingOrder::Fifo: return firstReady(std::nullopt);
        case SchedulingOrder::SeededRandom: return randomReady();
    }
    // uncovered-begin(exhaustive-switch)
    std::unreachable();
}
// uncovered-end(exhaustive-switch)

Thread* Scheduler::randomReady() noexcept
{
    auto candidates = uint64_t { 0 };
    for (auto const* thread = _waitFirst; thread != nullptr; thread = thread->_waitNext)
        candidates += isReady(thread->_ready) ? 1U : 0U;
    if (candidates == 0)
        return nullptr;
    // The pick-th ready one: pick < candidates, so the walk always finds it.
    auto pick = nextRandom() % candidates;
    for (auto* thread = _waitFirst; thread != nullptr; thread = thread->_waitNext)
        if (isReady(thread->_ready) && pick-- == 0)
            return thread;
    return nullptr; // uncovered(unreachable)
}

uint64_t Scheduler::nextRandom() noexcept
{
    // SplitMix64 (Steele, Lea, Flood 2014): a full-period generator any seed starts.
    _random += 0x9e3779b97f4a7c15U;
    auto mixed = _random;
    mixed = (mixed ^ (mixed >> 30U)) * 0xbf58476d1ce4e5b9U;
    mixed = (mixed ^ (mixed >> 27U)) * 0x94d049bb133111ebU;
    return mixed ^ (mixed >> 31U);
}

void Scheduler::unwindAll() noexcept
{
    ISOLINE_PRECONDITION(_current == nullptr);
    _mode = Mode::Unwinding;
    // Each pass releases the first live thread: a started one unwinds to its end (its blocks return
    // Unwound and suspend no more), a fresh one never runs, and a parked worker-fiber thread has no frames.
    while (!_threads.empty())
        unwind(_threads.front());
    _mode = Mode::Running;
}

void Scheduler::unwind(Thread& thread) noexcept
{
    if (thread._life == Thread::Life::Fresh || !thread._seat)
    {
        release(thread);
        return;
    }
    // Its outcome is the Unwound trap or what its entry made of it, or what its entry threw: nobody is left
    // to report either to.
    std::ignore = resumeWith(thread, fiber::ResumeSignal::Unwind);
}

void Scheduler::startWaiting(Thread& thread) noexcept
{
    thread._waitPrevious = _waitLast;
    thread._waitNext = nullptr;
    if (_waitLast != nullptr)
        _waitLast->_waitNext = &thread;
    else
        _waitFirst = &thread;
    _waitLast = &thread;
}

void Scheduler::stopWaiting(Thread& thread) noexcept
{
    if (thread._waitPrevious != nullptr)
        thread._waitPrevious->_waitNext = thread._waitNext;
    else
        _waitFirst = thread._waitNext;
    if (thread._waitNext != nullptr)
        thread._waitNext->_waitPrevious = thread._waitPrevious;
    else
        _waitLast = thread._waitPrevious;
    thread._waitPrevious = nullptr;
    thread._waitNext = nullptr;
}

void Scheduler::release(Thread& thread) noexcept
{
    if (thread._state == ThreadState::Waiting)
        stopWaiting(thread);
    if (thread._seat)
        _stacks->release(fiber::Fiber::retire(std::move(thread._seat->fiber)));
    _threads.erase(thread._place);
}

std::expected<TaskInProgress, Trap> TaskInProgress::begin(TaskTable& tasks,
                                                          Scheduler& scheduler,
                                                          ComponentInstanceState& instance)
{
    if (auto admitted = admit(instance); !admitted)
        return std::unexpected { std::move(admitted.error()) };
    return std::expected<TaskInProgress, Trap> { std::in_place, Admitted {}, tasks, scheduler, instance };
}

std::expected<void, Trap> TaskInProgress::beginIn(std::optional<TaskInProgress>& slot,
                                                  TaskTable& tasks,
                                                  Scheduler& scheduler,
                                                  ComponentInstanceState& instance)
{
    if (auto admitted = admit(instance); !admitted)
        return std::unexpected { std::move(admitted.error()) };
    slot.emplace(Admitted {}, tasks, scheduler, instance);
    return {};
}

std::expected<void, Trap> TaskInProgress::admit(ComponentInstanceState& instance)
{
    return instance.threads.reserveOne();
}

TaskInProgress::TaskInProgress(Admitted /*admitted*/,
                               TaskTable& tasks,
                               Scheduler& scheduler,
                               ComponentInstanceState& instance):
    _tasks { &tasks },
    _scheduler { &scheduler },
    _instance { &instance },
    _task { &tasks.begin(instance.number, TaskExclusivity::Exclusive) },
    _thread { std::in_place, scheduler, *_task, ThreadBody { std::in_place_type<Seatless> } },
    _enclosing { scheduler.exchangeInnermost(&*_thread) }
{
    // begin() made room: neither a refusal nor an allocation.
    auto const registered = instance.threads.add(*_thread);
    Require(registered.has_value());
}

TaskInProgress::~TaskInProgress()
{
    std::ignore = _scheduler->exchangeInnermost(_enclosing);
    _instance->threads.remove(*_thread);
    _thread.reset();
    _tasks->endWhenThreadless(_task->id());
}

} // namespace isoline::component::runtime
