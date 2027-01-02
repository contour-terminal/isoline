// SPDX-License-Identifier: Apache-2.0
#include <isoline/component/runtime/Waitables.hpp>

#include <core/Assert.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/runtime/Growth.hpp>
#include <isoline/component/runtime/Resources.hpp>
#include <isoline/component/runtime/Threads.hpp>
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

Waitable::Waitable() noexcept = default;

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

void Waitable::join(WaitableSet* set)
{
    Require(_syncWaiter == SyncWaiter::None);
    if (_set != nullptr)
        leave();
    if (set == nullptr)
        return;
    // Out of a set, the node is the waitable's own, unless it has none yet.
    if (_node.empty())
        _node = makePendingNode(this);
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

std::expected<Event, Trap> Waitable::waitForPendingEvent(Thread& current)
{
    auto scope = beginSyncWait();
    if (!scope)
        return std::unexpected { std::move(scope.error()) };
    if (auto waited = current.waitUntil(WaitableHasEvent { .waitable = this }, Cancellable::No); !waited)
        return std::unexpected { std::move(waited.error()) };
    return takePendingEvent();
}

void Waitable::drop() noexcept
{
    ISOLINE_PRECONDITION(_syncWaiter == SyncWaiter::None);
    if (_set != nullptr)
        leave();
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

std::expected<Event, Trap> WaitableSet::wait(Thread& current)
{
    // An event pending already is taken at once, as Wasmtime 51's waitable_check does (concurrent.rs,
    // 4508-4530) and definitions.py's wait_until may (347), the one wait D9 lets return early.
    if (hasPendingEvent())
        return takePendingEvent();
    auto const scope = beginWaiting();
    if (auto waited = current.waitUntil(SetHasEvent { .set = this }, Cancellable::No); !waited)
        return std::unexpected { std::move(waited.error()) };
    return takePendingEvent();
}

std::expected<void, Trap> WaitableSet::drop() const
{
    if (_members != 0)
        return std::unexpected { trapOf(TrapCode::DropSetWithMembers) };
    if (_waiting != 0)
        return std::unexpected { trapOf(TrapCode::DropSetWithWaiters) };
    return {};
}

void Subtask::markStarted() noexcept
{
    ISOLINE_PRECONDITION(_state == State::Starting);
    _state = State::Started;
}

void Subtask::bindCancel(CancelHandle handle) noexcept
{
    ISOLINE_PRECONDITION(!_onCancel.has_value());
    _onCancel = handle;
}

std::expected<void, Trap> Subtask::addLender(InstanceTables& instances, Lender lender)
{
    auto handle = instances[lender.componentInstance].handles.get(lender.handleIndex);
    Require(handle.has_value() && std::holds_alternative<ResourceHandle>(handle->get()));
    _lenders.push_back(lender);
    if (auto charged = instances.budget().charge(); !charged)
    {
        _lenders.pop_back();
        return std::unexpected { std::move(charged.error()) };
    }
    ++std::get<ResourceHandle>(handle->get()).lendCount;
    return {};
}

void Subtask::resolve(State state, std::span<isoline::api::Value const> flatResults)
{
    Require(!resolved() && state >= State::Returned);
    _flatResults.assign(flatResults.begin(), flatResults.end());
    _state = state;
}

void Subtask::deliverResolve(InstanceTables& instances) noexcept
{
    for (auto const& lender: _lenders)
    {
        // A lent handle cannot be removed, so its place still holds it, however its table grew.
        auto handle = instances[lender.componentInstance].handles.get(lender.handleIndex);
        ISOLINE_PRECONDITION(handle.has_value());
        auto& lent = std::get<ResourceHandle>(handle->get());
        ISOLINE_PRECONDITION(lent.lendCount > 0);
        --lent.lendCount;
    }
    instances.budget().release(static_cast<uint32_t>(_lenders.size()));
    // Their storage goes with their charge: the guest may keep the subtask, and thousands like it.
    std::vector<Lender> {}.swap(_lenders);
    _delivery = Delivery::Delivered;
}

WaitableStore::~WaitableStore()
{
    destroyAll();
}

void WaitableStore::destroyAll() noexcept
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
        // uncovered-begin(host-memory)
        _budget->release(sizeof(WaitableSet));
        throw;
    }
    // uncovered-end(host-memory)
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

void WaitableStore::keepAll() noexcept
{
    for (auto const& owned: _waitables)
        owned.waitable->_age = WaitableAge::Kept;
    for (auto const& set: _sets)
        set->_age = WaitableAge::Kept;
}

void WaitableStore::abandonNew() noexcept
{
    for (auto const& owned: _waitables)
        if (owned.waitable->_age == WaitableAge::New)
            owned.waitable->abandon();
    for (auto const& set: _sets)
        if (set->_age == WaitableAge::New)
        {
            ISOLINE_PRECONDITION(set->_waiting == 0);
            while (set->_first != nullptr)
                set->_first->drop();
        }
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
