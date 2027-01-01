// SPDX-License-Identifier: Apache-2.0
#include <isoline/runtime/ContextSlotLease.hpp>

#include <algorithm>
#include <cstdint>
#include <span>

#include <isoline/meta/Check.hpp>
#include <isoline/runtime/ContextSlot.hpp>
#include <isoline/runtime/Store.hpp>

namespace isoline::runtime
{

ContextSlotLease::ContextSlotLease(Store& store, std::span<uint64_t, ContextSlotCount> cells) noexcept:
    _store { &store }, _cells { cells }
{
    ISOLINE_PRECONDITION(store._contextSlotLease == nullptr);
    store._contextSlotLease = this;
    exchange(nullptr, store._threadContextSlots);
}

ContextSlotLease::~ContextSlotLease()
{
    if (_store == nullptr)
        return;
    exchange(_store->_threadContextSlots, nullptr);
    _store->_contextSlotLease = nullptr;
}

void ContextSlotLease::exchange(uint64_t* from, uint64_t const* to) noexcept
{
    if (from != nullptr)
        std::ranges::copy(_cells, from);
    if (to != nullptr)
        std::ranges::copy(std::span<uint64_t const, ContextSlotCount> { to, ContextSlotCount },
                          _cells.begin());
    else
        std::ranges::fill(_cells, uint64_t { 0 });
}

} // namespace isoline::runtime
