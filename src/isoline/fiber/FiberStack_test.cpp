// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <ranges>
#include <utility>
#include <vector>

#include <isoline/fiber/FiberError.hpp>
#include <isoline/fiber/FiberStack.hpp>
#include <isoline/fiber/FiberStackAllocator.hpp>
#include <isoline/fiber/ShadowStackAllocator.hpp>
#include <isoline/fiber/testing/FakeShadowStackAllocator.hpp>
#include <isoline/platform/ShadowStackStatus.hpp>
#include <isoline/platform/VirtualMemory.hpp>
#include <isoline/platform/testing/RecordingVirtualMemory.hpp>

using isoline::fiber::FiberError;
using isoline::fiber::FiberGuardBytes;
using isoline::fiber::FiberStack;
using isoline::fiber::FiberStackConfig;
using isoline::fiber::ShadowStackToken;
using isoline::fiber::StackPlacement;
using isoline::fiber::SystemFiberStackAllocator;
using isoline::fiber::testing::FakeShadowStackAllocator;
using isoline::fiber::testing::ShadowStackCallKind;
using isoline::platform::Protection;
using isoline::platform::Region;
using isoline::platform::ShadowStackEnforcement;
using isoline::platform::SystemVirtualMemory;
using isoline::platform::VirtualMemoryFailure;
using isoline::platform::testing::CallOutcome;
using isoline::platform::testing::CallRefusal;
using isoline::platform::testing::RecordedCall;
using isoline::platform::testing::RecordingVirtualMemory;
using isoline::platform::testing::VirtualMemoryCall;

namespace
{

/// @p bytes rounded up to a multiple of @p unit.
[[nodiscard]] constexpr uint64_t roundUp(uint64_t bytes, uint64_t unit) noexcept
{
    return (bytes + unit - 1) / unit * unit;
}

/// The calls of @p memory of kind @p kind, forwarded or refused.
[[nodiscard]] std::vector<RecordedCall> callsOf(RecordingVirtualMemory const& memory, VirtualMemoryCall kind)
{
    auto calls = memory.calls();
    std::erase_if(calls, [kind](RecordedCall const& call) { return call.call != kind; });
    return calls;
}

/// The usable region of @p stack.
[[nodiscard]] Region usableOf(FiberStack const& stack) noexcept
{
    return Region { .base = stack.usable().data(), .bytes = stack.usableBytes() };
}

} // namespace

