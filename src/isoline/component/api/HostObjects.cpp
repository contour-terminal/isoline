// SPDX-License-Identifier: Apache-2.0
#include <isoline/component/api/HostObjects.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <utility>

namespace isoline::component::api
{

uint32_t HostObjectTable::insert(StoreState const& store, std::unique_ptr<IHostObject> object)
{
    auto const lock = std::scoped_lock { _mutex };
    auto rep = uint32_t { 0 };
    if (!_free.empty())
    {
        rep = _free.back();
        _free.pop_back();
    }
    else
    {
        rep = static_cast<uint32_t>(_slots.size());
        // The free list's room for every slot, so that take() and destroy() never allocate; grown
        // geometrically, as reserve() allocates exactly what it is asked for, which would copy the whole list
        // at every new slot.
        if (_free.capacity() <= _slots.size())
            _free.reserve(std::max<std::size_t>(_slots.size() + 1, 2 * _free.capacity()));
        _slots.emplace_back();
    }
    _slots[rep] = Slot { .object = std::move(object), .store = &store };
    ++_live;
    return rep;
}

IHostObject* HostObjectTable::find(StoreState const& store, uint32_t rep) const noexcept
{
    auto const lock = std::scoped_lock { _mutex };
    if (rep >= _slots.size() || _slots[rep].store != &store)
        return nullptr;
    return _slots[rep].object.get();
}

std::unique_ptr<IHostObject> HostObjectTable::take(StoreState const& store, uint32_t rep) noexcept
{
    auto const lock = std::scoped_lock { _mutex };
    if (rep >= _slots.size() || _slots[rep].store != &store)
        return nullptr;
    auto object = std::exchange(_slots[rep], Slot {}).object;
    --_live;
    // The free list never outgrows the slots, which reserved its room as they grew.
    _free.push_back(rep);
    return object;
}

void HostObjectTable::destroy(uint32_t rep) noexcept
{
    auto object = std::unique_ptr<IHostObject> {};
    {
        auto const lock = std::scoped_lock { _mutex };
        if (rep >= _slots.size() || _slots[rep].store == nullptr)
            return;
        object = std::exchange(_slots[rep], Slot {}).object;
        --_live;
        _free.push_back(rep);
    }
    // object's destructor runs here, outside the lock.
}

std::size_t HostObjectTable::size() const noexcept
{
    auto const lock = std::scoped_lock { _mutex };
    return _live;
}

} // namespace isoline::component::api
