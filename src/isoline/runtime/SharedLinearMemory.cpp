// SPDX-License-Identifier: Apache-2.0
#include <isoline/runtime/SharedLinearMemory.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <span>
#include <utility>

#include <isoline/binary/Types.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/SharedBulk.hpp>

namespace isoline::runtime
{

namespace
{
    /// The most pages a shared memory of @p type may reach by its type: its declared maximum, capped by what
    /// its address type indexes and by what a byte count expresses.
    [[nodiscard]] constexpr uint64_t typeReachPages(binary::MemoryType const& type) noexcept
    {
        auto const reach =
            std::min(binary::maxPages(type), std::numeric_limits<uint64_t>::max() / binary::pageSize(type));
        return std::min(*type.limits.max, reach);
    }

    /// The most pages an Explicit reservation of at most @p reservableBytes holds beside its tail.
    [[nodiscard]] constexpr uint64_t reservablePages(uint64_t reservableBytes, uint64_t pageBytes) noexcept
    {
        return (reservableBytes - std::min(reservableBytes, MaxAccessWidth)) / pageBytes;
    }

    /// Whether [offset, offset + count) lies within @p size bytes.
    [[nodiscard]] constexpr bool within(uint64_t offset, uint64_t count, uint64_t size) noexcept
    {
        return offset <= size && count <= size - offset;
    }
} // namespace

std::expected<std::shared_ptr<SharedLinearMemory>, Refusal> SharedLinearMemory::create(
    binary::MemoryType const& type,
    uint64_t budgetBytes,
    SharedBoundsStrategy strategy,
    SharedMemoryOptions const& options,
    ISharedMemoryAllocator& allocator) noexcept
{
    ISOLINE_PRECONDITION(type.sharing == binary::Sharing::Shared && type.limits.max.has_value()
                         && type.pageSizeLog2 < binary::PageSizeLog2Limit);
    auto const pageBytes = binary::pageSize(type);
    auto const reach = typeReachPages(type);
    if (type.limits.min > reach)
        return std::unexpected { Refusal::TypeMaximum };
    // D4: the smallest of the declared maximum, the creator's budget and the reservable address space.
    auto const budget = budgetBytes / pageBytes;
    // A GuardPages reservation is fixed, whatever the maximum: the host holds it whole, or not at all.
    if (strategy.check == BoundsCheck::GuardPages
        && reservationBytes(strategy, 0) > allocator.reservableBytes())
        return std::unexpected { Refusal::HostMemory };
    auto const reservable = strategy.check == BoundsCheck::GuardPages
                                ? reach
                                : reservablePages(allocator.reservableBytes(), pageBytes);
    auto effective = reach;
    auto clamp = MaximumClamp::None;
    if (budget < effective)
    {
        effective = budget;
        clamp = MaximumClamp::Budget;
    }
    if (reservable < effective)
    {
        effective = reservable;
        clamp = MaximumClamp::Reservable;
    }
    if (type.limits.min > effective)
        return std::unexpected { MaximumClampTable[static_cast<std::size_t>(clamp)].growRefusal };
    auto const initialBytes = type.limits.min * pageBytes;
    auto const reservationSize = reservationBytes(strategy, effective * pageBytes);
    // Steps rather than a monadic chain: the allocator's contract is checked in this noexcept function
    // itself.
    auto reservation = allocator.reserve(reservationSize);
    if (!reservation)
        return std::unexpected { reservation.error() };
    // The allocator's contract, not the guest's: a reservation of the bytes asked for.
    auto& granted = *reservation;
    ISOLINE_INVARIANT(granted != nullptr && granted->reservedBytes() >= reservationSize);
    // An embedder's reservation may be anywhere: refused, rather than checked, where it misses the alignment
    // an aligned guest atomic needs to stay aligned on the host.
    if (reinterpret_cast<uintptr_t>(granted->base()) % SharedReservationAlignment != 0)
        return std::unexpected { Refusal::Embedder };
    if (auto const committed = granted->commit(initialBytes); !committed)
        return std::unexpected { committed.error() };
    try
    {
        return std::make_shared<SharedLinearMemory>(
            Key {}, type, strategy, options, effective, clamp, std::move(granted), initialBytes);
    }
    catch (std::bad_alloc const&)
    {
        // uncovered-begin(bad-alloc)
        return std::unexpected { Refusal::HostMemory };
    }
    // uncovered-end(bad-alloc)
}

SharedLinearMemory::SharedLinearMemory(Key /*key*/,
                                       binary::MemoryType const& type,
                                       SharedBoundsStrategy strategy,
                                       SharedMemoryOptions const& options,
                                       uint64_t effectiveMaximumPages,
                                       MaximumClamp clamp,
                                       std::unique_ptr<ISharedMemoryReservation> reservation,
                                       uint64_t initialBytes) noexcept:
    _type { type },
    _strategy { strategy },
    _options { options },
    _effectiveMaximumPages { effectiveMaximumPages },
    _clamp { clamp },
    _reservation { std::move(reservation) },
    _base { _reservation->base() },
    _view { .base = _base, .bytes = initialBytes },
    _waiters { _base }
{
}

std::expected<uint64_t, Refusal> SharedLinearMemory::grow(uint64_t deltaPages) noexcept
{
    auto const pageBytes = binary::pageSize(_type);
    auto const lock = std::scoped_lock { _growth };
    // Only grow() writes the length, under this lock, so a relaxed load reads the latest.
    auto const oldPages = relaxedSizeBytes() / pageBytes;
    if (deltaPages == 0)
        return oldPages;
    if (deltaPages > typeReachPages(_type) - oldPages)
        return std::unexpected { Refusal::TypeMaximum };
    if (deltaPages > _effectiveMaximumPages - oldPages)
        return std::unexpected { MaximumClampTable[static_cast<std::size_t>(_clamp)].growRefusal };
    auto const newBytes = (oldPages + deltaPages) * pageBytes;
    // Committed first, published after: an agent that reads the new length finds its bytes readable.
    return _reservation->commit(newBytes).transform([&] {
        AtomicCell::store<std::memory_order_seq_cst, uint64_t>(reinterpret_cast<std::byte*>(&_view.bytes),
                                                               newBytes);
        return oldPages;
    });
}

void SharedLinearMemory::read(uint64_t offset, std::span<std::byte> destination) const noexcept
{
    ISOLINE_PRECONDITION(within(offset, destination.size(), sizeBytes()));
    sharedCopy(destination.data(), _base + offset, destination.size());
}

void SharedLinearMemory::write(uint64_t offset, std::span<std::byte const> source) noexcept
{
    ISOLINE_PRECONDITION(within(offset, source.size(), sizeBytes()));
    sharedWrite(_base + offset, source);
}

} // namespace isoline::runtime
