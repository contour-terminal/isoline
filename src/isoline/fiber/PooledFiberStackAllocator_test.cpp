// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include <isoline/fiber/Fiber.hpp>
#include <isoline/fiber/FiberBackend.hpp>
#include <isoline/fiber/FiberError.hpp>
#include <isoline/fiber/FiberStack.hpp>
#include <isoline/fiber/FiberStackAllocator.hpp>
#include <isoline/fiber/testing/FakeShadowStackAllocator.hpp>
#include <isoline/platform/ShadowStackStatus.hpp>
#include <isoline/platform/VirtualMemory.hpp>
#include <isoline/platform/testing/RecordingVirtualMemory.hpp>
#include <isoline/runtime/testing/ContractViolation.hpp>

using isoline::fiber::BudgetedFiberStackAllocator;
using isoline::fiber::Fiber;
using isoline::fiber::FiberBackend;
using isoline::fiber::FiberError;
using isoline::fiber::FiberMain;
using isoline::fiber::FiberPoolConfig;
using isoline::fiber::FiberStack;
using isoline::fiber::FiberStackConfig;
using isoline::fiber::IFiberBackend;
using isoline::fiber::IFiberStackAllocator;
using isoline::fiber::IFiberSwitcher;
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

/// A backend that refuses every fiber.
class RefusingBackend final: public IFiberBackend
{
  public:
    [[nodiscard]] FiberBackend kind() const noexcept override { return FiberBackend::None; }

