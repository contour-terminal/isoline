// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/compiler/FaultSite.hpp>
#include <isoline/execution/CodeRegistry.hpp>
#include <isoline/execution/testing/CodeRegistryAccess.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/runtime/testing/ContractViolation.hpp>

using isoline::compiler::FaultSite;
using isoline::execution::CodeRegion;
using isoline::execution::CodeRegistration;
using isoline::execution::CodeRegistry;
using isoline::execution::RegistryError;
using isoline::execution::testing::CodeRegistryAccess;

namespace
{

/// Two sites, at offsets 4 and 9.
constexpr auto Sites = std::to_array<FaultSite>({ { .codeOffset = 4 }, { .codeOffset = 9 } });

/// Wasmtime's layout.
constexpr auto ParityLayout = isoline::runtime::MemoryLayout { .reservationBytes = uint64_t { 4 } << 30,
                                                               .guardBytes = uint64_t { 32 } << 20 };

/// A region of 0x100 bytes at @p begin, its trap exit at 0xF0 into it.
CodeRegion regionAt(std::uintptr_t begin)
{
    return CodeRegion {
        .begin = begin, .end = begin + 0x100, .sites = Sites, .layout = ParityLayout, .trapExit = begin + 0xF0
    };
}

/// @p registry's registration of regionAt(@p begin), which must succeed.
CodeRegistration registered(CodeRegistry& registry, std::uintptr_t begin)
{
    auto registration = registry.add(regionAt(begin), nullptr);
    REQUIRE(registration.has_value());
    return std::move(*registration);
}

} // namespace

TEST_CASE("CodeRegistry.findsAndForgets")
{
    // A pc in [begin, end) finds the region, every field as it was added; end is exclusive; a pc outside
    // every region finds none; destroying the registration forgets the region.
    auto registry = CodeRegistry { 8 };
    CHECK(registry.capacity() == 8);
    CHECK_FALSE(registry.find(0x1000).has_value());
    {
        auto const registration = registered(registry, 0x1000);
        CHECK(registration.slot() == 0);
        for (auto const pc:
             { std::uintptr_t { 0x1000 }, std::uintptr_t { 0x1004 }, std::uintptr_t { 0x10FF } })
        {
            auto const found = registry.find(pc);
            REQUIRE(found.has_value());
            CHECK(*found == regionAt(0x1000));
        }
        CHECK_FALSE(registry.find(0x1100).has_value());
        CHECK_FALSE(registry.find(0x0FFF).has_value());
        CHECK_FALSE(registry.find(0).has_value());
        auto const second = registered(registry, 0x4000);
        CHECK(second.slot() == 1);
        REQUIRE(registry.find(0x4010).has_value());
        CHECK(registry.find(0x4010)->begin == 0x4000);
        CHECK(registry.find(0x1010)->begin == 0x1000);
    }
    CHECK_FALSE(registry.find(0x1000).has_value());
    CHECK_FALSE(registry.find(0x4010).has_value());
}

TEST_CASE("CodeRegistry.wellFormedRegions")
{
    // What add() requires: code that is not empty and not at 0, its sites sorted, unique and within it, its
    // trap exit within it.
    using isoline::execution::isWellFormed;
    CHECK(isWellFormed(regionAt(0x1000)));
    auto empty = regionAt(0x1000);
    empty.end = empty.begin;
    CHECK_FALSE(isWellFormed(empty));
    CHECK_FALSE(isWellFormed(regionAt(0)));
    constexpr auto Unsorted = std::to_array<FaultSite>({ { .codeOffset = 9 }, { .codeOffset = 4 } });
    constexpr auto Twice = std::to_array<FaultSite>({ { .codeOffset = 4 }, { .codeOffset = 4 } });
    constexpr auto Beyond = std::to_array<FaultSite>({ { .codeOffset = 0x100 } });
    for (auto const sites: { std::span<FaultSite const> { Unsorted },
                             std::span<FaultSite const> { Twice },
                             std::span<FaultSite const> { Beyond } })
    {
        auto region = regionAt(0x1000);
        region.sites = sites;
        CHECK_FALSE(isWellFormed(region));
    }
    auto noSites = regionAt(0x1000);
    noSites.sites = {};
    CHECK(isWellFormed(noSites));
    for (auto const trapExit: { std::uintptr_t { 0x0FFF }, std::uintptr_t { 0x1100 } })
    {
        auto region = regionAt(0x1000);
        region.trapExit = trapExit;
        CHECK_FALSE(isWellFormed(region));
    }
}

