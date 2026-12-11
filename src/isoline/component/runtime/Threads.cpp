// SPDX-License-Identifier: Apache-2.0
#include <isoline/component/runtime/Threads.hpp>

#include <core/Assert.hpp>

#include <algorithm>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <utility>
#include <variant>

#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/runtime/Growth.hpp>
#include <isoline/component/runtime/Resources.hpp>
#include <isoline/component/runtime/Scheduler.hpp>
#include <isoline/component/runtime/Waitables.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::component::runtime
{

using canonical::Trap;
using canonical::TrapCode;
using canonical::trapOf;

namespace
{

    /// Whether @p task may enter @p instance (definitions.py's has_backpressure, negated).
    [[nodiscard]] bool mayEnter(Task const& task, ComponentInstanceState const& instance) noexcept
    {
        return instance.backpressure == 0 && (!task.needsExclusive() || instance.exclusiveThread == nullptr);
    }

    /// One ready function per predicate alternative.
    struct ReadyVisitor
    {
        [[nodiscard]] bool operator()(Always /*always*/) const noexcept { return true; }
        [[nodiscard]] bool operator()(NoBackpressure const& p) const noexcept
        {
            return mayEnter(*p.task, *p.instance);
        }
        [[nodiscard]] bool operator()(ExclusiveFree const& p) const noexcept
        {
            return p.instance->exclusiveThread == nullptr;
        }
        [[nodiscard]] bool operator()(CallbackWait const& p) const noexcept
        {
            return p.instance->exclusiveThread == nullptr
                   && (p.set->hasPendingEvent() || p.task->hasPendingCancel());
        }
        [[nodiscard]] bool operator()(SetHasEvent const& p) const noexcept
        {
            return p.set->hasPendingEvent();
        }
        [[nodiscard]] bool operator()(WaitableHasEvent const& p) const noexcept
        {
            return p.waitable->hasPendingEvent();
        }
        [[nodiscard]] bool operator()(SubtaskResolved const& p) const noexcept
        {
            return p.subtask->resolved();
        }
        [[nodiscard]] bool operator()(TaskResolved const& p) const noexcept
        {
            return p.task->state() == Task::State::Resolved;
        }
    };

} // namespace

bool isReady(ReadyPredicate const& predicate) noexcept
{
    return std::visit(ReadyVisitor {}, predicate);
}

void Task::bindImplicitThread(Thread& thread) noexcept
{
    ISOLINE_PRECONDITION(_implicitThread == nullptr);
    _implicitThread = &thread;
}

std::expected<void, Trap> Task::checkResolvable() const
{
    if (_state == State::Resolved)
        return std::unexpected { trapOf(TrapCode::TaskResolved) };
    if (borrowCount != 0)
        return std::unexpected { trapOf(TrapCode::BorrowOutstanding) };
    return {};
}

std::expected<void, Trap> Task::resolve()
{
    if (auto resolvable = checkResolvable(); !resolvable)
        return resolvable;
    _state = State::Resolved;
    return {};
}

std::expected<CallArguments, CallError> Task::start()
{
    Require(_caller != nullptr && _state == State::Initial);
    _state = State::Started;
    return _caller->start();
}

std::expected<void, CallError> Task::returnResult(canonical::Values result)
{
    Require(_caller != nullptr);
    if (auto resolvable = checkResolvable(); !resolvable)
        return std::unexpected { CallError { std::move(resolvable.error()) } };
    if (auto resolved = _caller->resolve(std::move(result)); !resolved)
        return resolved;
    _state = State::Resolved;
    return {};
}

std::expected<void, CallError> Task::cancel()
{
    Require(_caller != nullptr);
    if (_state != State::CancelDelivered)
        return std::unexpected { CallError { trapOf(TrapCode::TaskNotCancelled) } };
    if (auto resolvable = checkResolvable(); !resolvable)
        return std::unexpected { CallError { std::move(resolvable.error()) } };
    if (auto resolved = _caller->resolve(std::nullopt); !resolved)
        return resolved;
    _state = State::Resolved;
    return {};
}

void Task::markPendingCancel() noexcept
{
    ISOLINE_PRECONDITION(_state == State::Initial || _state == State::Started);
    _state = State::PendingCancel;
}

CancelDelivery Task::deliverPendingCancel() noexcept
{
    if (!hasPendingCancel())
        return CancelDelivery::NonePending;
    _state = State::CancelDelivered;
    return CancelDelivery::Delivered;
}

Task& TaskTable::begin(uint32_t instance, TaskExclusivity exclusivity)
{
    return start(instance, exclusivity, nullptr);
}

Task& TaskTable::begin(uint32_t instance, TaskExclusivity exclusivity, ITaskCaller& caller)
{
    return start(instance, exclusivity, &caller);
}

Task& TaskTable::start(uint32_t instance, TaskExclusivity exclusivity, ITaskCaller* caller)
{
    // So that end() never allocates.
    _free.reserve(RecycledRecords);
    auto const id = TaskId { _next };
    auto task = Task { id, instance, exclusivity, caller };
    auto place = _tasks.end();
    if (_free.empty())
        place = _tasks.try_emplace(id.value, task).first;
    else
    {
        // A failed insertion (a rehash out of memory) leaves the record where it was.
        auto& record = _free.back();
        record.key() = id.value;
        record.mapped() = task;
        place = _tasks.insert(std::move(record)).position;
        _free.pop_back();
    }
    ++_next;
    return place->second;
}

Task* TaskTable::find(TaskId id) noexcept
{
    auto const found = _tasks.find(id.value);
    return found != _tasks.end() ? &found->second : nullptr;
}

std::expected<void, Trap> TaskTable::resolve(TaskId id)
{
    auto* const task = find(id);
    Require(task != nullptr);
    return task->resolve();
}

void TaskTable::end(TaskId id) noexcept
{
    auto const found = _tasks.find(id.value);
    auto const none = _tasks.end();
    ISOLINE_PRECONDITION(found != none);
    ISOLINE_PRECONDITION(found->second._threadCount == 0);
    auto record = _tasks.extract(found);
    if (_free.size() < RecycledRecords)
        _free.push_back(std::move(record));
}

void TaskTable::endAll() noexcept
{
    ISOLINE_PRECONDITION(std::ranges::all_of(
        _tasks, [](Records::value_type const& entry) noexcept { return entry.second._threadCount == 0; }));
    _tasks.clear();
}

Thread::Thread(Scheduler& scheduler,
               Task& task,
               fiber::FiberStack const& stack,
               std::optional<uint32_t> nestingCap,
               ThreadEntry entry) noexcept:
    _scheduler { &scheduler },
    _task { &task },
    _context { scheduler._switcher->fiberContext(stack, nestingCap) },
    _entry { std::move(entry) }
{
    ++_task->_threadCount;
}

Thread::~Thread()
{
    --_task->_threadCount;
    if (_task->_implicitThread == this)
        _task->_implicitThread = nullptr;
}

bool Thread::ready() const noexcept
{
    return _state == ThreadState::Waiting && isReady(_ready);
}

ISOLINE_FIBER_SWITCH_SITE std::expected<WaitOutcome, Trap> Thread::block(std::optional<ReadyPredicate> ready,
                                                                         Thread* switchTo,
                                                                         Cancellable cancellable)
{
    // Checked before anything changes: a thread blocks only on its own fiber.
    Require(_scheduler->_current == this);
    // The store unwinds: no frame of a thread suspends again.
    if (_scheduler->_unwinding == Scheduler::Unwinding::Yes)
        return std::unexpected { trapOf(TrapCode::Unwound) };
    if (cancellable == Cancellable::Yes && _task->deliverPendingCancel() == CancelDelivery::Delivered)
        return WaitOutcome::Cancelled;
    if (ready)
        startWaiting(*ready);
    else
        _state = ThreadState::Suspended;
    _switchTo = switchTo;
    _cancellable = cancellable;
    auto const signal = _fiber->suspend();
    _cancellable = Cancellable::No;
    if (signal == fiber::ResumeSignal::Unwind)
        return std::unexpected { trapOf(TrapCode::Unwound) };
    if (cancellable == Cancellable::Yes && _task->deliverPendingCancel() == CancelDelivery::Delivered)
        return WaitOutcome::Cancelled;
    return WaitOutcome::Resumed;
}

void Thread::startWaiting(ReadyPredicate ready) noexcept
{
    _ready = ready;
    _state = ThreadState::Waiting;
    _scheduler->startWaiting(*this);
}

std::expected<WaitOutcome, Trap> Thread::suspend(Cancellable cancellable)
{
    return block(std::nullopt, nullptr, cancellable);
}

std::expected<WaitOutcome, Trap> Thread::waitUntil(ReadyPredicate ready, Cancellable cancellable)
{
    return block(ready, nullptr, cancellable);
}

std::expected<WaitOutcome, Trap> Thread::yield(Cancellable cancellable)
{
    return waitUntil(Always {}, cancellable);
}

std::expected<WaitOutcome, Trap> Thread::suspendThenResume(Thread& other, Cancellable cancellable)
{
    Require(other._state == ThreadState::Suspended);
    return block(std::nullopt, &other, cancellable);
}

std::expected<WaitOutcome, Trap> Thread::yieldThenResume(Thread& other, Cancellable cancellable)
{
    Require(other._state == ThreadState::Suspended);
    return block(Always {}, &other, cancellable);
}

std::expected<WaitOutcome, Trap> Thread::suspendThenPromote(Thread& other, Cancellable cancellable)
{
    return block(std::nullopt, other.ready() ? &other : nullptr, cancellable);
}

std::expected<WaitOutcome, Trap> Thread::yieldThenPromote(Thread& other, Cancellable cancellable)
{
    return block(Always {}, other.ready() ? &other : nullptr, cancellable);
}

void Thread::resumeLater() noexcept
{
    ISOLINE_PRECONDITION(_state == ThreadState::Suspended);
    startWaiting(Always {});
}

std::expected<uint32_t, Trap> ThreadIndexTable::add(Thread& thread)
{
    Require(!thread._index.has_value());
    if (_live >= _limit)
        return std::unexpected { trapOf(TrapCode::Threads, _limit) };
    // Both grow, geometrically, before anything changes, so that remove() never allocates.
    reserveOneMore(_slots);
    if (_free.capacity() < _slots.capacity())
        _free.reserve(_slots.capacity());
    auto index = uint32_t { 0 };
    if (_free.empty())
    {
        index = static_cast<uint32_t>(_slots.size());
        _slots.push_back(&thread);
    }
    else
    {
        index = _free.back();
        _free.pop_back();
        _slots[index] = &thread;
    }
    ++_live;
    thread._index = index;
    return index;
}

Thread* ThreadIndexTable::at(uint32_t index) const noexcept
{
    return index != 0 && index < _slots.size() ? _slots[index] : nullptr;
}

void ThreadIndexTable::remove(Thread& thread) noexcept
{
    auto const registered = thread._index;
    ISOLINE_PRECONDITION(registered.has_value() && at(registered.value_or(0)) == &thread);
    auto const index = registered.value_or(0);
    _slots[index] = nullptr;
    _free.push_back(index);
    --_live;
    thread._index.reset();
}

} // namespace isoline::component::runtime