    [[nodiscard]] std::expected<std::unique_ptr<IFiberSwitcher>, FiberError> prepare(
        [[maybe_unused]] FiberStack& stack,
        [[maybe_unused]] FiberMain main,
        [[maybe_unused]] void* argument) noexcept override
    {
        return std::unexpected { FiberError::SystemRefused };
    }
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

TEST_CASE("PooledFiberStackAllocator.aRefusedDecommitGoesUpstream")
{
    // Past the resident limit a stack is decommitted before it is kept; one whose pages the system will not
    // take back goes upstream instead. The allocation's reserve and protect are the first two calls.
    auto refused = isoline::platform::testing::CallRefusal { .call = 3, .failure = {}, .calls = 1 };
    auto shadow = FakeShadowStackAllocator { ShadowStackEnforcement::Off };
    auto system = SystemVirtualMemory {};
    auto memory = RecordingVirtualMemory { system, refused };
    auto upstream = SystemFiberStackAllocator { memory, shadow, StackPlacement::Isoline };
    auto pool = PooledFiberStackAllocator { upstream, FiberPoolConfig { .capacity = 2, .residentLimit = 0 } };
    pool.release(allocated(pool, 65'536));
    CHECK(pool.pooled() == 0);
    CHECK(std::ranges::count(
              memory.calls(), VirtualMemoryCall::Release, &isoline::platform::testing::RecordedCall::call)
          == 1);
}

TEST_CASE("PooledFiberStackAllocator.aBudgetGivesARefusedStacksChargeBack")
{
    auto shadow = FakeShadowStackAllocator { ShadowStackEnforcement::Off };
    auto system = SystemVirtualMemory {};
    auto memory = RecordingVirtualMemory {
        system, isoline::platform::testing::CallRefusal { .call = 1, .failure = {}, .calls = 1 }
    };
    auto upstream = SystemFiberStackAllocator { memory, shadow, StackPlacement::Isoline };
    auto budgeted = BudgetedFiberStackAllocator { upstream, 3'000, 1'000 };
    auto const stack = budgeted.allocate(FiberStackConfig { .usableBytes = 65'536 });
    REQUIRE_FALSE(stack.has_value());
    CHECK(stack.error() == FiberError::OutOfAddressSpace);
    CHECK(budgeted.charged() == 0);
}

TEST_CASE("PooledFiberStackAllocator.aRefusedFiberReturnsItsStack")
{
    auto upstream = CountingAllocator { ShadowStackEnforcement::Off };
    auto pool = PooledFiberStackAllocator { upstream, FiberPoolConfig {} };
    auto refusing = RefusingBackend {};
    auto const fiber = Fiber::create(refusing, allocated(pool, 65'536), [](Fiber&) {}, pool);
    REQUIRE_FALSE(fiber.has_value());
    CHECK(fiber.error() == FiberError::SystemRefused);
    // The stack went back to the pool, not to the system.
    CHECK(pool.pooled() == 1);
    CHECK(upstream.releases() == 0);
}

TEST_CASE("PooledFiberStackAllocator.aBudgetBehindItChargesUntilReleasedUpstream")
{
    auto upstream = CountingAllocator { ShadowStackEnforcement::Off };
    auto budgeted = BudgetedFiberStackAllocator { upstream, 3'000, 1'000 };
    auto pool = PooledFiberStackAllocator { budgeted, FiberPoolConfig { .capacity = 1, .residentLimit = 1 } };
    auto first = allocated(pool, 65'536);
    auto second = allocated(pool, 65'536);
    auto third = allocated(pool, 65'536);
    CHECK(budgeted.charged() == 3'000);
    // Charge before allocate: a fourth would pass the budget, and nothing is mapped for it.
    auto const fourth = pool.allocate(FiberStackConfig { .usableBytes = 65'536 });
    REQUIRE_FALSE(fourth.has_value());
    CHECK(fourth.error() == FiberError::BudgetSpent);
    CHECK(upstream.allocations() == 3);
    // A pooled stack stays charged; one the pool hands back upstream is released.
    pool.release(std::move(first));
    CHECK(budgeted.charged() == 3'000);
    pool.release(std::move(second));
    CHECK(budgeted.charged() == 2'000);
    budgeted.release(std::move(third));
    CHECK(budgeted.charged() == 1'000);
}

TEST_CASE("Contract.BudgetedFiberStackAllocator.releaseOnlyWhatItHandedOut", "[.contract]")
{
    // A stack the budget never charged, released through it, would wrap its charge to nearly 2^64.
    isoline::runtime::testing::endAtContractViolation();
    auto upstream = CountingAllocator { ShadowStackEnforcement::Off };
    auto budgeted = BudgetedFiberStackAllocator { upstream, 3'000, 1'000 };
    budgeted.release(allocated(upstream, 65'536));
    FAIL("SURVIVED: a stack the budget did not hand out was released through it");
}

TEST_CASE("PooledFiberStackAllocator.createRenewsASpentStackOrGivesItBack")
{
    // Fiber::create() with an allocator renews a spent stack too; refused, the stack goes back to the
    // allocator once, and the pool's next allocation renews it.
    auto refusing = FakeShadowStackAllocator { ShadowStackEnforcement::Enforced, 2 };
    auto system = SystemVirtualMemory {};
    auto memory = RecordingVirtualMemory { system, std::nullopt };
    auto upstream = SystemFiberStackAllocator { memory, refusing, StackPlacement::Isoline };
    auto pool = PooledFiberStackAllocator { upstream, FiberPoolConfig {} };
    auto backend = RefusingBackend {};
    auto stack = allocated(pool, 65'536);
    stack.markShadowStackEntered();
    auto const refused = Fiber::create(backend, std::move(stack), {}, pool);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error() == FiberError::ShadowStackUnavailable);
    CHECK(pool.pooled() == 1);

    auto recovered = allocated(pool, 65'536);
    CHECK(recovered.shadowStack().has_value());
    recovered.markShadowStackEntered();
    auto const prepared = Fiber::create(backend, std::move(recovered), {}, pool);
    REQUIRE_FALSE(prepared.has_value());
    CHECK(prepared.error() == FiberError::SystemRefused);
    CHECK(refusing.mapped().size() == 3);
    CHECK(pool.pooled() == 1);
}