TEST_CASE("CodeRegistry.registrationsMove")
{
    // A moved registration holds the slot; the moved-from one removes nothing, and assigning over a live
    // registration removes the region it held first.
    auto registry = CodeRegistry { 4 };
    auto first = registered(registry, 0x1000);
    auto moved = CodeRegistration { std::move(first) };
    CHECK(registry.find(0x1000).has_value());
    auto other = registered(registry, 0x8000);
    other = std::move(moved);
    CHECK(registry.find(0x1000).has_value());
    CHECK_FALSE(registry.find(0x8000).has_value());
}

TEST_CASE("CodeRegistry.refusesWhenFull")
{
    // Capacity 2: a third add is Full; a freed slot is reused, the lowest first.
    auto registry = CodeRegistry { 2 };
    auto first = std::optional<CodeRegistration> { registered(registry, 0x1000) };
    auto const second = registered(registry, 0x2000);
    auto const full = registry.add(regionAt(0x3000), nullptr);
    REQUIRE_FALSE(full.has_value());
    CHECK(full.error() == RegistryError::Full);
    CHECK_FALSE(registry.find(0x3000).has_value());
    first.reset();
    auto const reused = registered(registry, 0x3000);
    CHECK(reused.slot() == 0);
    CHECK(registry.find(0x3000).has_value());
    CHECK(registry.find(0x2000).has_value());
}

TEST_CASE("CodeRegistry.tornSlotIsSkippedNotTheSearch")
{
    // Slot 0 held odd, as a writer midway would: a pc in slot 1 is still found, one in slot 0 is not, and
    // settled again slot 0 is found.
    auto registry = CodeRegistry { 4 };
    auto const first = registered(registry, 0x1000);
    auto const second = registered(registry, 0x2000);
    CodeRegistryAccess::tear(registry, first.slot());
    auto const found = registry.find(0x2010);
    REQUIRE(found.has_value());
    CHECK(*found == regionAt(0x2000));
    CHECK_FALSE(registry.find(0x1010).has_value());
    CodeRegistryAccess::settle(registry, first.slot());
    CHECK(registry.find(0x1010).has_value());
}

TEST_CASE("CodeRegistry.findIsLockFree")
{
    // find() runs in a signal handler: every field it reads is a lock-free atomic on every target.
    STATIC_CHECK(std::atomic<uint32_t>::is_always_lock_free);
    STATIC_CHECK(std::atomic<std::uintptr_t>::is_always_lock_free);
    STATIC_CHECK(std::atomic<uint64_t>::is_always_lock_free);
    STATIC_CHECK(std::atomic<std::size_t>::is_always_lock_free);
    STATIC_CHECK(std::atomic<FaultSite const*>::is_always_lock_free);
}

