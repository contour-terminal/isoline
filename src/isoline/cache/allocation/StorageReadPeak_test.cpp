// SPDX-License-Identifier: Apache-2.0
//
// That a read refused for its size costs what the refusal costs, not what the entry would: the global
// allocation functions are replaced (core-cpp's ReplacedGlobalAllocation), so this binary sees the peak of
// the bytes live while the read runs. A binary of its own, because the replacement is global.
#include <core/testing/ReplacedGlobalAllocation.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <new>

#include <isoline/cache/CacheStorage.hpp>
#include <isoline/cache/testing/StorageTestSupport.hpp>

using isoline::cache::StorageErrorCode;
using isoline::cache::testing::contentsOf;
using isoline::cache::testing::keyNumbered;
using isoline::cache::testing::StorageFixture;
using isoline::cache::testing::StorageKind;

namespace
{

/// The bytes the replaced allocation functions hand out and have not been given back, and their peak.
struct LiveBytes
{
    std::atomic<std::size_t> live { 0 }; ///< Allocated and not yet freed.
    std::atomic<std::size_t> peak { 0 }; ///< The most live at once since the last reset.
};

/// The one count: the allocation functions are global, so what they update is too.
LiveBytes counted;

/// How much room each block keeps in front of what it hands out, for its size; aligned as new must be.
constexpr auto HeaderBytes = alignof(std::max_align_t);

} // namespace

void* core::testing::replacedAllocate(std::size_t size)
{
    auto* const block = static_cast<std::byte*>(std::malloc(size + HeaderBytes));
    if (block == nullptr)
        throw std::bad_alloc {};
    std::memcpy(block, &size, sizeof(size));
    auto const live = counted.live.fetch_add(size) + size;
    auto peak = counted.peak.load();
    while (live > peak && !counted.peak.compare_exchange_weak(peak, live))
    {
    }
    return block + HeaderBytes;
}

void core::testing::replacedRelease(void* storage) noexcept
{
    if (storage == nullptr)
        return;
    auto* const block = static_cast<std::byte*>(storage) - HeaderBytes;
    auto size = std::size_t { 0 };
    std::memcpy(&size, block, sizeof(size));
    counted.live.fetch_sub(size);
    std::free(block);
}

TEST_CASE("Storage.readStopsAtTheCapWithinItsMemory")
{
    constexpr auto EntryBytes = std::size_t { 1 } << 20U;
    constexpr auto CapBytes = std::uint64_t { 1 } << 10U;
    constexpr auto AllowedOverTheCap = std::size_t { 64 } << 10U;
    auto const kind = GENERATE(StorageKind::InMemory, StorageKind::Directory);
    CAPTURE(nameOf(kind));
    auto fixture = StorageFixture { kind };
    REQUIRE(fixture.run(fixture.storage().write(keyNumbered(1), contentsOf(EntryBytes, 0x11))).has_value());

    auto const baseline = counted.live.load();
    counted.peak.store(baseline);
    auto const capped = fixture.run(fixture.storage().read(keyNumbered(1), CapBytes));
    auto const peak = counted.peak.load() - baseline;
    REQUIRE_FALSE(capped.has_value());
    CHECK(capped.error().code == StorageErrorCode::TooLarge);
    CAPTURE(peak);
    CHECK(peak < CapBytes + AllowedOverTheCap);
}
