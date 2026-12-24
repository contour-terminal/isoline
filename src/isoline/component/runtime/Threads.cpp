// SPDX-License-Identifier: Apache-2.0
#include <isoline/component/runtime/Threads.hpp>

#include <core/Assert.hpp>
#include <core/Overloaded.hpp>

#include <algorithm>
#include <atomic>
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

    /// The trap of a task with no caller to report to: one whose caller went away (detachCaller()). Only a
    /// task on threads of its own has one to lose (checked).
    [[nodiscard]] Trap detachedTrap(LiftedFunction const* function)
    {
        Require(function != nullptr);
        return trapOf(TrapCode::CannotEnter);
    }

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
            // One that ended resolved, or ended with its thread's error, which that thread's resumer reports.
            auto const* task = p.tasks->find(p.task);
            return task == nullptr || task->state() == Task::State::Resolved;
        }
        [[nodiscard]] bool operator()(AtomicWaitEnded const& p) const noexcept
        {
            // As a waiter's park checks (IAtomicWaiter::park()): the record and the interrupt first, the
            // clock only for a finite deadline.
            return p.record->state.load(std::memory_order_acquire) != isoline::runtime::WaitState::Queued
                   || p.interrupter->state() == isoline::runtime::InterruptState::Interrupted
                   || (p.deadline->isFinite() && p.clock->now() >= p.deadline->until);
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

std::expected<PassedValues, CallError> Task::start()
{
    Require(_state == State::Initial);
    if (_caller == nullptr)
        return std::unexpected { CallError { detachedTrap(_function) } };
    _state = State::Started;
    return _caller->start();
}

std::expected<void, CallError> Task::returnResult(PassedValues result)
{
    // A resolved task's caller may have gone since (D15): it traps TaskResolved, whatever became of it.
    if (auto resolvable = checkResolvable(); !resolvable)
        return std::unexpected { CallError { std::move(resolvable.error()) } };
    if (_caller == nullptr)
        return std::unexpected { CallError { detachedTrap(_function) } };
    if (auto resolved = _caller->resolve(std::move(result)); !resolved)
        return resolved;
    _state = State::Resolved;
    return {};
}

std::expected<void, CallError> Task::cancel()
{
    // definitions.py's Task.cancel checks the task itself first, as returnResult() does.
    if (_state != State::CancelDelivered)
        return std::unexpected { CallError { trapOf(TrapCode::TaskNotCancelled) } };
    if (auto resolvable = checkResolvable(); !resolvable)
        return std::unexpected { CallError { std::move(resolvable.error()) } };
    if (_caller == nullptr)
        return std::unexpected { CallError { detachedTrap(_function) } };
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
    return insert(Task { TaskId { _next }, instance, exclusivity, nullptr });
}

Task& TaskTable::begin(uint32_t instance, TaskExclusivity exclusivity, ITaskCaller& caller)
{
    return insert(Task { TaskId { _next }, instance, exclusivity, &caller });
}

Task& TaskTable::begin(uint32_t instance,
                       TaskExclusivity exclusivity,
                       ITaskCaller& caller,
                       LiftedFunction const& function)
{
    return insert(Task { TaskId { _next }, instance, exclusivity, caller, function, *this });
}

Task& TaskTable::insert(Task const& task)
{
    // So that end() never allocates.
    _free.reserve(RecycledRecords);
    auto const id = task.id();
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

Task const* TaskTable::find(TaskId id) const noexcept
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

void TaskTable::endWhenThreadless(TaskId id) noexcept
{
    auto* const task = find(id);
    ISOLINE_PRECONDITION(task != nullptr);
    if (task->_threadCount == 0)
        end(id);
    else
        task->_endsIn = this;
}

void TaskTable::endAll() noexcept
{
    ISOLINE_PRECONDITION(std::ranges::all_of(
        _tasks, [](Records::value_type const& entry) noexcept { return entry.second._threadCount == 0; }));
    _tasks.clear();
}

Thread::FiberSeat::FiberSeat(IStackSwitcher const& switcher,
                             fiber::FiberStack const& stack,
                             std::optional<uint32_t> nestingCap):
    context { switcher.fiberContext(stack, nestingCap) }
{
}

Thread::Thread(Scheduler& scheduler, Task& task, ThreadBody body) noexcept:
    _scheduler { &scheduler },
    _task { &task },
    _body { std::move(body) },
    _state { std::holds_alternative<Seatless>(_body) ? ThreadState::Running : ThreadState::Suspended }
{
    ++_task->_threadCount;
}

Thread::~Thread()
{
    // A step's loop state undoes its effects on the instance (its thread-table index, its set wait) while
    // the thread is whole.
    _body.emplace<ThreadEntry>();
    --_task->_threadCount;
    if (_task->_implicitThread == this)
        _task->_implicitThread = nullptr;
    // A task on threads of its own ends with its last one, resolved or not.
    if (_task->_threadCount == 0 && _task->_endsIn != nullptr)
        _task->_endsIn->end(_task->_id);
}

std::expected<std::optional<Park>, CallError> Thread::run()
{
    if (auto* const entry = std::get_if<ThreadEntry>(&_body))
        return (*entry)(*this).transform([] { return std::optional<Park> {}; });
    // A seatless thread runs nothing of its own: no scheduler resumes it.
    auto* const step = std::get_if<ThreadStep>(&_body);
    Require(step != nullptr);
    return (*step)(*this);
}

bool Thread::ready() const noexcept
{
    return _state == ThreadState::Waiting && isReady(_ready);
}

std::optional<isoline::api::StackId> Thread::stack() const noexcept
{
    if (!_seat)
        return std::nullopt;
    return isoline::api::StackId { _seat->context };
}

GuestWait Thread::waitsFor() const noexcept
{
    if (_state == ThreadState::Suspended)
        return GuestWait::Resumption;
    // It resumed another thread, which runs a call it made.
    if (_state != ThreadState::Waiting)
        return GuestWait::Call;
    return std::visit(core::Overloaded {
                          [](Always const&) { return GuestWait::Turn; },
                          [](NoBackpressure const&) { return GuestWait::Entry; },
                          [](ExclusiveFree const&) { return GuestWait::Entry; },
                          [](CallbackWait const&) { return GuestWait::Event; },
                          [](SetHasEvent const&) { return GuestWait::Event; },
                          [](WaitableHasEvent const&) { return GuestWait::Event; },
                          [](SubtaskResolved const&) { return GuestWait::Call; },
                          [](TaskResolved const&) { return GuestWait::Call; },
                          [](AtomicWaitEnded const&) { return GuestWait::Notify; },
                      },
                      _ready);
}

bool Thread::isUnwinding() const noexcept
{
    return _scheduler->isUnwinding();
}

ISOLINE_FIBER_SWITCH_SITE std::expected<WaitOutcome, Trap> Thread::block(std::optional<ReadyPredicate> ready,
                                                                         Thread* switchTo,
                                                                         Cancellable cancellable)
{
    // A call on its caller's stack has no fiber to suspend: it may not block (Wasmtime 51's
    // CannotBlockSyncTask), and the thread whose stack it borrows does not block for it.
    if (std::holds_alternative<Seatless>(_body))
        return std::unexpected { trapOf(TrapCode::BlockSync) };
    // Checked before anything changes: a thread blocks only on its own fiber, as the innermost thread there.
    Require(_scheduler->_current == this && _innermost == nullptr);
    // The store unwinds, or a debugger's client made the call that blocks.
    if (_scheduler->_mode != Scheduler::Mode::Running) [[unlikely]]
        if (auto ended = _scheduler->endBlockAtOnce(
                *this,
                ready && std::holds_alternative<Always>(*ready) ? WaitsForTurn::Yes : WaitsForTurn::No,
                switchTo))
            return *std::move(ended);
    if (ready)
        startWaiting(*ready);
    else
        _state = ThreadState::Suspended;
    _switchTo = switchTo;
    _cancellable = cancellable;
    auto const signal = _seat->fiber->suspend();
    _cancellable = Cancellable::No;
    if (signal == fiber::ResumeSignal::Unwind)
        return std::unexpected { trapOf(TrapCode::Unwound) };
    // Only the callback loop's YIELD and WAIT are cancellable in the pin, and they park (Calls.cpp's Park)
    // rather than block here: every built-in blocks Cancellable::No, so only the scheduler's own tests reach
    // this delivery; it keeps the stackful wait whole for them.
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
    // A seatless thread's yield returns at once, as definitions.py's wait_until may when ready (345-348) and
    // Wasmtime 51's does for a synchronous task (concurrent.rs, 4466-4471): there is no fiber to suspend.
    if (std::holds_alternative<Seatless>(_body))
        return WaitOutcome::Resumed;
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
    if (!other.ready())
        return yield(cancellable);
    return block(Always {}, &other, cancellable);
}

void Thread::resumeLater() noexcept
{
    ISOLINE_PRECONDITION(_state == ThreadState::Suspended);
    startWaiting(Always {});
}

std::expected<void, Trap> ThreadIndexTable::reserveOne()
{
    if (_live >= _limit)
        return std::unexpected { trapOf(TrapCode::Threads, _limit) };
    // Both grow, geometrically, before anything changes, so that remove() never allocates.
    reserveOneMore(_slots);
    if (_free.capacity() < _slots.capacity())
        _free.reserve(_slots.capacity());
    return {};
}

std::expected<uint32_t, Trap> ThreadIndexTable::add(Thread& thread)
{
    Require(!thread._index.has_value());
    if (auto reserved = reserveOne(); !reserved)
        return std::unexpected { std::move(reserved.error()) };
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
