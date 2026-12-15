// SPDX-License-Identifier: Apache-2.0
#include <isoline/runtime/DispatchRows.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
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
    _health { std::exchange(other._health, ReservationHealth::Sound) }
{
}

DispatchRowTable& DispatchRowTable::operator=(DispatchRowTable&& other) noexcept
{
    if (this == &other)
        return *this;
    if (_region.base != nullptr)
        std::ignore = _virtualMemory->release(_region);
    _virtualMemory = std::move(other._virtualMemory);
    _region = std::exchange(other._region, platform::Region {});
    _rows = std::exchange(other._rows, nullptr);
    _capacity = std::exchange(other._capacity, 0);
    _committed = std::exchange(other._committed, 0);
    _health = std::exchange(other._health, ReservationHealth::Sound);
    return *this;
}

DispatchRowTable::~DispatchRowTable()
{
    if (_region.base != nullptr)
        std::ignore = _virtualMemory->release(_region);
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

} // namespace isoline::runtime
