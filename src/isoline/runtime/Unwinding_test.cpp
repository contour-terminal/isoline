// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <format>
#include <initializer_list>
#include <ranges>
#include <string>
#include <vector>

#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/PollGate.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Unwinding.hpp>
#include <isoline/runtime/testing/PollCounter.hpp>

using isoline::runtime::HeapMemoryAllocator;
using isoline::runtime::InvocationScope;
using isoline::runtime::IPollObserver;
using isoline::runtime::Limit;
using isoline::runtime::PollGate;
using isoline::runtime::PollSite;
using isoline::runtime::Store;
using isoline::runtime::StoreLimits;
using isoline::runtime::StoreServices;
using isoline::runtime::Trap;
using isoline::runtime::TrapCode;
using isoline::runtime::UnwindItems;
using isoline::runtime::UnwindPollItems;
using isoline::runtime::testing::PollCounter;
using isoline::runtime::testing::PollTrigger;

namespace
{

/// A store with its own allocator, in an invocation, so that its step budget is fresh.
struct InvokedStore
{
    /// @param limits The store's limits.
    /// @param observer Who observes its polls; none when null.
    explicit InvokedStore(StoreLimits limits, IPollObserver* observer = nullptr):
        store { limits, StoreServices { .allocator = allocator, .pollObserver = observer } }
    {
    }

    HeapMemoryAllocator allocator;
    Store store;
    InvocationScope invocation { store };
};

/// The Unwind polls an unwinding of @p passes, item counts in order, takes, as the published rule counts
/// them: one at every UnwindPollItems-th item, counting from the first item of the throw.
[[nodiscard]] uint64_t pollsOf(std::vector<uint64_t> const& passes)
{
    auto total = uint64_t { 0 };
    for (auto const items: passes)
        total += items;
    return total / UnwindPollItems;
}

/// @p passes as text, for a failure's message.
[[nodiscard]] std::string textOf(std::vector<uint64_t> const& passes)
{
    auto text = std::string {};
    for (auto const items: passes)
        text += std::format("{} ", items);
    return text;
}

} // namespace

TEST_CASE("UnwindItems.pollsEveryUnwindPollItems")
{
    SECTION("one poll at every UnwindPollItems-th item, however the items are passed")
    {
        // Runs of items that cross a boundary inside a run, end exactly on one, stay just below one, and pass
        // several boundaries at once (a frame of many labels).
        auto const sequences = std::vector<std::vector<uint64_t>> {
            {},
            { 0 },
            { UnwindPollItems - 1 },
            { UnwindPollItems },
            { UnwindPollItems + 1 },
            { UnwindPollItems - 1, 1 },
            { UnwindPollItems - 1, 2 },
            { 1, UnwindPollItems - 1, 0, 1 },
            { 3 * UnwindPollItems },
            { (3 * UnwindPollItems) - 1, 1, UnwindPollItems },
            { 2'000, 2'000, 96, 1, 4'095, 4'097 },
        };
        for (auto const& passes: sequences)
        {
            INFO("passes " << textOf(passes));
            auto counter = PollCounter {};
            auto invoked = InvokedStore { StoreLimits { .maxSteps = 10 }, &counter };
            auto gate = PollGate { invoked.store };
            auto stepsLeft = gate.reload();
            auto items = UnwindItems { gate };
            auto passed = uint64_t { 0 };
            for (auto const run: passes)
            {
                REQUIRE(items.pass(run, stepsLeft).has_value());
                // Each run polls once for every boundary it crosses, at once.
                passed += run;
                CHECK(counter.count(PollSite::Unwind) == passed / UnwindPollItems);
            }
            CHECK(counter.count(PollSite::Unwind) == pollsOf(passes));
            // Unwind charges no step.
            CHECK(stepsLeft == 10);
            gate.commit(stepsLeft);
            CHECK(invoked.store.used(Limit::Steps) == 0);
        }
    }

    SECTION("item by item: the poll comes at the item that completes a run of UnwindPollItems")
    {
        auto counter = PollCounter {};
        auto invoked = InvokedStore { StoreLimits {}, &counter };
        auto gate = PollGate { invoked.store };
        auto stepsLeft = gate.reload();
        auto items = UnwindItems { gate };
        for (auto const item: std::views::iota(uint64_t { 1 }, (2 * UnwindPollItems) + 2))
        {
            REQUIRE(items.pass(1, stepsLeft).has_value());
            REQUIRE(counter.count(PollSite::Unwind) == item / UnwindPollItems);
        }
    }

    SECTION("each count starts at its own throw")
    {
        // Two unwindings of UnwindPollItems - 1 items each poll never: the count is per throw.
        auto counter = PollCounter {};
        auto invoked = InvokedStore { StoreLimits {}, &counter };
        auto gate = PollGate { invoked.store };
        auto stepsLeft = gate.reload();
        for ([[maybe_unused]] auto const unwinding: std::views::iota(0, 2))
        {
            auto items = UnwindItems { gate };
            REQUIRE(items.pass(UnwindPollItems - 1, stepsLeft).has_value());
        }
        CHECK(counter.count(PollSite::Unwind) == 0);
    }

    SECTION("an interrupt at a poll ends the unwinding there, with that poll's trap")
    {
        for (auto const ordinal: { uint64_t { 1 }, uint64_t { 2 }, uint64_t { 3 } })
        {
            INFO(std::format("the Unwind poll {}", ordinal));
            auto counter = PollCounter { PollTrigger { .site = PollSite::Unwind, .ordinal = ordinal } };
            auto invoked = InvokedStore { StoreLimits {}, &counter };
            counter.interruptAtTrigger(invoked.store.interrupter());
            auto gate = PollGate { invoked.store };
            auto stepsLeft = gate.reload();
            auto items = UnwindItems { gate };
            // Three boundaries in one run: the trap comes at the triggering poll, and no poll follows it.
            auto const passed = items.pass(3 * UnwindPollItems, stepsLeft);
            REQUIRE_FALSE(passed.has_value());
            CHECK(passed.error() == Trap { TrapCode::Interrupted });
            CHECK(counter.count(PollSite::Unwind) == ordinal);
        }
    }

    SECTION("unobserved: the gate's fast path polls the same, and an interrupt traps at the first poll")
    {
        auto invoked = InvokedStore { StoreLimits { .maxSteps = 0 } };
        auto gate = PollGate { invoked.store };
        auto stepsLeft = gate.reload();
        auto items = UnwindItems { gate };
        // No step left: an uncharged poll goes on all the same.
        REQUIRE(items.pass(2 * UnwindPollItems, stepsLeft).has_value());
        invoked.store.interrupter()->interrupt();
        // Below the next boundary nothing polls, so nothing sees the interrupt.
        REQUIRE(items.pass(UnwindPollItems - 1, stepsLeft).has_value());
        auto const passed = items.pass(1, stepsLeft);
        REQUIRE_FALSE(passed.has_value());
        CHECK(passed.error() == Trap { TrapCode::Interrupted });
    }
}