TEST_CASE("CodeRegistry.racesWithUnregistration", "[threading]")
{
    // Four writers add and remove regions 100'000 times each, in the slots below and above a fixed live
    // region's, while a reader looks up the live region's pc, which it always finds past the writers' torn
    // slots, and random pcs of the writers' regions, which it either misses or finds whole: every field of a
    // region follows from its begin, so a torn read shows as a mismatch. Bounded by a deadline.
    constexpr auto Writers = 4U;
    static constexpr auto RoundsPerWriter = 100'000U;
    constexpr auto Stride = std::uintptr_t { 0x10000 };
    constexpr auto LiveBegin = std::uintptr_t { 0x100'0000 };
    auto registry = CodeRegistry { 16 };
    auto const live = [&] {
        // The writers' slots first, so that the live region sits above slots they keep tearing.
        auto below = std::vector<CodeRegistration> {};
        for (auto const writer: std::views::iota(0U, Writers))
            below.push_back(registered(registry, Stride * (writer + 1)));
        return registered(registry, LiveBegin);
    }();
    REQUIRE(live.slot() == Writers);
    auto stop = std::atomic<uint8_t> { 0 };
    auto torn = std::atomic<uint32_t> { 0 };
    auto missedLive = std::atomic<uint32_t> { 0 };
    auto refused = std::atomic<uint32_t> { 0 };
    auto lookups = std::atomic<uint32_t> { 0 };
    auto reader = std::thread { [&] {
        // A fixed-seed xorshift64: the reader's pcs are the same sequence on every run.
        auto state = uint64_t { 0x9E37'79B9'7F4A'7C15 };
        auto const draw = [&state](uint64_t bound) {
            state ^= state << 13U;
            state ^= state >> 7U;
            state ^= state << 17U;
            return state % bound;
        };
        while (stop.load(std::memory_order_acquire) == 0)
        {
            auto const found = registry.find(LiveBegin + 0x80);
            if (!found || *found != regionAt(LiveBegin))
                missedLive.fetch_add(1, std::memory_order_relaxed);
            auto const begin = Stride * (draw(Writers) + 1);
            if (auto const other = registry.find(begin + draw(0x100)); other && *other != regionAt(begin))
                torn.fetch_add(1, std::memory_order_relaxed);
            lookups.fetch_add(1, std::memory_order_relaxed);
        }
    } };
    auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds { 10 };
    auto writers = std::vector<std::thread> {};
    for (auto const writer: std::views::iota(0U, Writers))
        writers.emplace_back([&registry, &refused, writer, deadline] {
            for ([[maybe_unused]] auto const round: std::views::iota(0U, RoundsPerWriter))
            {
                if (std::chrono::steady_clock::now() > deadline)
                    return;
                if (!registry.add(regionAt(Stride * (writer + 1)), nullptr).has_value())
                    refused.fetch_add(1, std::memory_order_relaxed);
            }
        });
    for (auto& thread: writers)
        thread.join();
    stop.store(1, std::memory_order_release);
    reader.join();
    CHECK(lookups.load() > 0);
    CHECK(refused.load() == 0);
    CHECK(missedLive.load() == 0);
    CHECK(torn.load() == 0);
}

TEST_CASE("Contract.CodeRegistry.capacityIsNotZero", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    std::ignore = CodeRegistry { 0 };
    FAIL("SURVIVED");
}

TEST_CASE("Contract.CodeRegistry.sitesAreSorted", "[.contract]")
{
    // A handler's binary search over unsorted sites would miss a guest's fault.
    isoline::runtime::testing::endAtContractViolation();
    constexpr auto Unsorted = std::to_array<FaultSite>({ { .codeOffset = 9 }, { .codeOffset = 4 } });
    auto registry = CodeRegistry { 2 };
    auto region = regionAt(0x1000);
    region.sites = Unsorted;
    std::ignore = registry.add(region, nullptr);
    FAIL("SURVIVED");
}

TEST_CASE("Contract.CodeRegistry.trapExitIsWithinTheRegion", "[.contract]")
{
    // A fault redirected past the module's code would resume at an address it never generated.
    isoline::runtime::testing::endAtContractViolation();
    auto registry = CodeRegistry { 2 };
    auto region = regionAt(0x1000);
    region.trapExit = region.end;
    std::ignore = registry.add(region, nullptr);
    FAIL("SURVIVED");
}

TEST_CASE("Contract.CodeRegistry.removesOnlyAnOccupiedSlot", "[.contract]")
{
    // Removing a slot no registration holds would empty another module's region, or one being added.
    isoline::runtime::testing::endAtContractViolation();
    auto registry = CodeRegistry { 2 };
    auto const registration = registered(registry, 0x1000);
    CodeRegistryAccess::remove(registry, registration.slot() + 1);
    FAIL("SURVIVED");
}
