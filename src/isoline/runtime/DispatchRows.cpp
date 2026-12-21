// SPDX-License-Identifier: Apache-2.0
#include <isoline/runtime/DispatchRows.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <tuple>
#include <utility>

#include <isoline/meta/Check.hpp>
#include <isoline/platform/VirtualMemory.hpp>
#include <isoline/runtime/Limits.hpp>

namespace isoline::runtime
{

namespace
{
    constexpr auto RowBytes = uint64_t { sizeof(FunctionDispatch) };

    /// @p bytes rounded up to a multiple of @p unit, a power of two: within 2^32 rows of 24 bytes, so it
    /// never wraps.
    [[nodiscard]] constexpr uint64_t roundedUp(uint64_t bytes, uint64_t unit) noexcept
    {
        return (bytes + unit - 1) / unit * unit;
    }
} // namespace

std::expected<DispatchRowTable, Refusal> DispatchRowTable::reserve(
    std::shared_ptr<platform::IVirtualMemory> virtualMemory, uint32_t capacity) noexcept
{
    ISOLINE_PRECONDITION(virtualMemory != nullptr);
    // Never clamped to the host's reservableBytes(): the capacity is the store's limit, the same on every
    // host, and a host that cannot reserve it refuses the store.
    auto const bytes = roundedUp(std::max(uint64_t { capacity }, uint64_t { 1 }) * RowBytes,
                                 virtualMemory->allocationGranularity());
    auto const region = virtualMemory->reserve(bytes);
    if (!region)
        return std::unexpected { Refusal::HostMemory };
    return DispatchRowTable { std::move(virtualMemory), *region, capacity };
}

DispatchRowTable::DispatchRowTable(std::shared_ptr<platform::IVirtualMemory> virtualMemory,
                                   platform::Region region,
                                   uint32_t capacity) noexcept:
    _virtualMemory { std::move(virtualMemory) },
    _region { region },
    _rows { reinterpret_cast<FunctionDispatch*>(region.base) },
    _capacity { capacity }
{
}

DispatchRowTable::DispatchRowTable(DispatchRowTable&& other) noexcept:
    _virtualMemory { std::move(other._virtualMemory) },
    _region { std::exchange(other._region, platform::Region {}) },
    _rows { std::exchange(other._rows, nullptr) },
    _capacity { std::exchange(other._capacity, 0) },
    _committed { std::exchange(other._committed, 0) },
    _health { std::exchange(other._health, ReservationHealth::Sound) },
    _pool { std::move(other._pool) }
{
}

DispatchRowTable& DispatchRowTable::operator=(DispatchRowTable&& other) noexcept
{
    if (this == &other)
        return *this;
    retire();
    _virtualMemory = std::move(other._virtualMemory);
    _region = std::exchange(other._region, platform::Region {});
    _rows = std::exchange(other._rows, nullptr);
    _capacity = std::exchange(other._capacity, 0);
    _committed = std::exchange(other._committed, 0);
    _health = std::exchange(other._health, ReservationHealth::Sound);
    _pool = std::move(other._pool);
    return *this;
}

DispatchRowTable::~DispatchRowTable()
{
    retire();
}

void DispatchRowTable::retire() noexcept
{
    if (_region.base == nullptr)
        return;
    if (auto const pool = std::move(_pool); pool != nullptr)
    {
        // The move leaves this table holding no reservation, and the one moved holding no pool.
        pool->giveBack(DispatchRowTable { std::move(*this) });
        return;
    }
    std::ignore = _virtualMemory->release(std::exchange(_region, platform::Region {}));
    _rows = nullptr;
    _committed = 0;
}

bool DispatchRowTable::scrub(uint64_t maxZeroedBytes) noexcept
{
    if (_health == ReservationHealth::Poisoned)
        return false;
    auto const committedBytes =
        std::min(roundedUp(uint64_t { _committed } * RowBytes, _virtualMemory->pageSize()), _region.bytes);
    if (committedBytes == 0)
        return true;
    if (committedBytes <= maxZeroedBytes)
    {
        // Every committed row reads zero again, as the system's fresh pages do; the pages stay committed.
        std::memset(_region.base, 0, static_cast<std::size_t>(committedBytes));
        return true;
    }
    // Decommitted, their contents discarded and the pages inaccessible again: as nothing committed.
    if (!_virtualMemory->protect(platform::Region { .base = _region.base, .bytes = committedBytes },
                                 platform::Protection::None))
        return false;
    _committed = 0;
    return true;
}

std::expected<void, Refusal> DispatchRowTable::commit(uint32_t count) noexcept
{
    if (count <= _committed)
        return {};
    if (count > _capacity || _health == ReservationHealth::Poisoned)
        return std::unexpected { Refusal::HostMemory };
    auto const pageSize = _virtualMemory->pageSize();
    auto const committedBytes = roundedUp(uint64_t { _committed } * RowBytes, pageSize);
    // Within the reservation, itself whole granules and so whole pages.
    auto const target = std::min(roundedUp(uint64_t { count } * RowBytes, pageSize), _region.bytes);
    auto const fresh =
        platform::Region { .base = _region.base + committedBytes, .bytes = target - committedBytes };
    if (fresh.bytes != 0 && !_virtualMemory->protect(fresh, platform::Protection::ReadWrite))
    {
        // The system may have committed part of the range before it refused: undone whole, so that a row
        // past what is committed still faults.
        if (!_virtualMemory->protect(fresh, platform::Protection::None))
            _health = ReservationHealth::Poisoned;
        return std::unexpected { Refusal::HostMemory };
    }
    _committed = static_cast<uint32_t>(std::min(uint64_t { _capacity }, target / RowBytes));
    return {};
}

DispatchRowPool::DispatchRowPool(std::shared_ptr<platform::IVirtualMemory> virtualMemory,
                                 DispatchRowPoolLimits limits):
    _virtualMemory { std::move(virtualMemory) }, _limits { limits }
{
    Require(_virtualMemory != nullptr);
    Require(_limits.maxIdleTables <= MaxIdleDispatchRowTables);
    // Room for every table it keeps, so that taking one back never allocates.
    _idle.reserve(_limits.maxIdleTables);
}

std::expected<DispatchRowTable, Refusal> DispatchRowPool::take(uint32_t capacity) noexcept
{
    if (_limits.maxIdleTables == 0)
        return DispatchRowTable::reserve(_virtualMemory, capacity);
    auto self = weak_from_this().lock();
    ISOLINE_PRECONDITION(self != nullptr);
    auto table = [&]() -> std::optional<DispatchRowTable> {
        auto const lock = std::scoped_lock { _mutex };
        // The most recently returned of its capacity; the rest keep their order, the least recent first.
        auto const kept =
            std::ranges::find(_idle | std::views::reverse, capacity, &DispatchRowTable::capacity);
        if (kept == _idle.rend())
            return std::nullopt;
        auto const at = std::prev(kept.base());
        auto taken = std::move(*at);
        _idle.erase(at);
        _idleBytes -= taken.reservedBytes();
        return taken;
    }();
    if (!table)
    {
        auto fresh = DispatchRowTable::reserve(_virtualMemory, capacity);
        if (!fresh)
            return std::unexpected { fresh.error() };
        table = std::move(*fresh);
    }
    table->_pool = std::move(self);
    return std::move(*table);
}

std::size_t DispatchRowPool::idle() const noexcept
{
    auto const lock = std::scoped_lock { _mutex };
    return _idle.size();
}

uint64_t DispatchRowPool::idleBytes() const noexcept
{
    auto const lock = std::scoped_lock { _mutex };
    return _idleBytes;
}

void DispatchRowPool::giveBack(DispatchRowTable table) noexcept
{
    // A table the pool could not keep even alone is released as it is, never scrubbed first. Every other is
    // kept, evicting what it must, so that its scrub is never wasted.
    auto const bytes = table.reservedBytes();
    if (_limits.maxIdleTables == 0 || bytes > _limits.maxIdleBytes)
        return; // released with it
    // Scrubbed outside the lock: another thread's store ending, or starting, waits for no memset.
    if (!table.scrub(_limits.maxZeroedBytes))
        return; // released with it
    while (true)
    {
        // One least recently returned table at a time makes room, released outside the lock (as it ends at
        // the end of this iteration): another thread waits for no munmap.
        auto evicted = std::optional<DispatchRowTable> {};
        {
            auto const lock = std::scoped_lock { _mutex };
            if (_idle.size() < _limits.maxIdleTables && _idleBytes + bytes <= _limits.maxIdleBytes)
            {
                _idle.push_back(std::move(table)); // within the capacity reserved: no allocation
                _idleBytes += bytes;
                return;
            }
            // Not empty: the table fits alone, so a full pool holds another.
            _idleBytes -= _idle.front().reservedBytes();
            evicted.emplace(std::move(_idle.front()));
            _idle.erase(_idle.begin());
        }
    }
}

} // namespace isoline::runtime
