// SPDX-License-Identifier: Apache-2.0
#include <isoline/component/runtime/Completions.hpp>

#include <core/Assert.hpp>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <memory>
#include <mutex>
#include <utility>

#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/runtime/Waiting.hpp>

namespace isoline::component::runtime
{

using isoline::runtime::WaitRecord;
using isoline::runtime::WaitState;

CompletionHandle::CompletionHandle(std::weak_ptr<CompletionQueue> queue, CompletionRecord& record) noexcept:
    _queue { std::move(queue) }, _record { &record }, _generation { record.generation }
{
}

void CompletionHandle::post() const noexcept
{
    // Held for the post's length only: a queue its store dropped meanwhile is closed, and the post finds it
    // so.
    if (auto const queue = _queue.lock())
        queue->post(*this);
}

std::shared_ptr<CompletionQueue> CompletionQueue::create(std::shared_ptr<canonical::LiveBytesBudget> budget)
{
    return std::make_shared<CompletionQueue>(Key {}, std::move(budget));
}

CompletionQueue::CompletionQueue(Key /*key*/, std::shared_ptr<canonical::LiveBytesBudget> budget) noexcept:
    _budget { std::move(budget) }
{
}

CompletionQueue::~CompletionQueue()
{
    // A queue its store never closed (a test's, or one outliving a failed construction) releases here.
    close();
}

std::expected<CompletionHandle, canonical::Trap> CompletionQueue::open(std::shared_ptr<ICompletionWork> work)
{
    Require(work != nullptr && _state == QueueState::Open);
    if (auto charged = _budget->charge(HostCallBytes); !charged)
        return std::unexpected { canonical::trapOf(canonical::TrapCode::LiveValueBytes, _budget->limit()) };
    auto const lock = std::lock_guard { _mutex };
    if (_freeHead == NoSlot)
    {
        try
        {
            auto& made = _slab.emplace_back();
            made.completion.slot = static_cast<uint32_t>(_slab.size() - 1);
            made.completion.nextFree = NoSlot;
            _freeHead = made.completion.slot;
        }
        catch (...)
        {
            _budget->release(HostCallBytes);
            throw;
        }
    }
    auto& slot = _slab[_freeHead];
    _freeHead = slot.completion.nextFree;
    slot.completion.state = CompletionState::Open;
    slot.work = std::move(work);
    ++_outstanding;
    return CompletionHandle { weak_from_this(), slot.completion };
}

void CompletionQueue::release(CompletionHandle const& handle) noexcept
{
    auto work = std::shared_ptr<ICompletionWork> {};
    {
        auto const lock = std::lock_guard { _mutex };
        auto& record = *handle._record;
        ISOLINE_PRECONDITION(_state == QueueState::Open && record.generation == handle._generation
                             && record.state != CompletionState::Free);
        if (record.state == CompletionState::Posted)
            unlinkLocked(record);
        record.state = CompletionState::Free;
        ++record.generation;
        record.nextFree = _freeHead;
        _freeHead = record.slot;
        work = std::move(_slab[record.slot].work);
        --_outstanding;
    }
    _budget->release(HostCallBytes);
    // The work's last reference may go here, outside the lock, so that its end may post or release.
}

void CompletionQueue::post(CompletionHandle const& handle) noexcept
{
    auto const lock = std::lock_guard { _mutex };
    // Closed first: a closed queue's slab is gone, so the record is not read.
    if (_state == QueueState::Closed)
        return;
    auto& record = *handle._record;
    if (record.generation != handle._generation || record.state != CompletionState::Open)
        return;
    record.state = CompletionState::Posted;
    record.next = nullptr;
    if (_tail != nullptr)
        _tail->next = &record;
    else
        _head = &record;
    _tail = &record;
    wakeLocked();
}

std::size_t CompletionQueue::drain(ComponentStore& store) noexcept
{
    // Up to the tail as it was when the drain began: a work that posts (its own record, or another) adds to
    // the next drain, so a record re-posting itself cannot keep one going. A release of a record before that
    // tail shortens the drain (unlinkLocked() moves _drainLast back), never lengthens it.
    {
        auto const lock = std::lock_guard { _mutex };
        ISOLINE_PRECONDITION(_drainLast == nullptr);
        _drainLast = _tail;
    }
    auto drained = std::size_t { 0 };
    while (true)
    {
        auto work = std::shared_ptr<ICompletionWork> {};
        {
            auto const lock = std::lock_guard { _mutex };
            if (_drainLast == nullptr)
                break;
            // _drainLast is in the FIFO, so the head is too; popping _drainLast itself ends the drain.
            auto& record = *_head;
            unlinkLocked(record);
            // Open again before its work runs, so that a completion arriving meanwhile posts it anew.
            record.state = CompletionState::Open;
            // Its own reference: the work may release the record, or the record be reopened for another.
            work = _slab[record.slot].work;
        }
        work->complete(store);
        ++drained;
    }
    return drained;
}

uint32_t CompletionQueue::outstanding() const noexcept
{
    auto const lock = std::lock_guard { _mutex };
    return _outstanding;
}

void CompletionQueue::attach(WaitRecord* record) noexcept
{
    auto const lock = std::lock_guard { _mutex };
    ISOLINE_PRECONDITION(
        record == nullptr
        || (record->waiter != nullptr && record->state.load(std::memory_order_relaxed) == WaitState::Queued));
    // Detaching under the lock waits out a post still waking the record (Waking): once it returns, no post
    // reads the record again.
    _attached = record;
    // A post that landed before the attach must still end the park: nobody parks yet, so no unpark is due.
    if (record != nullptr && _head != nullptr)
        record->state.store(WaitState::Notified, std::memory_order_release);
}

void CompletionQueue::close() noexcept
{
    auto slab = std::deque<HostCallRecord> {};
    auto charged = uint64_t { 0 };
    {
        auto const lock = std::lock_guard { _mutex };
        if (_state == QueueState::Closed)
            return;
        ISOLINE_PRECONDITION(_attached == nullptr);
        _state = QueueState::Closed;
        charged = uint64_t { _outstanding } * HostCallBytes;
        slab.swap(_slab);
        _freeHead = NoSlot;
        _head = nullptr;
        _tail = nullptr;
        _drainLast = nullptr;
        _outstanding = 0;
    }
    _budget->release(charged);
    // The works go here, outside the lock: a work's end may post, which then finds the queue closed.
    slab.clear();
}

void CompletionQueue::wakeLocked() noexcept
{
    if (_attached == nullptr || _attached->state.load(std::memory_order_acquire) != WaitState::Queued)
        return;
    // A notify's protocol (WaiterTable::notify()): Waking while the record is read, Notified once it is not,
    // so that a woken park returning on Notified finds the record no longer touched.
    _attached->state.store(WaitState::Waking, std::memory_order_release);
    _attached->waiter->unpark(*_attached);
    _attached->state.store(WaitState::Notified, std::memory_order_release);
}

void CompletionQueue::unlinkLocked(CompletionRecord& record) noexcept
{
    ISOLINE_PRECONDITION(record.state == CompletionState::Posted);
    auto* previous = static_cast<CompletionRecord*>(nullptr);
    auto* current = _head;
    while (current != &record)
    {
        ISOLINE_INVARIANT(current != nullptr);
        previous = current;
        current = current->next;
    }
    if (previous != nullptr)
        previous->next = record.next;
    else
        _head = record.next;
    if (_tail == &record)
        _tail = previous;
    record.next = nullptr;
    if (_drainLast == &record)
        _drainLast = previous;
}

} // namespace isoline::component::runtime
