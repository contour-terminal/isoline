// SPDX-License-Identifier: Apache-2.0
#include <isoline/component/runtime/Scheduler.hpp>

#include <core/Assert.hpp>

#include <algorithm>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <tuple>
#include <utility>

#include <isoline/component/canonical/Trap.hpp>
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
}

std::expected<std::reference_wrapper<Thread>, Trap> Scheduler::createThread(Task& task, ThreadEntry entry)
{
    if (_threads.size() >= _config.maxThreads)
        return std::unexpected { trapOf(TrapCode::Threads, _config.maxThreads) };
    auto stack = _stacks->allocate(fiber::FiberStackConfig { .usableBytes = _config.stackBytes });
    if (!stack)
        return std::unexpected { refusalOf(stack.error(), _config.stackBudgetBytes) };
    auto place = _threads.end();
    auto main = std::function<void(fiber::Fiber&)> {};
    try
    {
        place = _threads.emplace(_threads.end(), *this, task, *stack, _config.nestingCap, std::move(entry));
        // It holds only the thread's address, which every standard library keeps in place.
        main = [self = &*place](fiber::Fiber& /*fiber*/) {
            self->_outcome = self->_entry(*self);
            self->_state = ThreadState::Exited;
        };
    }
    catch (...)
    {
        // The stack goes back with its charge.
        if (place != _threads.end())
            _threads.erase(place);
        _stacks->release(std::move(*stack));
        throw;
    }
    auto& thread = *place;
    thread._place = place;
    // From here on the stack is the fiber's: Fiber::create() gives it back to the pool on any failure.
    auto made = std::expected<std::unique_ptr<fiber::Fiber>, fiber::FiberError> {};
    try
    {
        made = fiber::Fiber::create(*_backend, std::move(*stack), std::move(main), *_stacks);
    }
    catch (...)
    {
        _threads.erase(place);
        throw;
    }
    if (!made)
    {
        _threads.erase(place);
        return std::unexpected { refusalOf(made.error(), _config.stackBudgetBytes) };
    }
    thread._fiber = std::move(*made);
    return std::ref(thread);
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
            stopWaiting(current);
        current._state = ThreadState::Running;
        current._life = Thread::Life::Started;
        current._resumer = _current;
        auto* const previous = std::exchange(_current, &current);
        auto const state = _switcher->resume(current._context, *current._fiber, signal);
        _current = previous;
        signal = fiber::ResumeSignal::Continue;
        next = std::exchange(current._switchTo, nullptr);
        if (state == fiber::FiberState::Finished)
        {
            auto outcome = std::move(current._outcome);
            release(current);
            if (!outcome)
                return outcome;
        }
    }
    return {};
}

std::expected<TickOutcome, CallError> Scheduler::tick()
{
    Require(_current == nullptr);
    drainCompletions();
    auto* const ready = pickReady();
    if (ready == nullptr)
        return TickOutcome::Idle;
    if (auto resumed = resume(*ready); !resumed)
        return std::unexpected { std::move(resumed.error()) };
    return TickOutcome::Ran;
}

std::expected<RunOutcome, CallError> Scheduler::runUntil(ReadyPredicate done)
{
    while (!isReady(done))
    {
        auto ticked = tick();
        if (!ticked)
            return std::unexpected { std::move(ticked.error()) };
        if (*ticked == TickOutcome::Idle)
            return RunOutcome::Idle;
    }
    return RunOutcome::Done;
}

std::expected<void, CallError> Scheduler::runInstanceUntil(uint32_t instance, ReadyPredicate done)
{
    while (!isReady(done))
    {
        drainCompletions();
        auto* const ready = firstReady(instance);
        if (ready == nullptr)
            return std::unexpected { CallError { trapOf(TrapCode::BlockSync) } };
        if (auto resumed = resume(*ready); !resumed)
            return resumed;
    }
    return {};
}

Thread* Scheduler::firstReady(std::optional<uint32_t> instance) const noexcept
{
    for (auto* thread = _waitFirst; thread != nullptr; thread = thread->_waitNext)
        if (isReady(thread->_ready) && (!instance || thread->task().instance() == *instance))
            return thread;
    return nullptr;
}

Thread* Scheduler::pickReady() noexcept
{
    switch (_config.concurrency.order())
    {
        case SchedulingOrder::Fifo: return firstReady(std::nullopt);
        case SchedulingOrder::SeededRandom: return randomReady();
    }
    std::unreachable();
}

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
    return nullptr;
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
    _unwinding = Unwinding::Yes;
    // Each pass releases the first live thread: a started one unwinds to its end (its blocks return
    // Unwound and suspend no more), a fresh one never runs.
    while (!_threads.empty())
    {
        auto& thread = _threads.front();
        if (thread._life == Thread::Life::Fresh)
        {
            release(thread);
            continue;
        }
        // Its outcome is the Unwound trap or what its entry made of it: nobody is left to report it to.
        std::ignore = resumeWith(thread, fiber::ResumeSignal::Unwind);
    }
    _unwinding = Unwinding::No;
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
    _stacks->release(fiber::Fiber::retire(std::move(thread._fiber)));
    _threads.erase(thread._place);
}

} // namespace isoline::component::runtime
