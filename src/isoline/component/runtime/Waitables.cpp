// SPDX-License-Identifier: Apache-2.0
#include <isoline/component/runtime/Waitables.hpp>

#include <core/Assert.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::component::runtime
{

using canonical::TrapCode;
using canonical::trapOf;

namespace
{

    /// A pending-index node, allocated once for a waitable's lifetime: made in a scratch index and
    /// extracted, so that moving it between sets' indices never allocates.
    [[nodiscard]] PendingIndex::node_type makePendingNode(Waitable* waitable)
    {
        auto scratch = PendingIndex { PendingOrder {} };
        scratch.emplace(uint64_t { 0 }, waitable);
        return scratch.extract(scratch.begin());
    }

    /// Makes room for one more element of @p slots, growing it geometrically (reserve() alone would grow it
    /// by one each time, quadratic in all).
    template <typename T>
    void reserveOneMore(std::vector<T>& slots)
    {
        if (slots.size() == slots.capacity())
            slots.reserve(std::max(std::size_t { 8 }, 2 * slots.capacity()));
    }

} // namespace

SyncWaitScope::SyncWaitScope(Waitable& waitable) noexcept: _waitable { &waitable }
{
    _waitable->_syncWaiter = SyncWaiter::Waiting;
}

SyncWaitScope::~SyncWaitScope()
{
    if (_waitable != nullptr)
        _waitable->_syncWaiter = SyncWaiter::None;
}

SetWaitScope::SetWaitScope(WaitableSet& set) noexcept: _set { &set }
{
    ++_set->_waiting;
}

SetWaitScope::~SetWaitScope()
{
    if (_set != nullptr)
        --_set->_waiting;
}

Waitable::Waitable(): _node { makePendingNode(this) }
{
}

Waitable::~Waitable()
{
    ISOLINE_PRECONDITION(_syncWaiter == SyncWaiter::None);
    if (_set != nullptr)
        leave();
}

void Waitable::setPendingEvent(EventProducer producer) noexcept
{
    ISOLINE_PRECONDITION(static_cast<bool>(producer));
    auto const wasPending = hasPendingEvent();
    _pendingEvent = std::move(producer);
    if (_set != nullptr && !wasPending)
    {
        _node.value().first = _serial;
        _set->_pending.insert(std::move(_node));
    }
}

Event Waitable::takePendingEvent()
{
    Require(hasPendingEvent());
    auto producer = std::exchange(_pendingEvent, EventProducer {});
    if (_set != nullptr)
        _node = _set->_pending.extract(PendingKey { _serial, this });
    return producer();
}

void Waitable::join(WaitableSet* set) noexcept
{
    ISOLINE_PRECONDITION(_syncWaiter == SyncWaiter::None);
    if (_set != nullptr)
        leave();
    if (set == nullptr)
        return;
    _set = set;
    _serial = set->_nextSerial++;
    _previous = set->_last;
    _next = nullptr;
    if (set->_last != nullptr)
        set->_last->_next = this;
    else
        set->_first = this;
    set->_last = this;
    ++set->_members;
    if (hasPendingEvent())
    {
        _node.value().first = _serial;
        set->_pending.insert(std::move(_node));
    }
}

void Waitable::leave() noexcept
{
    ISOLINE_PRECONDITION(_set != nullptr);
    if (hasPendingEvent())
        _node = _set->_pending.extract(PendingKey { _serial, this });
    if (_previous != nullptr)
        _previous->_next = _next;
    else
        _set->_first = _next;
    if (_next != nullptr)
        _next->_previous = _previous;
    else
        _set->_last = _previous;
    --_set->_members;
    _set = nullptr;
    _previous = nullptr;
    _next = nullptr;
}

std::expected<SyncWaitScope, Trap> Waitable::beginSyncWait()
{
    Require(_syncWaiter == SyncWaiter::None);
    if (_set != nullptr)
        return std::unexpected { trapOf(TrapCode::WaitableSyncAndAsync) };
    return SyncWaitScope { *this };
}

void Waitable::drop() noexcept
{
    join(nullptr);
}

WaitableSet::WaitableSet() noexcept: _pending { PendingOrder { &_comparisons } }
{
}

WaitableSet::~WaitableSet()
{
    while (_first != nullptr)
        _first->leave();
}

Event WaitableSet::takePendingEvent()
{
    Require(hasPendingEvent());
    return _pending.begin()->second->takePendingEvent();
}

Event WaitableSet::poll()
{
    return hasPendingEvent() ? takePendingEvent() : Event {};
}

SetWaitScope WaitableSet::beginWaiting() noexcept
{
    return SetWaitScope { *this };
}

std::expected<void, Trap> WaitableSet::drop() const
{
    if (_waiting != 0)
        return std::unexpected { trapOf(TrapCode::DropSetWithWaiters) };
    return {};
}

WaitableStore::~WaitableStore()
{
    // Waitables first: each leaves its set, so no set is destroyed with members it would have to detach.
    while (!_waitables.empty())
        destroy(*_waitables.back().waitable);
    while (!_sets.empty())
        destroy(*_sets.back());
}

std::expected<std::reference_wrapper<WaitableSet>, Trap> WaitableStore::createSet()
{
    reserveOneMore(_sets);
    if (auto charged = charge(sizeof(WaitableSet)); !charged)
        return std::unexpected { std::move(charged.error()) };
    auto made = std::unique_ptr<WaitableSet> {};
    try
    {
        made = std::make_unique<WaitableSet>();
    }
    catch (...)
    {
        _budget->release(sizeof(WaitableSet));
        throw;
    }
    made->_storeSlot = _sets.size();
    auto& set = *made;
    _sets.push_back(std::move(made));
    return std::ref(set);
}

void WaitableStore::destroy(Waitable& waitable) noexcept
{
    auto const slot = waitable._storeSlot;
    auto const& owners = _waitables;
    ISOLINE_PRECONDITION(slot < owners.size() && owners[slot].waitable.get() == &waitable);
    auto owned = std::move(_waitables[slot]);
    if (slot + 1 != _waitables.size())
    {
        _waitables[slot] = std::move(_waitables.back());
        _waitables[slot].waitable->_storeSlot = slot;
    }
    _waitables.pop_back();
    owned.waitable->drop();
    owned.waitable.reset();
    _budget->release(owned.bytes);
}

void WaitableStore::destroy(WaitableSet& set) noexcept
{
    auto const slot = set._storeSlot;
    auto const& owners = _sets;
    ISOLINE_PRECONDITION(slot < owners.size() && owners[slot].get() == &set);
    auto owned = std::move(_sets[slot]);
    if (slot + 1 != _sets.size())
    {
        _sets[slot] = std::move(_sets.back());
        _sets[slot]->_storeSlot = slot;
    }
    _sets.pop_back();
    owned.reset();
    _budget->release(sizeof(WaitableSet));
}

std::expected<void, Trap> WaitableStore::charge(uint64_t bytes)
{
    if (auto charged = _budget->charge(bytes); !charged)
        return std::unexpected { trapOf(TrapCode::LiveValueBytes, _budget->limit()) };
    return {};
}

void WaitableStore::reserveWaitableSlot()
{
    reserveOneMore(_waitables);
}

void WaitableStore::adopt(std::unique_ptr<Waitable> waitable, uint64_t bytes) noexcept
{
    ISOLINE_PRECONDITION(_waitables.size() < _waitables.capacity());
    waitable->_storeSlot = _waitables.size();
    _waitables.push_back(OwnedWaitable { .waitable = std::move(waitable), .bytes = bytes });
}

} // namespace isoline::component::runtime