TEST_CASE("FiberStack.reservesAGuardBelowTheUsableStack")
{
    auto system = SystemVirtualMemory {};
    auto memory = RecordingVirtualMemory { system, std::nullopt };
    auto shadow = FakeShadowStackAllocator { ShadowStackEnforcement::Off };
    auto allocator = SystemFiberStackAllocator { memory, shadow, StackPlacement::Isoline };
    auto stack = allocator.allocate(FiberStackConfig { .usableBytes = 100'000 });
    REQUIRE(stack.has_value());
    auto const page = memory.pageSize();
    CHECK(stack->placement() == StackPlacement::Isoline);
    CHECK(stack->usableBytes() == roundUp(100'000, page));
    auto const reservations = callsOf(memory, VirtualMemoryCall::Reserve);
    REQUIRE(reservations.size() == 1);
    auto const reservation = reservations.front().region;
    CHECK(reservation.bytes
          == roundUp(FiberGuardBytes + stack->usableBytes(), memory.allocationGranularity()));
    CHECK(stack->lowest() - reinterpret_cast<std::uintptr_t>(reservation.base) == FiberGuardBytes);
    CHECK(stack->top() == stack->lowest() + stack->usableBytes());
    CHECK(stack->top() % 16 == 0);
    auto const protections = callsOf(memory, VirtualMemoryCall::Protect);
    REQUIRE(protections.size() == 1);
    CHECK(protections.back().region == usableOf(*stack));
    CHECK(protections.back().protection == Protection::ReadWrite);
    CHECK_FALSE(stack->shadowStack().has_value());
    // The usable stack is writable: its last byte, where the first frame goes.
    stack->usable().back() = std::byte { 0x5A };
    CHECK(stack->usable().back() == std::byte { 0x5A });
}

TEST_CASE("FiberStack.refusalsAreFiberErrors")
{
    auto system = SystemVirtualMemory {};
    auto shadow = FakeShadowStackAllocator { ShadowStackEnforcement::Off };
    auto const refused = VirtualMemoryFailure {};

    SECTION("a refused reservation is OutOfAddressSpace")
    {
        auto memory = RecordingVirtualMemory { system, CallRefusal { .call = 1, .failure = refused } };
        auto allocator = SystemFiberStackAllocator { memory, shadow, StackPlacement::Isoline };
        auto const stack = allocator.allocate(FiberStackConfig { .usableBytes = 65'536 });
        REQUIRE_FALSE(stack.has_value());
        CHECK(stack.error() == FiberError::OutOfAddressSpace);
        CHECK(memory.calls().size() == 1);
    }

    SECTION("a refused commit is CommitRefused, and the reservation is released")
    {
        auto memory = RecordingVirtualMemory { system, CallRefusal { .call = 2, .failure = refused } };
        auto allocator = SystemFiberStackAllocator { memory, shadow, StackPlacement::Isoline };
        auto const stack = allocator.allocate(FiberStackConfig { .usableBytes = 65'536 });
        REQUIRE_FALSE(stack.has_value());
        CHECK(stack.error() == FiberError::CommitRefused);
        auto const calls = memory.calls();
        REQUIRE(calls.size() == 3);
        CHECK(calls[1].outcome == CallOutcome::Refused);
        CHECK(calls[2].call == VirtualMemoryCall::Release);
        CHECK(calls[2].region == calls[0].region);
        CHECK(calls[2].outcome == CallOutcome::Forwarded);
    }
}

TEST_CASE("FiberStack.mapsAShadowStackOnlyWhenEnforced")
{
    auto system = SystemVirtualMemory {};
    auto memory = RecordingVirtualMemory { system, std::nullopt };
    auto const page = memory.pageSize();

    SECTION("enforced: one as large as the usable stack")
    {
        auto shadow = FakeShadowStackAllocator { ShadowStackEnforcement::Enforced };
        auto allocator = SystemFiberStackAllocator { memory, shadow, StackPlacement::Isoline };
        auto const stack = allocator.allocate(FiberStackConfig { .usableBytes = 100'000 });
        REQUIRE(stack.has_value());
        REQUIRE(shadow.mapped().size() == 1);
        CHECK(shadow.mapped().front().bytes == roundUp(100'000, page));
        CHECK(shadow.mapped().front().bytes == stack->usableBytes());
        CHECK(stack->shadowStack() == shadow.mapped().front());
    }

    SECTION("off: none")
    {
        auto shadow = FakeShadowStackAllocator { ShadowStackEnforcement::Off };
        auto allocator = SystemFiberStackAllocator { memory, shadow, StackPlacement::Isoline };
        auto const stack = allocator.allocate(FiberStackConfig { .usableBytes = 100'000 });
        REQUIRE(stack.has_value());
        CHECK(shadow.calls().empty());
        CHECK_FALSE(stack->shadowStack().has_value());
    }

    SECTION("a refused map is ShadowStackUnavailable, and the reservation is released")
    {
        auto shadow = FakeShadowStackAllocator { ShadowStackEnforcement::Enforced, 1 };
        auto allocator = SystemFiberStackAllocator { memory, shadow, StackPlacement::Isoline };
        auto const stack = allocator.allocate(FiberStackConfig { .usableBytes = 100'000 });
        REQUIRE_FALSE(stack.has_value());
        CHECK(stack.error() == FiberError::ShadowStackUnavailable);
        auto const releases = callsOf(memory, VirtualMemoryCall::Release);
        auto const reserves = callsOf(memory, VirtualMemoryCall::Reserve);
        REQUIRE(releases.size() == 1);
        REQUIRE(reserves.size() == 1);
        CHECK(releases.front().region == reserves.front().region);
    }
}

TEST_CASE("FiberStack.renewsItsShadowStack")
{
    auto system = SystemVirtualMemory {};
    auto memory = RecordingVirtualMemory { system, std::nullopt };

    SECTION("unmap, then map one of the same size")
    {
        auto shadow = FakeShadowStackAllocator { ShadowStackEnforcement::Enforced };
        auto allocator = SystemFiberStackAllocator { memory, shadow, StackPlacement::Isoline };
        auto stack = allocator.allocate(FiberStackConfig { .usableBytes = 65'536 });
        REQUIRE(stack.has_value());
        auto const first = *stack->shadowStack();
        REQUIRE(stack->renewShadowStack().has_value());
        auto const calls = shadow.calls();
        REQUIRE(calls.size() == 3);
        CHECK(calls[1].kind == ShadowStackCallKind::Unmap);
        CHECK(calls[1].region == first);
        CHECK(calls[2].kind == ShadowStackCallKind::Map);
        CHECK(calls[2].region.bytes == first.bytes);
        CHECK(stack->shadowStack() == calls[2].region);
    }

    SECTION("a refused map leaves it without one")
    {
        auto shadow = FakeShadowStackAllocator { ShadowStackEnforcement::Enforced, 2 };
        auto allocator = SystemFiberStackAllocator { memory, shadow, StackPlacement::Isoline };
        auto stack = allocator.allocate(FiberStackConfig { .usableBytes = 65'536 });
        REQUIRE(stack.has_value());
        auto const renewed = stack->renewShadowStack();
        REQUIRE_FALSE(renewed.has_value());
        CHECK(renewed.error() == FiberError::ShadowStackUnavailable);
        CHECK_FALSE(stack->shadowStack().has_value());
        CHECK(shadow.unmapped().size() == 1);
    }

    SECTION("nothing without one")
    {
        auto shadow = FakeShadowStackAllocator { ShadowStackEnforcement::Off };
        auto allocator = SystemFiberStackAllocator { memory, shadow, StackPlacement::Isoline };
        auto stack = allocator.allocate(FiberStackConfig { .usableBytes = 65'536 });
        REQUIRE(stack.has_value());
        CHECK(stack->renewShadowStack().has_value());
        CHECK(shadow.calls().empty());
    }
}

TEST_CASE("FiberStack.tracksItsShadowStacksToken")
{
    auto system = SystemVirtualMemory {};
    auto memory = RecordingVirtualMemory { system, std::nullopt };

    SECTION("fresh, spent by a fiber's entry, fresh again once renewed")
    {
        auto shadow = FakeShadowStackAllocator { ShadowStackEnforcement::Enforced };
        auto allocator = SystemFiberStackAllocator { memory, shadow, StackPlacement::Isoline };
        auto stack = allocator.allocate(FiberStackConfig { .usableBytes = 65'536 });
        REQUIRE(stack.has_value());
        CHECK(stack->shadowStackToken() == ShadowStackToken::Fresh);
        stack->markShadowStackEntered();
        CHECK(stack->shadowStackToken() == ShadowStackToken::Spent);
        REQUIRE(stack->renewShadowStack().has_value());
        CHECK(stack->shadowStackToken() == ShadowStackToken::Fresh);
    }

    SECTION("a move carries it")
    {
        auto shadow = FakeShadowStackAllocator { ShadowStackEnforcement::Enforced };
        auto allocator = SystemFiberStackAllocator { memory, shadow, StackPlacement::Isoline };
        auto stack = allocator.allocate(FiberStackConfig { .usableBytes = 65'536 });
        REQUIRE(stack.has_value());
        stack->markShadowStackEntered();
        auto constructed = FiberStack { std::move(*stack) };
        CHECK(constructed.shadowStackToken() == ShadowStackToken::Spent);

        auto target = allocator.allocate(FiberStackConfig { .usableBytes = 65'536 });
        REQUIRE(target.has_value());
        auto const replaced = *target->shadowStack();
        auto const moved = usableOf(constructed);
        *target = std::move(constructed);
        CHECK(target->shadowStackToken() == ShadowStackToken::Spent);
        CHECK(usableOf(*target) == moved);
        // The assignment gave back what the target owned: its shadow stack and its reservation.
        CHECK(shadow.unmapped() == std::vector { replaced });
        CHECK(callsOf(memory, VirtualMemoryCall::Release).size() == 1);
    }

    SECTION("without a shadow stack there is none to spend")
    {
        auto shadow = FakeShadowStackAllocator { ShadowStackEnforcement::Off };
        auto allocator = SystemFiberStackAllocator { memory, shadow, StackPlacement::Isoline };
        auto stack = allocator.allocate(FiberStackConfig { .usableBytes = 65'536 });
        REQUIRE(stack.has_value());
        stack->markShadowStackEntered();
        CHECK(stack->shadowStackToken() == ShadowStackToken::Fresh);
        CHECK(stack->renewShadowStack().has_value());
        CHECK(shadow.calls().empty());
    }
}

TEST_CASE("FiberStack.aRefusedRenewalIsRetried")
{
    // Otherwise the stack, back in a pool without its shadow stack, would fail every later fiber.
    auto system = SystemVirtualMemory {};
    auto memory = RecordingVirtualMemory { system, std::nullopt };
    auto shadow = FakeShadowStackAllocator { ShadowStackEnforcement::Enforced, 2 };
    auto allocator = SystemFiberStackAllocator { memory, shadow, StackPlacement::Isoline };
    auto stack = allocator.allocate(FiberStackConfig { .usableBytes = 65'536 });
    REQUIRE(stack.has_value());
    auto const refused = stack->renewShadowStack();
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error() == FiberError::ShadowStackUnavailable);
    CHECK(stack->shadowStackToken() == ShadowStackToken::Spent);
    REQUIRE(stack->renewShadowStack().has_value());
    REQUIRE(stack->shadowStack().has_value());
    CHECK(stack->shadowStack()->bytes == stack->usableBytes());
    CHECK(stack->shadowStackToken() == ShadowStackToken::Fresh);
}

TEST_CASE("FiberStack.everyErrorSaysWhatFailed")
{
    for (auto const& row: isoline::fiber::FiberErrorTable)
        CHECK(isoline::fiber::describe(row.error) == row.text);
    CHECK(isoline::fiber::describe(FiberError::BudgetSpent) == "the fiber stack budget is spent");
}

TEST_CASE("FiberStack.systemShadowStackMapsAnswerAsTheKernelDid")
{
    // The answer is read apart from the call, so that both are tested where the CPU has no shadow stacks.
    auto const refused = isoline::fiber::detail::shadowStackOfCall(-1, 4096);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error() == FiberError::ShadowStackUnavailable);
    auto const mapped = isoline::fiber::detail::shadowStackOfCall(0x7000'0000, 4096);
    REQUIRE(mapped.has_value());
    CHECK(*mapped == isoline::fiber::ShadowStackRegion { .base = 0x7000'0000, .bytes = 4096 });
}

#if defined(__linux__)
TEST_CASE("FiberStack.systemShadowStacksAreMappedOrRefused")
{
    // Whether the kernel maps one is the CPU's matter, whatever this process runs on; a size of 0 it never
    // maps.
    auto shadowStacks = isoline::fiber::SystemShadowStackAllocator { ShadowStackEnforcement::Off };
    CHECK_FALSE(shadowStacks.map(0).has_value());
    auto const bytes = SystemVirtualMemory {}.pageSize();
    auto const region =
        shadowStacks.map(bytes).value_or(isoline::fiber::ShadowStackRegion { .base = 0, .bytes = 0 });
    CHECK((region.base == 0 || region.bytes == bytes));
    // Unmapping the empty region munmap() refuses, which changes nothing.
    shadowStacks.unmap(region);
}
#endif

TEST_CASE("FiberStack.releasesWhatItOwns")
{
    auto system = SystemVirtualMemory {};
    auto memory = RecordingVirtualMemory { system, std::nullopt };
    auto shadow = FakeShadowStackAllocator { ShadowStackEnforcement::Enforced };
    auto allocator = SystemFiberStackAllocator { memory, shadow, StackPlacement::Isoline };
    {
        auto stack = allocator.allocate(FiberStackConfig { .usableBytes = 65'536 });
        REQUIRE(stack.has_value());
        // A move hands ownership over: only the last owner releases.
        auto moved = std::move(*stack);
        CHECK(moved.usableBytes() == 65'536);
        CHECK(callsOf(memory, VirtualMemoryCall::Release).empty());
    }
    auto const releases = callsOf(memory, VirtualMemoryCall::Release);
    auto const reserves = callsOf(memory, VirtualMemoryCall::Reserve);
    REQUIRE(releases.size() == 1);
    REQUIRE(reserves.size() == 1);
    CHECK(releases.front().region == reserves.front().region);
    REQUIRE(shadow.unmapped().size() == 1);
    REQUIRE(shadow.mapped().size() == 1);
    // The vectors whole, not their fronts: GCC's s390x release build reports the front of the fresh vector
    // mapped() returns as a potential null dereference (-Werror=null-dereference).
    CHECK(shadow.unmapped() == shadow.mapped());
}

TEST_CASE("FiberStack.decommitsAndCommitsItsUsablePages")
{
    auto system = SystemVirtualMemory {};
    auto memory = RecordingVirtualMemory { system, std::nullopt };
    auto shadow = FakeShadowStackAllocator { ShadowStackEnforcement::Off };
    auto allocator = SystemFiberStackAllocator { memory, shadow, StackPlacement::Isoline };
    auto stack = allocator.allocate(FiberStackConfig { .usableBytes = 65'536 });
    REQUIRE(stack.has_value());
    stack->usable().front() = std::byte { 0x5A };
    REQUIRE(stack->decommit().has_value());
    auto const protections = callsOf(memory, VirtualMemoryCall::Protect);
    REQUIRE(protections.size() == 3);
    CHECK(protections[1].region == usableOf(*stack));
    CHECK(protections[1].protection == Protection::None);
    CHECK(protections[2].region == usableOf(*stack));
    CHECK(protections[2].protection == Protection::ReadWrite);
    // A decommitted page reads zeroes when it is committed again.
    CHECK(stack->usable().front() == std::byte { 0 });
}

TEST_CASE("FiberStack.systemPlacedKnowsOnlyItsSize")
{
    auto const stack = FiberStack::systemPlaced(1'048'576);
    CHECK(stack.placement() == StackPlacement::System);
    CHECK(stack.usableBytes() == 1'048'576);
    CHECK_FALSE(stack.shadowStack().has_value());
    CHECK(stack.fits(FiberStackConfig { .usableBytes = 1'048'576 }));
    CHECK_FALSE(stack.fits(FiberStackConfig { .usableBytes = 1'048'575 }));
}

TEST_CASE("FiberStack.systemPlacementLeavesTheStackToTheOs")
{
    // WindowsFiber's stacks: the allocator reserves nothing and maps no shadow stack, since CreateFiberEx
    // makes both; the stack is the size asked for, so that a pooled one fits exactly the requests it was made
    // for.
    auto system = SystemVirtualMemory {};
    auto memory = RecordingVirtualMemory { system, std::nullopt };
    auto shadow = FakeShadowStackAllocator { ShadowStackEnforcement::Enforced };
    auto allocator = SystemFiberStackAllocator { memory, shadow, StackPlacement::System };
    auto const stack = allocator.allocate(FiberStackConfig { .usableBytes = 100'000 });
    REQUIRE(stack.has_value());
    CHECK(stack->placement() == StackPlacement::System);
    CHECK(stack->usableBytes() == 100'000);
    CHECK(stack->fits(FiberStackConfig { .usableBytes = 100'000 }));
    CHECK_FALSE(stack->shadowStack().has_value());
    CHECK(memory.calls().empty());
    CHECK(shadow.calls().empty());
}

TEST_CASE("FiberStack.errorsHaveTheirText")
{
    STATIC_CHECK(isoline::fiber::describe(FiberError::Unsupported)
                 == "this build has no fiber backend for its target");
}
