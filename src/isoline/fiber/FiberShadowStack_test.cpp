// SPDX-License-Identifier: Apache-2.0
// Fibers on shadow stacks (D5), where this process runs on one: CET's on x86-64, the GCS on arm64. Each case
// skips, or fails, as the shadow-stack decision says (execution/testing/ShadowStacks.hpp); the clang-cet
// preset, CI's Linux arm64 GCS step and its Windows /CETCOMPAT job run them. Where the backend's row leaves
// the fibers' shadow stacks to the OS (UnderShadowStack::SwitchedByOs: SwitchToFiber), the stack carries no
// region of Isoline's: the cases still run every switch under the shadow stack, and check only what Isoline
// owns.
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <ranges>
#include <tuple>
#include <utility>

#include <isoline/execution/testing/RequireShadowStacks.hpp>
#include <isoline/fiber/Fiber.hpp>
#include <isoline/fiber/FiberBackend.hpp>
#include <isoline/fiber/FiberStack.hpp>
#include <isoline/fiber/FiberStackAllocator.hpp>
#include <isoline/fiber/testing/CalleeSavedProbe.hpp>
#include <isoline/fiber/testing/SystemFiberStacks.hpp>

using isoline::fiber::backendOf;
using isoline::fiber::Fiber;
using isoline::fiber::fiberBackendRow;
using isoline::fiber::FiberPoolConfig;
using isoline::fiber::FiberStackConfig;
using isoline::fiber::FiberState;
using isoline::fiber::PooledFiberStackAllocator;
using isoline::fiber::ResumeSignal;
using isoline::fiber::ShadowStackRegion;
using isoline::fiber::StackPlacement;
using isoline::fiber::UnderShadowStack;
using isoline::fiber::testing::readShadowStackPointer;
using isoline::fiber::testing::requireFiberBackends;
using isoline::fiber::testing::runningFiberBackends;
using isoline::fiber::testing::SystemFiberStacks;

namespace
{

/// Calls @p action @p depth calls deep.
ISOLINE_TEST_NOINLINE void callDeep(std::size_t depth, std::function<void()> const& action)
{
    if (depth == 0)
    {
        action();
        return;
    }
    callDeep(depth - 1, action);
}

/// Whether @p pointer lies within @p region, its top included (an empty shadow stack's pointer).
[[nodiscard]] bool within(std::uintptr_t pointer, ShadowStackRegion const& region) noexcept
{
    return region.base <= pointer && pointer <= region.top();
}

/// Whether the host backend's fiber stacks carry the shadow stack Isoline maps for them: they do where the
/// backend switches it itself, and carry none where the OS keeps it.
/// @return Whether they do.
[[nodiscard]] bool fiberStacksCarryIsolinesShadowStack()
{
    auto const keeper = fiberBackendRow(runningFiberBackends().front()).underShadowStack;
    REQUIRE(keeper != UnderShadowStack::Refused);
    return keeper == UnderShadowStack::SwitchedByBackend;
}

} // namespace

TEST_CASE("Fiber.switchesShadowStacks", "[shadow-stack]")
{
    isoline::execution::testing::requireShadowStacks();
    requireFiberBackends();
    auto const ownsRegion = fiberStacksCarryIsolinesShadowStack();
    auto stacks = SystemFiberStacks {};
    static constexpr auto Cycles = 1'000;
    auto insideFiber = 0;
    auto outsideResumer = 0;
    // Where the OS keeps the shadow stacks there is no region of Isoline's to place the pointer in: each side
    // counts the switches it ran instead.
    auto fiber = Fiber::create(
        backendOf(runningFiberBackends().front()), stacks.stack(uint64_t { 256 } * 1024), [&](Fiber& self) {
            auto const region = self.stack().shadowStack();
            for ([[maybe_unused]] auto const cycle: std::views::iota(0, Cycles))
                callDeep(50, [&] {
                    insideFiber += !region || within(readShadowStackPointer(), *region) ? 1 : 0;
                    std::ignore = self.suspend();
                });
        });
    REQUIRE(fiber.has_value());
    REQUIRE((*fiber)->stack().shadowStack().has_value() == ownsRegion);
    auto const region = (*fiber)->stack().shadowStack();
    auto state = FiberState::Suspended;
    for ([[maybe_unused]] auto const cycle: std::views::iota(0, Cycles + 1))
    {
        state = (*fiber)->resume(ResumeSignal::Continue);
        outsideResumer += region && within(readShadowStackPointer(), *region) ? 0 : 1;
    }
    CHECK(state == FiberState::Finished);
    CHECK(insideFiber == Cycles);
    CHECK(outsideResumer == Cycles + 1);
}

