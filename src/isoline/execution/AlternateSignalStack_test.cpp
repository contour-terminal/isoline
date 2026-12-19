// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <memory>
#include <optional>
#include <ranges>
#include <tuple>

#include <isoline/execution/AlternateSignalStack.hpp>
#include <isoline/platform/AlternateStack.hpp>
#include <isoline/platform/ThisPlatform.hpp>
#include <isoline/platform/VirtualMemory.hpp>
#include <isoline/platform/testing/FakeAlternateStack.hpp>
#include <isoline/platform/testing/RecordingVirtualMemory.hpp>
#include <isoline/runtime/testing/ContractViolation.hpp>

using isoline::execution::AlternateSignalStack;
using isoline::execution::AlternateSignalStackError;
using isoline::execution::AlternateSignalStacks;
using isoline::platform::AlternateStackSetting;
using isoline::platform::AlternateStackState;
using isoline::platform::Protection;
using isoline::platform::StackArea;
using isoline::platform::SystemVirtualMemory;
using isoline::platform::testing::CallRefusal;
using isoline::platform::testing::FakeAlternateStack;
using isoline::platform::testing::RecordingVirtualMemory;
using isoline::platform::testing::VirtualMemoryCall;

namespace
{

/// How many of @p memory's calls were @p call.
[[nodiscard]] std::size_t callsOf(RecordingVirtualMemory const& memory, VirtualMemoryCall call)
{
    return static_cast<std::size_t>(
        std::ranges::count(memory.calls(), call, &isoline::platform::testing::RecordedCall::call));
}

/// A stack of another's at an address nothing maps: what a sanitizer or a host runtime installed.
[[nodiscard]] AlternateStackSetting foreignStack(uint64_t bytes, uint32_t flags = 0) noexcept
{
    return AlternateStackSetting {
        .area =
            StackArea { .base = reinterpret_cast<std::byte*>(std::uintptr_t { 0x10'0000 }), .bytes = bytes },
        .flags = flags
    };
}

/// The system's address space, and one recording every call into it.
struct RecordedMemory
{
    SystemVirtualMemory system {};
    std::shared_ptr<RecordingVirtualMemory> memory;

    explicit RecordedMemory(std::optional<CallRefusal> refusal = std::nullopt):
        memory { std::make_shared<RecordingVirtualMemory>(system, refusal) }
    {
    }
};

} // namespace

TEST_CASE("AlternateSignalStack.installsWhenNone")
{
    // A stack of whole pages, at least four times the system's minimum, committed and installed above the
    // platform row's guard: the reservation's first alternateStackGuardBytes are never committed.
    auto const recorded = RecordedMemory {};
    auto const& memory = *recorded.memory;
    auto const stacks = std::make_shared<FakeAlternateStack>();
    stacks->minimum = uint64_t { 16 } << 10;
    auto const pageSize = memory.pageSize();
    {
        auto stack = AlternateSignalStack::create(stacks, recorded.memory, 100);
        REQUIRE(stack.has_value());
        CHECK(stacks->installs == 1);
        CHECK(stacks->installed == AlternateStackSetting { .area = (*stack)->area(), .flags = 0 });
        CHECK((*stack)->area().bytes >= 4 * stacks->minimum);
        CHECK((*stack)->area().bytes % pageSize == 0);
        CHECK((*stack)->replaced() == AlternateStackSetting {});
        REQUIRE(memory.calls().size() == 2);
        auto const reserved = memory.calls()[0].region;
        CHECK(memory.calls()[0].call == VirtualMemoryCall::Reserve);
        CHECK(memory.calls()[1].call == VirtualMemoryCall::Protect);
        CHECK(memory.calls()[1].protection == Protection::ReadWrite);
        CHECK(memory.calls()[1].region.base == (*stack)->area().base);
        // The guard: more than a page, at least the row's, below the stack and never committed.
        auto const guard = std::max(isoline::platform::ThisPlatform.alternateStackGuardBytes, pageSize);
        auto const below = static_cast<uint64_t>((*stack)->area().base - reserved.base);
        CHECK(below >= guard);
        CHECK((*stack)->area().base + (*stack)->area().bytes == reserved.base + reserved.bytes);
    }
    CHECK(stacks->disables == 1);
    CHECK(callsOf(memory, VirtualMemoryCall::Release) == 1);
}

TEST_CASE("AlternateSignalStack.askedSizeWinsOverTheMinimum")
{
    // A size asked for above the minimum is the stack's, in whole pages.
    auto const memory = std::make_shared<SystemVirtualMemory>();
    auto const stacks = std::make_shared<FakeAlternateStack>();
    auto const asked = uint64_t { 64 } << 10;
    auto const stack = AlternateSignalStack::create(stacks, memory, asked + 1);
    REQUIRE(stack.has_value());
    CHECK((*stack)->area().bytes >= asked + 1);
    CHECK((*stack)->area().bytes < asked + 1 + memory->pageSize());
}

TEST_CASE("AlternateSignalStack.sizesBeyondAU64AreRefused")
{
    // A size asked for, or a system minimum, whose stack in whole pages is no u64: MapRefused, and nothing is
    // asked of the address space.
    for (auto const& [asked, minimum]:
         { std::pair { std::numeric_limits<uint64_t>::max(), uint64_t { 2'048 } },
           std::pair { std::numeric_limits<uint64_t>::max() - 1, uint64_t { 2'048 } },
           std::pair { uint64_t { 100 }, std::numeric_limits<uint64_t>::max() / 2 } })
    {
        INFO("asked " << asked << ", minimum " << minimum);
        auto const recorded = RecordedMemory {};
        auto const stacks = std::make_shared<FakeAlternateStack>();
        stacks->minimum = minimum;
        auto const stack = AlternateSignalStack::create(stacks, recorded.memory, asked);
        REQUIRE_FALSE(stack.has_value());
        CHECK(stack.error() == AlternateSignalStackError::MapRefused);
        CHECK(recorded.memory->calls().empty());
        CHECK(stacks->installs == 0);
    }
}

TEST_CASE("AlternateSignalStack.reservationBeyondAU64IsRefused")
{
    // A stack and its guard that fit a u64 in whole pages, but not once rounded up to an allocation granule
    // larger than a page (Windows' 64 KiB): MapRefused, nothing reserved.
    class GranularMemory final: public isoline::platform::IVirtualMemory
    {
      public:
        [[nodiscard]] uint64_t pageSize() const noexcept override { return 4'096; }
        [[nodiscard]] uint64_t allocationGranularity() const noexcept override { return 65'536; }
        [[nodiscard]] uint64_t reservableBytes() const noexcept override
        {
            return isoline::platform::reservableBytesUnder(std::nullopt);
        }
        [[nodiscard]] isoline::platform::DecommitKind decommitKind() const noexcept override
        {
            return isoline::platform::ThisPlatform.decommit;
        }
        [[nodiscard]] std::expected<isoline::platform::Region, isoline::platform::VirtualMemoryFailure>
        reserve(uint64_t /*bytes*/) noexcept override
        {
            ++reserves;
            return std::unexpected { isoline::platform::VirtualMemoryFailure {} };
        }
        [[nodiscard]] std::expected<void, isoline::platform::VirtualMemoryFailure> protect(
            isoline::platform::Region /*region*/,
            isoline::platform::Protection /*protection*/) noexcept override
        {
            return {};
        }
        [[nodiscard]] std::expected<void, isoline::platform::VirtualMemoryFailure> release(
            isoline::platform::Region /*region*/) noexcept override
        {
            return {};
        }
        std::size_t reserves = 0;
    };
    auto const memory = std::make_shared<GranularMemory>();
    auto const guard = std::max(isoline::platform::ThisPlatform.alternateStackGuardBytes, uint64_t { 4'096 });
    auto const asked = std::numeric_limits<uint64_t>::max() - 4'095 - guard;
    auto const stack = AlternateSignalStack::create(std::make_shared<FakeAlternateStack>(), memory, asked);
    REQUIRE_FALSE(stack.has_value());
    CHECK(stack.error() == AlternateSignalStackError::MapRefused);
    CHECK(memory->reserves == 0);
}

TEST_CASE("AlternateSignalStack.keepsAnExistingOne")
{
    // A thread with an alternate signal stack of someone else's that a signal frame fits (MinimumMultiple ×
    // the minimum) keeps it: nothing is mapped or installed.
    auto const recorded = RecordedMemory {};
    auto const stacks = std::make_shared<FakeAlternateStack>();
    stacks->state = AlternateStackState::Installed;
    stacks->setting = foreignStack(AlternateSignalStack::MinimumMultiple * stacks->minimum);
    auto registry = AlternateSignalStacks {};
    auto const stack = registry.prepare(stacks, recorded.memory, 65'536);
    REQUIRE(stack.has_value());
    CHECK(*stack == nullptr);
    CHECK(stacks->installs == 0);
    CHECK(recorded.memory->calls().empty());
}

TEST_CASE("AlternateSignalStack.replacesASmallOneAndPutsItBack")
{
    // A host runtime's stack too small for a signal frame (Rust's std installs about 8 KiB) is replaced for
    // as long as Isoline's lives, then installed again exactly as it was: its area and its flags.
    auto const recorded = RecordedMemory {};
    auto const stacks = std::make_shared<FakeAlternateStack>();
    stacks->minimum = uint64_t { 4 } << 10;
    stacks->state = AlternateStackState::Installed;
    auto const original =
        foreignStack((AlternateSignalStack::MinimumMultiple * stacks->minimum) - 1, 0x8000'0000);
    stacks->setting = original;
    auto registry = AlternateSignalStacks {};
    {
        auto const stack = registry.prepare(stacks, recorded.memory, 65'536);
        REQUIRE(stack.has_value());
        REQUIRE(*stack != nullptr);
        CHECK((*stack)->replaced() == original);
        CHECK(stacks->installs == 1);
        CHECK(stacks->current().area == (*stack)->area());
    }
    CHECK(stacks->installs == 2);
    CHECK(stacks->installed == original);
    CHECK(stacks->current() == original);
    CHECK(stacks->disables == 0);
    CHECK(callsOf(*recorded.memory, VirtualMemoryCall::Release) == 1);
}

TEST_CASE("AlternateSignalStack.notNeededWhereTheSystemHasNone")
{
    // Windows: nothing to set up.
    auto const recorded = RecordedMemory {};
    auto const stacks = std::make_shared<FakeAlternateStack>();
    stacks->state = AlternateStackState::NotNeeded;
    auto registry = AlternateSignalStacks {};
    auto const stack = registry.prepare(stacks, recorded.memory, 65'536);
    REQUIRE(stack.has_value());
    CHECK(*stack == nullptr);
    CHECK(recorded.memory->calls().empty());
}

TEST_CASE("AlternateSignalStack.nestedPreparationsShareIt")
{
    // Tokens nest: a second preparation of the thread shares the stack the first installed, which stays
    // installed until the last of them goes, whichever order they go in.
    auto const memory = std::make_shared<SystemVirtualMemory>();
    auto const stacks = std::make_shared<FakeAlternateStack>();
    auto registry = AlternateSignalStacks {};
    auto first = registry.prepare(stacks, memory, 65'536);
    REQUIRE(first.has_value());
    REQUIRE(*first != nullptr);
    auto second = registry.prepare(stacks, memory, 65'536);
    REQUIRE(second.has_value());
    CHECK(*second == *first);
    CHECK(stacks->installs == 1);
    first->reset();
    CHECK(stacks->disables == 0);
    CHECK(stacks->state == AlternateStackState::Installed);
    second->reset();
    CHECK(stacks->disables == 1);
    // Once gone, the next preparation installs a new one.
    auto third = registry.prepare(stacks, memory, 65'536);
    REQUIRE(third.has_value());
    CHECK(*third != nullptr);
    CHECK(stacks->installs == 2);
}

TEST_CASE("AlternateSignalStack.anotherThreadsStackIsNotShared")
{
    // Isoline's stack of one thread is no other thread's, though both report the same fake area.
    auto const memory = std::make_shared<SystemVirtualMemory>();
    auto const stacks = std::make_shared<FakeAlternateStack>();
    auto registry = AlternateSignalStacks {};
    auto first = registry.prepare(stacks, memory, 65'536);
    REQUIRE(first.has_value());
    stacks->thread = 2;
    auto const other = registry.prepare(stacks, memory, 65'536);
    REQUIRE(other.has_value());
    CHECK(*other == nullptr);
    stacks->thread = 1;
}

TEST_CASE("AlternateSignalStack.anotherThreadReleasingItsLastTokenMeanwhile")
{
    // Thread 2 prepares while thread 1 drops its only token: the preparation holds no reference to thread
    // 1's stack across its look at the system's, so the stack goes on thread 1, never on thread 2 (whose
    // destruction there is a contract failure). What qemu's timing found once, made deterministic.
    auto const memory = std::make_shared<SystemVirtualMemory>();
    auto const stacks = std::make_shared<FakeAlternateStack>();
    auto registry = AlternateSignalStacks {};
    auto first = registry.prepare(stacks, memory, 65'536);
    REQUIRE(first.has_value());
    REQUIRE(*first != nullptr);
    auto released = false;
    stacks->thread = 2;
    stacks->onCurrent = [&] {
        if (released)
            return;
        released = true;
        // Thread 1, meanwhile: its token goes on its own thread.
        stacks->thread = 1;
        first->reset();
        stacks->thread = 2;
    };
    auto const second = registry.prepare(stacks, memory, 65'536);
    stacks->onCurrent = {};
    REQUIRE(second.has_value());
    CHECK(released);
    CHECK(stacks->disables == 1);
}

TEST_CASE("AlternateSignalStack.removesOnlyItsOwn")
{
    // Someone replaced the thread's stack after Isoline installed its own: destruction leaves theirs
    // installed, and releases Isoline's memory all the same.
    auto const recorded = RecordedMemory {};
    auto const stacks = std::make_shared<FakeAlternateStack>();
    {
        auto const stack = AlternateSignalStack::create(stacks, recorded.memory, 65'536);
        REQUIRE(stack.has_value());
        stacks->setting = foreignStack(65'536);
    }
    CHECK(stacks->disables == 0);
    CHECK(stacks->installs == 1);
    CHECK(callsOf(*recorded.memory, VirtualMemoryCall::Release) == 1);
}

TEST_CASE("AlternateSignalStack.leaksWhatTheSystemStillHasInstalled")
{
    // The system refuses to take Isoline's stack down (disabled, or the replaced one put back): its memory
    // stays mapped, since the kernel would still deliver a signal onto it.
    SECTION("disable refused")
    {
        auto const recorded = RecordedMemory {};
        auto const stacks = std::make_shared<FakeAlternateStack>();
        stacks->disableRefusal = 1;
        {
            auto const stack = AlternateSignalStack::create(stacks, recorded.memory, 65'536);
            REQUIRE(stack.has_value());
        }
        CHECK(stacks->disables == 1);
        CHECK(callsOf(*recorded.memory, VirtualMemoryCall::Release) == 0);
        stacks->disableRefusal.reset();
    }
    SECTION("restore refused")
    {
        auto const recorded = RecordedMemory {};
        auto const stacks = std::make_shared<FakeAlternateStack>();
        stacks->state = AlternateStackState::Installed;
        stacks->setting = foreignStack(4'096);
        {
            auto const stack = AlternateSignalStack::create(stacks, recorded.memory, 65'536);
            REQUIRE(stack.has_value());
            stacks->refusal = 1;
        }
        CHECK(stacks->installs == 2);
        CHECK(callsOf(*recorded.memory, VirtualMemoryCall::Release) == 0);
    }
}

TEST_CASE("AlternateSignalStack.refusalIsReported")
{
    // The system refuses the stack: InstallRefused, its memory released. Memory refused: MapRefused, with
    // nothing installed or left mapped.
    {
        auto const recorded = RecordedMemory {};
        auto const stacks = std::make_shared<FakeAlternateStack>();
        stacks->refusal = 12;
        auto const stack = AlternateSignalStack::create(stacks, recorded.memory, 65'536);
        REQUIRE_FALSE(stack.has_value());
        CHECK(stack.error() == AlternateSignalStackError::InstallRefused);
        CHECK(callsOf(*recorded.memory, VirtualMemoryCall::Release) == 1);
    }
    for (auto const refusedCall: { std::size_t { 1 }, std::size_t { 2 } })
    {
        INFO("refused call " << refusedCall);
        auto const recorded = RecordedMemory { CallRefusal { .call = refusedCall } };
        auto const stacks = std::make_shared<FakeAlternateStack>();
        auto const stack = AlternateSignalStack::create(stacks, recorded.memory, 65'536);
        REQUIRE_FALSE(stack.has_value());
        CHECK(stack.error() == AlternateSignalStackError::MapRefused);
        CHECK(stacks->installs == 0);
        CHECK(callsOf(*recorded.memory, VirtualMemoryCall::Release) == (refusedCall == 1 ? 0U : 1U));
    }
}

TEST_CASE("Contract.AlternateSignalStack.destroyedOnItsOwnThread", "[.contract]")
{
    // Another thread's sigaltstack is not this stack's: destroying it there would disable that thread's
    // stack, or leave this one installed over freed memory.
    isoline::runtime::testing::endAtContractViolation();
    auto const stacks = std::make_shared<FakeAlternateStack>();
    auto stack = AlternateSignalStack::create(stacks, std::make_shared<SystemVirtualMemory>(), 65'536);
    REQUIRE(stack.has_value());
    stacks->thread = 2;
    stack->reset();
    FAIL("SURVIVED");
}

TEST_CASE("Contract.AlternateSignalStack.pageSizeIsAPowerOfTwo", "[.contract]")
{
    // A page size of 0 would round every size to 0 and map no stack at all.
    isoline::runtime::testing::endAtContractViolation();
    class NoPages final: public isoline::platform::IVirtualMemory
    {
      public:
        [[nodiscard]] uint64_t pageSize() const noexcept override { return 0; }
        [[nodiscard]] uint64_t allocationGranularity() const noexcept override { return 0; }
        [[nodiscard]] uint64_t reservableBytes() const noexcept override { return 0; }
        [[nodiscard]] isoline::platform::DecommitKind decommitKind() const noexcept override
        {
            return isoline::platform::ThisPlatform.decommit;
        }
        [[nodiscard]] std::expected<isoline::platform::Region, isoline::platform::VirtualMemoryFailure>
        reserve(uint64_t /*bytes*/) noexcept override
        {
            return std::unexpected { isoline::platform::VirtualMemoryFailure {} };
        }
        [[nodiscard]] std::expected<void, isoline::platform::VirtualMemoryFailure> protect(
            isoline::platform::Region /*region*/,
            isoline::platform::Protection /*protection*/) noexcept override
        {
            return {};
        }
        [[nodiscard]] std::expected<void, isoline::platform::VirtualMemoryFailure> release(
            isoline::platform::Region /*region*/) noexcept override
        {
            return {};
        }
    };
    std::ignore = AlternateSignalStack::create(
        std::make_shared<FakeAlternateStack>(), std::make_shared<NoPages>(), 65'536);
    FAIL("SURVIVED");
}
