// SPDX-License-Identifier: Apache-2.0
#include <isoline/garbagecollection/Heap.hpp>

#include <core/Assert.hpp>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <optional>
#include <span>
#include <utility>

#include <isoline/meta/Check.hpp>

namespace isoline::garbagecollection
{

namespace
{
    /// The other half.
    [[nodiscard]] constexpr HeapHalf otherHalf(HeapHalf half) noexcept
    {
        return half == HeapHalf::A ? HeapHalf::B : HeapHalf::A;
    }
} // namespace

Heap::Heap(IHeapMemory& memory, uint64_t maxBytes) noexcept: _memory { &memory }, _maxBytes { maxBytes }
{
    ISOLINE_PRECONDITION(maxBytes <= MaxHeapBytes);
}

Heap::~Heap()
{
    for (auto const region: _regions)
        if (!region.empty())
            _memory->release(region);
}

uint64_t Heap::halfLimit() const noexcept
{
    return (_maxBytes / 2) & ~uint64_t { ObjectAlignment - 1 };
}

std::optional<HeapOffset> Heap::tryBump(uint64_t bytes) noexcept
{
    ISOLINE_PRECONDITION(bytes >= ObjectHeaderBytes && bytes % ObjectAlignment == 0);
    if (bytes > bound() - _used)
        return std::nullopt;
    // _used + bytes is at most bound(), itself at most HalfCapacityBytes: the offset stays in its half.
    auto const offset = activeHalfStart() + static_cast<HeapOffset>(_used);
    _used += bytes;
    return offset;
}

void Heap::adoptBump(HeapOffset bump) noexcept
{
    ISOLINE_PRECONDITION(_phase == HeapPhase::Allocating && bump % ObjectAlignment == 0
                         && bump >= bumpOffset() && uint64_t { bump } - activeHalfStart() <= bound());
    _used = uint64_t { bump } - activeHalfStart();
}

std::expected<std::span<std::byte>, AllocationFailure> Heap::reserveHalf(uint64_t bytes)
{
    if (bytes > halfLimit())
        return std::unexpected { AllocationFailure { .reason = HeapRefusal::Limit } };
    // halfLimit() is a multiple of ObjectAlignment, so the rounded size stays within it.
    auto const size = (bytes + (ObjectAlignment - 1)) & ~uint64_t { ObjectAlignment - 1 };
    // The memory reserves positive sizes only: a half of no bytes stays an empty region, never reserved.
    if (size == 0)
        return std::span<std::byte> {};
    auto region = _memory->reserve(size);
    Require(!region || region->size() == size);
    Require(!region || std::bit_cast<uintptr_t>(region->data()) % ObjectAlignment == 0);
    return region;
}

std::expected<void, AllocationFailure> Heap::grow(uint64_t bytes)
{
    Require(_phase == HeapPhase::Allocating);
    // _used is at most halfLimit(), so the sum cannot wrap however large @p bytes is.
    auto const needed = _used + std::min(bytes, MaxHeapBytes);
    if (needed > halfLimit())
        return std::unexpected { AllocationFailure { .reason = HeapRefusal::Limit } };
    auto const size = std::min(std::max({ 2 * bound(), MinimumHalfBytes, needed }), halfLimit());
    return reserveHalf(size).transform([&](std::span<std::byte> region) {
        auto& active = _regions[std::to_underlying(_active)];
        if (!active.empty())
        {
            std::memcpy(region.data(), active.data(), static_cast<std::size_t>(_used));
            _memory->release(active);
        }
        active = region;
        refreshWindow();
    });
}

std::expected<void, AllocationFailure> Heap::beginCollection(uint64_t bytes)
{
    Require(_phase == HeapPhase::Allocating);
    return reserveHalf(bytes).transform([&](std::span<std::byte> region) {
        _active = otherHalf(_active);
        _regions[std::to_underlying(_active)] = region;
        _phase = HeapPhase::Collecting;
        _used = 0;
        _gap = 0;
        refreshWindow();
    });
}

void Heap::finishCollection() noexcept
{
    ISOLINE_PRECONDITION(_phase == HeapPhase::Collecting);
    auto& from = _regions[std::to_underlying(otherHalf(_active))];
    if (!from.empty())
        _memory->release(from);
    from = {};
    _phase = HeapPhase::Allocating;
}

void Heap::leaveGap(uint64_t bytes) noexcept
{
    ISOLINE_PRECONDITION(_phase == HeapPhase::Collecting && _used == 0 && bytes % ObjectAlignment == 0
                         && bytes <= bound());
    _used = bytes;
    _gap = bytes;
}

std::span<std::byte> Heap::fromSpace() noexcept
{
    ISOLINE_PRECONDITION(_phase == HeapPhase::Collecting);
    return _regions[std::to_underlying(otherHalf(_active))];
}

std::byte* Heap::locate(HeapOffset offset) const noexcept
{
    auto const half = (offset & HalfBit) == 0 ? HeapHalf::A : HeapHalf::B;
    auto const& region = _regions[std::to_underlying(half)];
    auto const start = HeapHalfTable[std::to_underlying(half)].start;
    ISOLINE_INVARIANT(offset >= start && offset - start < region.size());
    return region.data() + (offset - start);
}

} // namespace isoline::garbagecollection
