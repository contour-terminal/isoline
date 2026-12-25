// SPDX-License-Identifier: Apache-2.0
#include <isoline/component/runtime/Completions.hpp>

#include <core/Assert.hpp>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>

#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/runtime/ComponentStore.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Waiting.hpp>

namespace isoline::component::runtime
{

using isoline::runtime::WaitRecord;
using isoline::runtime::WaitState;

CompletionAttachment::CompletionAttachment(CompletionQueue& queue) noexcept: _queue { queue }
{
}

CompletionAttachment::~CompletionAttachment()
{
    _queue.detach();
}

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

void CompletionHandle::release() const noexcept
{
    // Through the weak reference, as a post: a queue already destroyed (an owner that outlives its store) is
    // not touched, and one closed meanwhile finds it so.
    if (auto const queue = _queue.lock())
        queue->release(*this);
}

std::shared_ptr<CompletionQueue> CompletionQueue::create(std::shared_ptr<canonical::LiveBytesBudget> budget)
{
    return create(std::move(budget), nullptr);
}

std::shared_ptr<CompletionQueue> CompletionQueue::create(std::shared_ptr<canonical::LiveBytesBudget> budget,
                                                         std::shared_ptr<IStoreWaker> waker)
{
    return std::make_shared<CompletionQueue>(Key {}, std::move(budget), std::move(waker));
}

CompletionQueue::CompletionQueue(Key /*key*/,
                                 std::shared_ptr<canonical::LiveBytesBudget> budget,
                                 std::shared_ptr<IStoreWaker> waker):
    _budget { std::move(budget) }, _waker { std::move(waker) }
{
}

void CompletionQueue::wakeEmbedder() const noexcept
{
    if (_waker != nullptr)
        _waker->wake();
}

CompletionQueue::~CompletionQueue()
{
    // A queue its store never closed (a test's, or one outliving a failed construction) releases here.
    close();
}

std::expected<CompletionHandle, canonical::Trap> CompletionQueue::open(std::shared_ptr<ICompletionWork> work)
{
    {
        auto const lock = std::lock_guard { _mutex };
        Require(work != nullptr && _state == QueueState::Open);
    }
    if (auto charged = _budget->charge(HostCallBytes); !charged)
        return std::unexpected { canonical::trapOf(canonical::TrapCode::LiveValueBytes, _budget->limit()) };
    CompletionRecord* record = nullptr;
    {
        // Taken off the free list at once, so that a release meanwhile (from any thread) pushes past it.
        auto const lock = std::lock_guard { _mutex };
        if (_freeHead != NoSlot)
        {
            record = &_slab[_freeHead];
            _freeHead = record->nextFree;
        }
    }
    if (record == nullptr)
    {
        // Outside the lock (D11): only open() and close(), both on this thread, touch the deque's structure,
        // and no handle reaches the new record yet, so no post or release reads it.
        try
        {
            record = &_slab.emplace_back();
            record->slot = static_cast<uint32_t>(_slab.size() - 1);
        }
        catch (...)
        {
            // uncovered-begin(host-memory)
            _budget->release(HostCallBytes);
            throw;
        }
        // uncovered-end(host-memory)
    }
    auto const lock = std::lock_guard { _mutex };
    record->state = CompletionState::Open;
    record->work = std::move(work);
    ++_outstanding;
    return CompletionHandle { weak_from_this(), *record };
}

void CompletionQueue::release(CompletionHandle const& handle) noexcept
{
    auto work = std::shared_ptr<ICompletionWork> {};
    {
        auto const lock = std::lock_guard { _mutex };
        // Closed first: close() released every record and its bytes, and the slab is gone.
        if (_state == QueueState::Closed)
            return;
        auto& record = *handle._record;
        // Released already, its slot reused or not (each release bumps the generation): another owner was
        // first, and gave back the bytes.
        if (record.generation != handle._generation)
            return;
        if (record.state == CompletionState::Posted)
            unlinkLocked(record);
        record.state = CompletionState::Free;
        ++record.generation;
        record.nextFree = _freeHead;
        _freeHead = record.slot;
        work = std::move(record.work);
        --_outstanding;
        // Before the wake, so that the woken wait finds them back.
        _budget->release(HostCallBytes);
        // Nothing may ever be posted again, so the parked wait looks at what is outstanding now.
        wakeLocked();
    }
    // An embedder that ticks looks at what is outstanding again too: the loop may be idle now.
    wakeEmbedder();
    // The work's last reference may go here, outside the lock, so that its end may post or release.
}

void CompletionQueue::post(CompletionHandle const& handle) noexcept
{
    {
        auto const lock = std::lock_guard { _mutex };
        // Closed first: a closed queue's slab is gone, so the record is not read.
        if (_state == QueueState::Closed)
            return;
        auto& record = *handle._record;
        if (record.generation != handle._generation || record.state != CompletionState::Open)
            return;
        record.state = CompletionState::Posted;
        record.sequence = ++_posts;
        record.next = nullptr;
        record.previous = _tail;
        if (_tail != nullptr)
            _tail->next = &record;
        else
            _head = &record;
        _tail = &record;
        wakeLocked();
    }
    // Outside the lock: the embedder's waker may take locks of its own.
    wakeEmbedder();
}

std::expected<std::size_t, CallError> CompletionQueue::drain(ComponentStore& store) noexcept
{
    // Up to the last post as it was when the drain began: a work that posts (its own record, or another) adds
    // to the next drain, so a record re-posting itself cannot keep one going. The stop is this drain's alone,
    // a number and not a record: a release may take any record out meanwhile, and a work's call into the
    // store may drain the rest first.
    auto const last = [&] {
        auto const lock = std::lock_guard { _mutex };
        return _posts;
    }();
    auto drained = std::size_t { 0 };
    auto const& interrupter = *store.coreStore().interrupter();
    while (store.state() != StoreState::LockedDown)
    {
        auto work = std::shared_ptr<ICompletionWork> {};
        {
            auto const lock = std::lock_guard { _mutex };
            if (_head == nullptr || _head->sequence > last)
                break;
            // A guest may have thousands of calls settled at once, and no guest code polls between their
            // works.
            if (interrupter.state() == isoline::runtime::InterruptState::Interrupted)
                return std::unexpected { CallError { canonical::trapOf(canonical::TrapCode::Interrupted) } };
            auto& record = *_head;
            unlinkLocked(record);
            // Open again before its work runs, so that a completion arriving meanwhile posts it anew.
            record.state = CompletionState::Open;
            // Its own reference: the work may release the record, or the record be reopened for another.
            work = record.work;
        }
        if (auto completed = work->complete(store); !completed)
            return std::unexpected { std::move(completed.error()) };
        ++drained;
    }
    return drained;
}

uint32_t CompletionQueue::outstanding() const noexcept
{
    auto const lock = std::lock_guard { _mutex };
    return _outstanding;
}

bool CompletionQueue::hasPosted() const noexcept
{
    auto const lock = std::lock_guard { _mutex };
    return _head != nullptr;
}

CompletionAttachment CompletionQueue::attach(WaitRecord& record) noexcept
{
    return attach(record, LoopWakes::CompletionsOnly);
}

CompletionAttachment CompletionQueue::attach(WaitRecord& record, LoopWakes wakes) noexcept
{
    auto const lock = std::lock_guard { _mutex };
    ISOLINE_PRECONDITION(_state == QueueState::Open && _attached == nullptr && record.waiter != nullptr
                         && record.state.load(std::memory_order_relaxed) == WaitState::Queued);
    _attached = &record;
    // A post that landed before the attach must still end the park, and so must a wake() and the last
    // release: with nothing outstanding, nothing is left to wake it, unless a wake() may still. Nobody parks
    // yet, so no unpark is due.
    auto const woken = std::exchange(_wakePending, WakePending::No) == WakePending::Yes;
    auto const nothingToWait = _outstanding == 0 && wakes == LoopWakes::CompletionsOnly;
    if (_head != nullptr || woken || nothingToWait)
        record.state.store(WaitState::Notified, std::memory_order_release);
    return CompletionAttachment { *this };
}

void CompletionQueue::wake() noexcept
{
    {
        auto const lock = std::lock_guard { _mutex };
        if (_state == QueueState::Closed)
            return;
        if (_attached == nullptr)
            _wakePending = WakePending::Yes;
        else
            wakeLocked();
    }
    wakeEmbedder();
}

void CompletionQueue::detach() noexcept
{
    // Under the lock, so that it waits out a post or a release still waking the record (Waking): once it
    // returns, neither reads the record again.
    auto const lock = std::lock_guard { _mutex };
    _attached = nullptr;
}

void CompletionQueue::close() noexcept
{
    // A block, not a lambda: GCC 16.2 evaluates a contract assertion in a lambda against the closure instead
    // of the `this` it captured, so the check below read a stack word beside it and failed at random.
    auto charged = uint64_t { 0 };
    {
        auto const lock = std::lock_guard { _mutex };
        if (_state == QueueState::Closed)
            return;
        ISOLINE_PRECONDITION(_attached == nullptr);
        _state = QueueState::Closed;
        _freeHead = NoSlot;
        _head = nullptr;
        _tail = nullptr;
        charged = uint64_t { std::exchange(_outstanding, 0U) } * HostCallBytes;
    }
    _budget->release(charged);
    // In place, outside the lock, and without allocating: once Closed, no post or release reads a record
    // (each checks the state first, under the lock), and only this thread touches the deque's structure. The
    // works end here, and a work's end that posts or releases finds the queue closed.
    _slab.clear();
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
    if (record.previous != nullptr)
        record.previous->next = record.next;
    else
        _head = record.next;
    if (record.next != nullptr)
        record.next->previous = record.previous;
    else
        _tail = record.previous;
    record.next = nullptr;
    record.previous = nullptr;
}

} // namespace isoline::component::runtime
