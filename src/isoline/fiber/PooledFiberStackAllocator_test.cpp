// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <utility>
#include <vector>

#include <isoline/fiber/FiberError.hpp>
#include <isoline/fiber/FiberStack.hpp>
#include <isoline/fiber/FiberStackAllocator.hpp>
#include <isoline/fiber/testing/FakeShadowStackAllocator.hpp>
#include <isoline/platform/ShadowStackStatus.hpp>
#include <isoline/platform/VirtualMemory.hpp>
#include <isoline/platform/testing/RecordingVirtualMemory.hpp>

using isoline::fiber::FiberError;
using isoline::fiber::FiberPoolConfig;
using isoline::fiber::FiberStack;
using isoline::fiber::FiberStackConfig;
using isoline::fiber::IFiberStackAllocator;
using isoline::fiber::PooledFiberStackAllocator;
using isoline::fiber::StackPlacement;
using isoline::fiber::SystemFiberStackAllocator;
using isoline::fiber::testing::FakeShadowStackAllocator;
using isoline::fiber::testing::ShadowStackCallKind;
using isoline::platform::Protection;
using isoline::platform::Region;
using isoline::platform::ShadowStackEnforcement;
using isoline::platform::SystemVirtualMemory;
using isoline::platform::testing::RecordingVirtualMemory;
using isoline::platform::testing::VirtualMemoryCall;

namespace
{

/// Counts what passes through to a system allocator over recorded memory.
class CountingAllocator final: public IFiberStackAllocator
{
  public:
    /// @param enforcement What the fake shadow-stack allocator answers.
    explicit CountingAllocator(ShadowStackEnforcement enforcement):
        _memory { _system, std::nullopt },
        _shadow { enforcement },
        _inner { _memory, _shadow, StackPlacement::Isoline }
    {
    }

    [[nodiscard]] std::expected<FiberStack, FiberError> allocate(FiberStackConfig config) override
    {
        ++_allocations;
        return _inner.allocate(config);
    }

    void release(FiberStack stack) noexcept override
    {
        ++_releases;
        _inner.release(std::move(stack));
    }

    [[nodiscard]] std::size_t allocations() const noexcept { return _allocations; }
    [[nodiscard]] std::size_t releases() const noexcept { return _releases; }
    [[nodiscard]] RecordingVirtualMemory const& memory() const noexcept { return _memory; }
    [[nodiscard]] FakeShadowStackAllocator const& shadow() const noexcept { return _shadow; }

  private:
    SystemVirtualMemory _system;
    RecordingVirtualMemory _memory;
    FakeShadowStackAllocator _shadow;
    SystemFiberStackAllocator _inner;
    std::size_t _allocations = 0;
    std::size_t _releases = 0;
};

/// The protect() calls on @p region.
[[nodiscard]] std::vector<Protection> protectionsOf(RecordingVirtualMemory const& memory, Region region)
{
    auto protections = std::vector<Protection> {};
    for (auto const& call: memory.calls())
        if (call.call == VirtualMemoryCall::Protect && call.region == region)
            protections.push_back(call.protection);
    return protections;
}

/// A stack of @p usableBytes from @p allocator, which must succeed.
[[nodiscard]] FiberStack allocated(IFiberStackAllocator& allocator, uint64_t usableBytes)
{
    auto stack = allocator.allocate(FiberStackConfig { .usableBytes = usableBytes });
    REQUIRE(stack.has_value());
    return std::move(*stack);
}

} // namespace

