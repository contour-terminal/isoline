// SPDX-License-Identifier: Apache-2.0
#include <isoline/execution/CodeRegistry.hpp>

#include <core/Assert.hpp>

#include <algorithm>
#include <ranges>
#include <utility>

#include <isoline/meta/Check.hpp>

namespace isoline::execution
{

bool isWellFormed(CodeRegion const& region) noexcept
{
    if (region.begin == 0 || region.begin >= region.end)
        return false;
    auto const bytes = region.end - region.begin;
    auto const sorted = std::ranges::adjacent_find(region.sites,
                                                   [](auto const& left, auto const& right) {
                                                       return left.codeOffset >= right.codeOffset;
                                                   })
                        == region.sites.end();
    return sorted && (region.sites.empty() || region.sites.back().codeOffset < bytes);
}

CodeRegistration::CodeRegistration(CodeRegistry& registry,
                                   uint32_t slot,
                                   std::shared_ptr<FaultHandler> owner) noexcept:
    _registry { &registry }, _slot { slot }, _owner { std::move(owner) }
{
}

CodeRegistration::CodeRegistration(CodeRegistration&& other) noexcept:
    _registry { std::exchange(other._registry, nullptr) },
    _slot { other._slot },
    _owner { std::move(other._owner) }
{
}

CodeRegistration& CodeRegistration::operator=(CodeRegistration&& other) noexcept
{
    if (this != &other)
    {
        release();
        _registry = std::exchange(other._registry, nullptr);
        _slot = other._slot;
        _owner = std::move(other._owner);
    }
    return *this;
}

CodeRegistration::~CodeRegistration()
{
    release();
}

void CodeRegistration::release() noexcept
{
    if (_registry != nullptr)
        std::exchange(_registry, nullptr)->remove(_slot);
    // The region is gone from the registry before the handler may be: a fault that finds it still has one.
    _owner.reset();
}

CodeRegistry::CodeRegistry(uint32_t capacity): _slots(capacity), _states(capacity, SlotState::Empty)
{
    Require(capacity != 0);
}

std::expected<CodeRegistration, RegistryError> CodeRegistry::add(CodeRegion const& region,
                                                                 std::shared_ptr<FaultHandler> owner)
{
    Require(isWellFormed(region));
    auto const lock = std::scoped_lock { _writers };
    auto const empty = std::ranges::find(_states, SlotState::Empty);
    if (empty == _states.end())
        return std::unexpected { RegistryError::Full };
    auto const index = static_cast<uint32_t>(empty - _states.begin());
    *empty = SlotState::Occupied;
    write(index, region);
    // Published after the slot is written: a find() that scans it sees it settled.
    if (index >= _slotsInUse.load(std::memory_order_relaxed))
        _slotsInUse.store(index + 1, std::memory_order_release);
    return CodeRegistration { *this, index, std::move(owner) };
}

void CodeRegistry::remove(uint32_t index) noexcept
{
    auto const lock = std::scoped_lock { _writers };
    auto const& states = _states;
    ISOLINE_INVARIANT(index < states.size() && states[index] == SlotState::Occupied);
    write(index, CodeRegion {});
    _states[index] = SlotState::Empty;
}

void CodeRegistry::write(uint32_t index, CodeRegion const& region) noexcept
{
    auto& slot = _slots[index];
    auto const sequence = slot.sequence.load(std::memory_order_relaxed);
    // Odd first: a reader that sees any field written below also sees the sequence change.
    slot.sequence.store(sequence + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    slot.begin.store(region.begin, std::memory_order_relaxed);
    slot.end.store(region.end, std::memory_order_relaxed);
    slot.sites.store(region.sites.data(), std::memory_order_relaxed);
    slot.siteCount.store(region.sites.size(), std::memory_order_relaxed);
    slot.reservationBytes.store(region.layout.reservationBytes, std::memory_order_relaxed);
    slot.guardBytes.store(region.layout.guardBytes, std::memory_order_relaxed);
    slot.sharing.store(region.sharing.data(), std::memory_order_relaxed);
    slot.sharingCount.store(region.sharing.size(), std::memory_order_relaxed);
    slot.sequence.store(sequence + 2, std::memory_order_release);
}

std::optional<CodeRegion> CodeRegistry::read(Slot const& slot) noexcept
{
    for ([[maybe_unused]] auto const attempt: std::views::iota(0U, MaximumSlotReads))
    {
        auto const before = slot.sequence.load(std::memory_order_acquire);
        if (before % 2 != 0)
            continue;
        auto const region = CodeRegion {
            .begin = slot.begin.load(std::memory_order_relaxed),
            .end = slot.end.load(std::memory_order_relaxed),
            .sites = std::span { slot.sites.load(std::memory_order_relaxed),
                                 slot.siteCount.load(std::memory_order_relaxed) },
            .layout = runtime::MemoryLayout { .reservationBytes =
                                                  slot.reservationBytes.load(std::memory_order_relaxed),
                                              .guardBytes = slot.guardBytes.load(std::memory_order_relaxed) },
            .sharing = std::span { slot.sharing.load(std::memory_order_relaxed),
                                   slot.sharingCount.load(std::memory_order_relaxed) },
        };
        // The fields' reads complete before the sequence is read again: an unchanged one means none was torn.
        std::atomic_thread_fence(std::memory_order_acquire);
        if (slot.sequence.load(std::memory_order_relaxed) == before)
            return region;
    }
    return std::nullopt;
}

std::optional<CodeRegion> CodeRegistry::find(std::uintptr_t pc) const noexcept
{
    auto const inUse = _slotsInUse.load(std::memory_order_acquire);
    for (auto const& slot: std::span { _slots }.first(inUse))
    {
        // A torn slot is skipped, not the search: it belongs to a module being loaded or destroyed.
        auto const region = read(slot);
        if (region && region->begin <= pc && pc < region->end)
            return region;
    }
    return std::nullopt;
}

} // namespace isoline::execution