TEST_CASE("Fiber.pooledStackReusedUnderShadowStacks", "[shadow-stack]")
{
    // Each fiber's first entry consumes its shadow stack's token: a pooled stack's next fiber needs a fresh
    // one (D5), or rstorssp / gcsss1 faults.
    isoline::execution::testing::requireShadowStacks();
    requireFiberBackends();
    auto const ownsRegion = fiberStacksCarryIsolinesShadowStack();
    auto stacks = SystemFiberStacks {};
    auto pool = PooledFiberStackAllocator { stacks.allocator(), FiberPoolConfig {} };
    auto& backend = backendOf(runningFiberBackends().front());
    auto runs = 0;
    auto lowest = std::uintptr_t { 0 };
    for ([[maybe_unused]] auto const round: std::views::iota(0, 3))
    {
        auto stack = pool.allocate(FiberStackConfig { .usableBytes = uint64_t { 128 } * 1024 });
        REQUIRE(stack.has_value());
        REQUIRE(stack->shadowStack().has_value() == ownsRegion);
        // A system-placed stack keeps its address to itself; pooled() shows its reuse alike.
        if (stack->placement() == StackPlacement::Isoline)
        {
            if (lowest == 0)
                lowest = stack->lowest();
            CHECK(stack->lowest() == lowest);
        }
        auto fiber = Fiber::create(backend, std::move(*stack), [&](Fiber& self) {
            callDeep(10, [&] { std::ignore = self.suspend(); });
            ++runs;
        });
        REQUIRE(fiber.has_value());
        CHECK((*fiber)->resume(ResumeSignal::Continue) == FiberState::Suspended);
        CHECK((*fiber)->resume(ResumeSignal::Continue) == FiberState::Finished);
        pool.release(Fiber::retire(std::move(*fiber)));
    }
    CHECK(runs == 3);
    CHECK(pool.pooled() == 1);
}

TEST_CASE("Fiber.retiredStackReusedWithoutThePoolUnderShadowStacks", "[shadow-stack]")
{
    // No pool renews the token the first fiber's entry consumed: Fiber::create() does, or the next fiber's
    // rstorssp / gcsss1 faults (#225).
    isoline::execution::testing::requireShadowStacks();
    requireFiberBackends();
    auto stacks = SystemFiberStacks {};
    auto& backend = backendOf(runningFiberBackends().front());
    auto allocated = stacks.allocator().allocate(FiberStackConfig { .usableBytes = uint64_t { 128 } * 1024 });
    REQUIRE(allocated.has_value());
    auto stack = std::move(*allocated);
    auto runs = 0;
    for ([[maybe_unused]] auto const round: std::views::iota(0, 3))
    {
        auto fiber = Fiber::create(backend, std::move(stack), [&](Fiber& self) {
            callDeep(10, [&] { std::ignore = self.suspend(); });
            ++runs;
        });
        REQUIRE(fiber.has_value());
        CHECK((*fiber)->resume(ResumeSignal::Continue) == FiberState::Suspended);
        CHECK((*fiber)->resume(ResumeSignal::Continue) == FiberState::Finished);
        stack = Fiber::retire(std::move(*fiber));
    }
    CHECK(runs == 3);
}