TEST_CASE("PooledFiberStackAllocator.reusesReleasedStacks")
{
    auto upstream = CountingAllocator { ShadowStackEnforcement::Off };
    auto pool = PooledFiberStackAllocator { upstream, FiberPoolConfig {} };
    auto first = allocated(pool, 100'000);
    auto const lowest = first.lowest();
    pool.release(std::move(first));
    CHECK(pool.pooled() == 1);
    auto const second = allocated(pool, 100'000);
    CHECK(second.lowest() == lowest);
    CHECK(upstream.allocations() == 1);
    CHECK(pool.pooled() == 0);
}

TEST_CASE("PooledFiberStackAllocator.matchesSizesExactly")
{
    auto upstream = CountingAllocator { ShadowStackEnforcement::Off };
    auto pool = PooledFiberStackAllocator { upstream, FiberPoolConfig {} };
    pool.release(allocated(pool, 65'536));
    auto const larger = allocated(pool, uint64_t { 65'536 } * 2);
    CHECK(upstream.allocations() == 2);
    CHECK(pool.pooled() == 1);
    CHECK(larger.usableBytes() == uint64_t { 65'536 } * 2);
}

TEST_CASE("PooledFiberStackAllocator.keepsAtMostItsCapacity")
{
    auto upstream = CountingAllocator { ShadowStackEnforcement::Off };
    {
        auto pool =
            PooledFiberStackAllocator { upstream, FiberPoolConfig { .capacity = 2, .residentLimit = 2 } };
        auto stacks = std::vector<FiberStack> {};
        for (auto count = 0; count < 3; ++count)
            stacks.push_back(allocated(pool, 65'536));
        for (auto& stack: stacks)
            pool.release(std::move(stack));
        CHECK(pool.pooled() == 2);
        CHECK(upstream.releases() == 1);
    }
    // Its destruction hands the rest back.
    CHECK(upstream.releases() == 3);
    CHECK(upstream.memory().calls().back().call == VirtualMemoryCall::Release);
}

TEST_CASE("PooledFiberStackAllocator.decommitsPastTheResidentLimit")
{
    auto upstream = CountingAllocator { ShadowStackEnforcement::Off };
    auto pool = PooledFiberStackAllocator { upstream, FiberPoolConfig { .capacity = 4, .residentLimit = 1 } };
    auto first = allocated(pool, 65'536);
    auto second = allocated(pool, 65'536);
    auto const firstUsable = Region { .base = first.usable().data(), .bytes = first.usableBytes() };
    auto const secondUsable = Region { .base = second.usable().data(), .bytes = second.usableBytes() };
    pool.release(std::move(first));
    pool.release(std::move(second));
    CHECK(pool.pooled() == 2);
    // The first is resident: committed once. The second went past the limit: decommitted, then committed
    // again.
    CHECK(protectionsOf(upstream.memory(), firstUsable) == std::vector { Protection::ReadWrite });
    CHECK(protectionsOf(upstream.memory(), secondUsable)
          == std::vector { Protection::ReadWrite, Protection::None, Protection::ReadWrite });
}

TEST_CASE("PooledFiberStackAllocator.renewsTheShadowStackOnReuse")
{
    auto upstream = CountingAllocator { ShadowStackEnforcement::Enforced };
    auto pool = PooledFiberStackAllocator { upstream, FiberPoolConfig {} };
    auto first = allocated(pool, 65'536);
    auto const old = *first.shadowStack();
    pool.release(std::move(first));
    CHECK(upstream.shadow().calls().size() == 1);
    auto const reused = allocated(pool, 65'536);
    auto const calls = upstream.shadow().calls();
    REQUIRE(calls.size() == 3);
    CHECK(calls[1].kind == ShadowStackCallKind::Unmap);
    CHECK(calls[1].region == old);
    CHECK(calls[2].kind == ShadowStackCallKind::Map);
    CHECK(reused.shadowStack() == calls[2].region);
    CHECK(upstream.allocations() == 1);
}

TEST_CASE("PooledFiberStackAllocator.aRefusedRenewalGoesUpstream")
{
    // The renewal's map is the second the shadow-stack allocator sees.
    auto refusing = FakeShadowStackAllocator { ShadowStackEnforcement::Enforced, 2 };
    auto system = SystemVirtualMemory {};
    auto memory = RecordingVirtualMemory { system, std::nullopt };
    auto upstream = SystemFiberStackAllocator { memory, refusing, StackPlacement::Isoline };
    auto refusingPool = PooledFiberStackAllocator { upstream, FiberPoolConfig {} };
    refusingPool.release(allocated(refusingPool, 65'536));
    auto const renewed = refusingPool.allocate(FiberStackConfig { .usableBytes = 65'536 });
    REQUIRE_FALSE(renewed.has_value());
    CHECK(renewed.error() == FiberError::ShadowStackUnavailable);
    CHECK(refusingPool.pooled() == 0);
    // The stack went back upstream: its reservation is released.
    auto releases = std::size_t { 0 };
    for (auto const& call: memory.calls())
        releases += call.call == VirtualMemoryCall::Release ? 1 : 0;
    CHECK(releases == 1);
}
