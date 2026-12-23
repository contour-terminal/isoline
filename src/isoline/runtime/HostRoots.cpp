// SPDX-License-Identifier: Apache-2.0
#include <isoline/runtime/HostRoots.hpp>

#include <span>
#include <variant>

#include <isoline/meta/Check.hpp>

namespace isoline::runtime
{

HostRootTable::HostRootTable(StoreTag tag, uint32_t maxRoots, uint32_t firstGeneration) noexcept:
    _tag { tag }, _maxRoots { maxRoots }, _firstGeneration { firstGeneration }
{
    // _maxRoots past the slot bits is refused by the store that owns the table (Store's constructor); a
    // table never takes more slots than the bits address (take()).
    ISOLINE_PRECONDITION(_tag != 0 && _tag <= MaxStoreTag);
    ISOLINE_PRECONDITION(_firstGeneration < RetiredGeneration);
}

std::expected<Ref, RefError> HostRootTable::scoped(Ref const& reference, HostRootScope* scope)
{
    if (!isObjectReference(reference))
        return reference;
    return take(reference, SlotState::Scoped, scope);
}

std::expected<void, RefError> HostRootTable::pin(Ref const& reference, HostRootScope* scope)
{
    return take(reference, SlotState::Scoped, scope).transform([](Ref const&) {});
}

std::expected<Ref, RefError> HostRootTable::owned(Ref const& reference)
{
    if (!isObjectReference(reference))
        return std::unexpected { RefError::NotAnObject };
    return take(reference, SlotState::Owned, nullptr);
}

std::expected<Ref, RefError> HostRootTable::take(Ref const& reference, SlotState state, HostRootScope* scope)
{
    if (_held >= _maxRoots)
        return std::unexpected { RefError::LimitExceeded };
    auto slot = uint32_t { 0 };
    if (_freeSlots.empty())
    {
        // Retired slots keep their index: the table grows past them, up to the handle's slot bits.
        if (_cells.size() >= (std::size_t { 1 } << HandleSlotBits))
            return std::unexpected { RefError::LimitExceeded };
        slot = static_cast<uint32_t>(_cells.size());
        _cells.push_back(Ref {});
        _generations.push_back(_firstGeneration);
        _states.push_back(SlotState::Free);
    }
    else
    {
        slot = _freeSlots.back();
        _freeSlots.pop_back();
    }
    // The scope's record first: once it holds the slot, nothing below can fail.
    if (scope != nullptr)
        scope->_slots.push_back(slot);
    _cells[slot] = reference;
    _states[slot] = state;
    ++_held;
    return Ref { .kind = reference.kind,
                 .heap = { .kind = reference.heap.kind, .typeIndex = _generations[slot] },
                 .address = slot | (uint32_t { _tag } << HandleSlotBits) };
}

std::expected<uint32_t, RefError> HostRootTable::slotOf(Ref const& handle) const noexcept
{
    if ((handle.address >> HandleSlotBits) != _tag)
        return std::unexpected { RefError::WrongStore };
    auto const slot = handle.address & ((uint32_t { 1 } << HandleSlotBits) - 1U);
    if (slot >= _cells.size() || _generations[slot] != handle.heap.typeIndex)
        return std::unexpected { RefError::Released };
    auto const state = _states[slot];
    if ((state != SlotState::Scoped && state != SlotState::Owned) || _cells[slot].kind != handle.kind)
        return std::unexpected { RefError::Released };
    return slot;
}

std::expected<Ref, RefError> HostRootTable::resolve(Ref const& handle) const noexcept
{
    if (!isObjectReference(handle))
        return handle;
    return slotOf(handle).transform([&](uint32_t slot) {
        auto const& cell = _cells[slot];
        return Ref { .kind = cell.kind, .heap = { .kind = handle.heap.kind }, .address = cell.address };
    });
}

void HostRootTable::release(Ref const& handle) noexcept
{
    ISOLINE_PRECONDITION(isObjectReference(handle));
    auto const slot = slotOf(handle);
    auto const isOwned = slot.has_value() && _states[*slot] == SlotState::Owned;
    ISOLINE_PRECONDITION(isOwned);
    free(*slot);
}

void HostRootTable::free(uint32_t slot) noexcept
{
    _cells[slot] = Ref {};
    --_held;
    auto& generation = _generations[slot];
    ++generation;
    if (generation == RetiredGeneration)
    {
        _states[slot] = SlotState::Retired;
        return;
    }
    _states[slot] = SlotState::Free;
    _freeSlots.push_back(slot);
}

void HostRootScope::releaseSlots() noexcept
{
    for (auto const slot: _slots)
        _table->free(slot);
}

std::expected<void, RefError> BorrowedRoots::pin(HostRootTable& table,
                                                 Ref const& reference,
                                                 HostRootScope* innermost)
{
    // Neither the scope outside the call nor none, which is what is left where the host ended that one: a
    // scope the host opened.
    if (innermost != _outer && innermost != nullptr)
        return table.pin(reference, innermost);
    if (!_own)
        _own.emplace(table);
    return table.pin(reference, &_own->scope);
}

garbagecollection::RootWalk HostRootTable::visitRoots(garbagecollection::RootVisitor& visitor)
{
    // A free or retired slot's cell is a null: counted as a root, it reaches nothing.
    return visitor.visitCells(garbagecollection::RootEncoding::RefCell, std::span { _cells });
}

std::expected<void, RefError> rootForHost(HostRootTable& table, HostRootScope* scope, std::span<Value> values)
{
    for (auto& value: values)
    {
        if (!holdsObject(value))
            continue;
        auto const handle = table.scoped(std::get<Ref>(value), scope);
        if (!handle)
            return std::unexpected { handle.error() };
        value = *handle;
    }
    return {};
}

std::expected<void, RefError> resolveFromHost(HostRootTable const& table, std::span<Value> values) noexcept
{
    for (auto& value: values)
    {
        if (!holdsObject(value))
            continue;
        auto const resolved = table.resolve(std::get<Ref>(value));
        if (!resolved)
            return std::unexpected { resolved.error() };
        value = *resolved;
    }
    return {};
}

} // namespace isoline::runtime
