// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <new>
#include <ranges>
#include <tuple>
#include <vector>

#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/FunctionArena.hpp>
#include <isoline/runtime/CountingArena.hpp>

using isoline::compiler::FunctionArena;
using isoline::compiler::FunctionArenaSizes;
using isoline::runtime::CountingArena;

namespace
{

/// Small sizes, so that a test sees every rule: 256-byte chunks doubling to 1 KiB, own blocks past 512 bytes.
constexpr auto SmallSizes =
    FunctionArenaSizes { .firstChunkBytes = 256, .largestChunkBytes = 1'024, .ownBlockPastBytes = 512 };

/// A budget no test here reaches.
constexpr auto Budget = uint64_t { 1 } << 30;

/// A compile that is not cancelled.
isoline::compiler::CompileCancellation const running {};

} // namespace

TEST_CASE("FunctionArena.bumpsSmallAllocationsThroughDoublingChunks")
{
    // Allocations of 100 bytes: two to the first 256-byte chunk, then a 512-byte chunk, then 1'024-byte
    // ones; what is charged upstream is the chunks, and a small free gives nothing back.
    auto upstream = CountingArena { Budget, *std::pmr::new_delete_resource() };
    {
        auto arena = FunctionArena { upstream, running, SmallSizes };
        auto pointers = std::vector<void*> {};
        for ([[maybe_unused]] auto const index: std::views::iota(0, 2))
            pointers.push_back(arena.allocate(100, 8));
        CHECK(arena.chunkCount() == 1);
        pointers.push_back(arena.allocate(100, 8));
        CHECK(arena.chunkCount() == 2);
        for ([[maybe_unused]] auto const index: std::views::iota(0, 5))
            pointers.push_back(arena.allocate(100, 8));
        CHECK(arena.chunkCount() == 3);
        auto const charged = upstream.charged();
        arena.deallocate(pointers.front(), 100, 8);
        CHECK(upstream.charged() == charged);
        // No two allocations overlap.
        for (auto const index: std::views::iota(std::size_t { 0 }, pointers.size()))
            for (auto const other: std::views::iota(index + 1, pointers.size()))
            {
                auto const* const first = static_cast<std::byte const*>(pointers[index]);
                auto const* const second = static_cast<std::byte const*>(pointers[other]);
                CHECK((first + 100 <= second || second + 100 <= first));
            }
    }
    CHECK(upstream.charged() == 0);
}

TEST_CASE("FunctionArena.givesALargeAllocationItsOwnBlock")
{
    // Past 512 bytes an allocation takes a block of its own, given back upstream when it is freed: a vector
    // that grows by doubling holds its last buffer only.
    auto upstream = CountingArena { Budget, *std::pmr::new_delete_resource() };
    auto arena = FunctionArena { upstream, running, SmallSizes };
    auto const before = upstream.charged();
    auto* const block = arena.allocate(4'096, 16);
    CHECK(arena.ownBlockCount() == 1);
    CHECK(arena.chunkCount() == 0);
    CHECK(upstream.charged() >= before + 4'096);
    arena.deallocate(block, 4'096, 16);
    CHECK(arena.ownBlockCount() == 0);
    auto grown = std::pmr::vector<uint64_t> { &arena };
    for (auto const value: std::views::iota(uint64_t { 0 }, uint64_t { 10'000 }))
        grown.push_back(value);
    CHECK(arena.ownBlockCount() == 1);
    CHECK(upstream.charged() < before + (grown.capacity() * sizeof(uint64_t)) + 4'096);
}

TEST_CASE("FunctionArena.keepsEachAllocationsAlignment")
{
    auto upstream = CountingArena { Budget, *std::pmr::new_delete_resource() };
    auto arena = FunctionArena { upstream, running, SmallSizes };
    for (auto const alignment:
         { std::size_t { 1 }, std::size_t { 8 }, std::size_t { 16 }, std::size_t { 64 } })
    {
        std::ignore = arena.allocate(3, 1);
        auto* const pointer = arena.allocate(40, alignment);
        CHECK(std::bit_cast<std::uintptr_t>(pointer) % alignment == 0);
    }
    // An allocation that fits no chunk's rest takes a new chunk, whatever its alignment.
    auto* const wide = arena.allocate(500, 64);
    CHECK(std::bit_cast<std::uintptr_t>(wide) % 64 == 0);
}

TEST_CASE("FunctionArena.givesEverythingBackAtTheEnd")
{
    // A function's arena destroyed with chunks and blocks still held, as a cancelled compile leaves it: the
    // counting arena charges nothing after it.
    auto upstream = CountingArena { Budget, *std::pmr::new_delete_resource() };
    {
        auto arena = FunctionArena { upstream, running };
        for (auto const bytes: std::views::iota(std::size_t { 1 }, std::size_t { 2'000 }))
            std::ignore = arena.allocate(bytes * 64, 8);
        CHECK(arena.chunkCount() > 1);
        CHECK(arena.ownBlockCount() > 1);
        CHECK(upstream.charged() > 0);
    }
    CHECK(upstream.charged() == 0);
}

TEST_CASE("FunctionArena.refusesWhatItsUpstreamRefuses")
{
    // Upstream's refusal reaches the caller (a compile's BudgetExceeded), and nothing it already held leaks.
    auto upstream = CountingArena { 8'192, *std::pmr::new_delete_resource() };
    {
        auto arena = FunctionArena { upstream, running, SmallSizes };
        std::ignore = arena.allocate(100, 8);
        CHECK_THROWS_AS(arena.allocate(100'000, 8), std::bad_alloc);
        CHECK(upstream.lastRefusal().has_value());
    }
    CHECK(upstream.charged() == 0);
}

TEST_CASE("FunctionArena.reusesAFreedBlockOfItsClass")
{
    // A small block freed is the next allocation of its size class (a quarter of a power of two: 100 and
    // 110 bytes are both of the 112-byte class), and not one of another class's.
    auto upstream = CountingArena { Budget, *std::pmr::new_delete_resource() };
    auto arena = FunctionArena { upstream, running, SmallSizes };
    auto* const first = arena.allocate(100, 8);
    auto* const other = arena.allocate(40, 8);
    arena.deallocate(first, 100, 8);
    arena.deallocate(other, 40, 8);
    CHECK(arena.allocate(110, 8) == first);
    CHECK(arena.allocate(100, 8) != first);
    CHECK(arena.allocate(33, 8) == other);
}

TEST_CASE("FunctionArena.keepsNoOveralignedBlockForReuse")
{
    // A size class says nothing of an alignment past the granule, so such a block, once freed, is no class's:
    // the next allocation of its size takes new memory.
    auto upstream = CountingArena { Budget, *std::pmr::new_delete_resource() };
    {
        auto arena = FunctionArena { upstream, running, SmallSizes };
        auto* const block = arena.allocate(100, 64);
        arena.deallocate(block, 100, 64);
        CHECK(arena.allocate(100, 64) != block);
        CHECK(arena.allocate(100, 8) != block);
    }
    CHECK(upstream.charged() == 0);
}

TEST_CASE("FunctionArena.keepsNothingForReuseOnceCancelled")
{
    // Once the compile is cancelled, a small free is a no-op: what unwinds a cancelled compile frees nothing
    // one by one, and everything goes back with the chunks.
    auto upstream = CountingArena { Budget, *std::pmr::new_delete_resource() };
    auto cancellation = isoline::compiler::CompileCancellation {};
    {
        auto arena = FunctionArena { upstream, cancellation, SmallSizes };
        auto* const block = arena.allocate(100, 8);
        cancellation.cancel();
        arena.deallocate(block, 100, 8);
        CHECK(arena.allocate(100, 8) != block);
    }
    CHECK(upstream.charged() == 0);
}

TEST_CASE("FunctionArena.equalsOnlyItself")
{
    // What one arena allocated only it frees: it equals no other resource, another arena over the same
    // upstream included.
    auto upstream = CountingArena { Budget, *std::pmr::new_delete_resource() };
    auto arena = FunctionArena { upstream, running, SmallSizes };
    auto other = FunctionArena { upstream, running, SmallSizes };
    CHECK(arena.is_equal(arena));
    CHECK_FALSE(arena.is_equal(other));
    CHECK_FALSE(arena.is_equal(*std::pmr::new_delete_resource()));
}
