// SPDX-License-Identifier: Apache-2.0
#pragma once
// A scheduler on real fibers and pooled system stacks behind a fake stack switcher: what the Scheduler,
// Threads and Waitables tests run their threads on.

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <expected>
#include <optional>
#include <utility>

#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/runtime/CallSides.hpp>
#include <isoline/component/runtime/Scheduler.hpp>
#include <isoline/component/runtime/Threads.hpp>
#include <isoline/component/runtime/testing/Concurrency.hpp>
#include <isoline/fiber/Fiber.hpp>
#include <isoline/fiber/FiberBackend.hpp>
#include <isoline/fiber/FiberBackendChoice.hpp>
#include <isoline/fiber/FiberStackAllocator.hpp>
#include <isoline/fiber/testing/SystemFiberStacks.hpp>
#include <isoline/runtime/ExecutionContext.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/Store.hpp>

namespace isoline::component::runtime::testing
{

/// A thread's outcome from a blocking call's.
/// @param blocked What the blocking call returned.
/// @return Nothing, or its trap as a CallError.
[[nodiscard]] inline std::expected<void, CallError> outcomeOf(
    std::expected<WaitOutcome, canonical::Trap> blocked)
{
    if (!blocked)
        return std::unexpected { CallError { std::move(blocked.error()) } };
    return {};
}

/// Runs a fiber with no context switch, counting how deep its resumes nest on the host's stack, and records
/// the context slots published; its fibers' contexts belong to a bare store of its own, which no resume
/// switches.
class FakeSwitcher final: public IStackSwitcher
{
  public:
    [[nodiscard]] isoline::runtime::ExecutionContext fiberContext(
        fiber::FiberStack const& stack, std::optional<uint32_t> nestingCap) const override
    {
        return isoline::runtime::ExecutionContext::ofFiberStack(_store, stack, nestingCap);
    }

    [[nodiscard]] fiber::FiberState resume([[maybe_unused]] isoline::runtime::ExecutionContext& context,
                                           fiber::Fiber& fiber,
                                           fiber::ResumeSignal signal) override
    {
        ++_depth;
        _maxDepth = std::max(_maxDepth, _depth);
        auto const state = fiber.resume(signal);
        --_depth;
        return state;
    }

    void publishContextSlots(uint64_t* slots) noexcept override { _contextSlots = slots; }

    /// @return The deepest the resumes nested.
    [[nodiscard]] int maxDepth() const noexcept { return _maxDepth; }
    /// @return The context slots published last; null for none.
    [[nodiscard]] uint64_t const* contextSlots() const noexcept { return _contextSlots; }

  private:
    isoline::runtime::HeapMemoryAllocator _allocator {};
    isoline::runtime::Store _store { isoline::runtime::StoreLimits {},
                                     isoline::runtime::StoreServices { .allocator = _allocator } };
    int _depth = 0;
    int _maxDepth = 0;
    uint64_t const* _contextSlots = nullptr;
};

/// A host whose completions a test scripts: what a drain runs, how many are outstanding, and what happens
/// while a loop waits, with no thread parked.
class FakeCompletions final: public IHostCompletions
{
  public:
    [[nodiscard]] std::expected<void, CallError> drain() override
    {
        for (auto const& work: std::exchange(posted, {}))
            if (auto ran = work(); !ran)
                return ran;
        return {};
    }

    [[nodiscard]] uint32_t outstanding() const noexcept override { return open; }

    [[nodiscard]] uint32_t outstandingOf(uint32_t instance) const noexcept override
    {
        return instance == 0 ? open - foreign : foreign;
    }

    [[nodiscard]] std::expected<void, CallError> wait(SuspendedWaits const& suspended) override
    {
        ++waits;
        lastSuspended = suspended;
        return onWait ? onWait() : std::expected<void, CallError> {};
    }

    [[nodiscard]] isoline::runtime::MonotonicTime now() const noexcept override { return clock; }

    void wake() noexcept override
    {
        wakes.fetch_add(1, std::memory_order_acq_rel);
        wakes.notify_all();
    }

    /// Blocks until wake() was called more than @p seen times in all: a loop's park on a real wake.
    /// @param seen The wakes seen so far.
    void awaitWake(uint32_t seen) const noexcept
    {
        for (auto now = wakes.load(std::memory_order_acquire); now <= seen;
             now = wakes.load(std::memory_order_acquire))
            wakes.wait(now, std::memory_order_acquire);
    }

    std::vector<std::function<std::expected<void, CallError>()>> posted {}; ///< What the next drain runs.
    uint32_t open = 0;                                                      ///< What is outstanding.
    uint32_t foreign = 0;              ///< Of those, instance 1's host calls; the rest are instance 0's.
    uint32_t waits = 0;                ///< How often a loop waited.
    SuspendedWaits lastSuspended {};   ///< What the last wait was told of the suspended waits.
    std::atomic<uint32_t> wakes { 0 }; ///< How often wake() was called, from any thread.
    std::function<std::expected<void, CallError>()> onWait {}; ///< What a wait does; null: nothing.
    isoline::runtime::MonotonicTime clock {};                  ///< What now() reads; a test advances it.
};

/// The usable stack of the test fibers.
inline constexpr auto TestStackBytes = uint64_t { 256 } * 1024;

/// What each test fiber stack charges.
inline constexpr auto TestReserveBytes = uint64_t { 4096 };

/// What a SchedulerHarness is made with.
struct SchedulerHarnessOptions
{
    uint32_t maxThreads = 16;                      ///< The thread cap.
    fiber::FiberPoolConfig pool {};                ///< The pool's sizes.
    uint64_t budgetBytes = uint64_t { 1 } << 30;   ///< What the stacks' budget allows.
    SchedulingOrder order = SchedulingOrder::Fifo; ///< The order ticks pick ready threads in.
    uint64_t seed = 0;                             ///< The seed of SchedulingOrder::SeededRandom.
    /// The host's completions its loops drain and wait for; null for the harness's own FakeCompletions.
    IHostCompletions* completions = nullptr;
    /// How its fibers switch; null for the host's backend.
    fiber::IFiberBackend* backend = nullptr;
    /// Where the stacks behind the budget come from; null for the system's.
    fiber::IFiberStackAllocator* stacks = nullptr;
};

/// A scheduler on real fibers and pooled system stacks, behind a fake switcher; it unwinds what is left at
/// its end.
class SchedulerHarness
{
  public:
    /// @param options Its caps, sizes and order.
    explicit SchedulerHarness(SchedulerHarnessOptions const& options = {}):
        _budgeted { options.stacks != nullptr ? *options.stacks : _system.allocator(),
                    options.budgetBytes,
                    TestReserveBytes },
        _pool { _budgeted, options.pool },
        _scheduler { SchedulerConfig { .maxThreads = options.maxThreads,
                                       .stackBytes = TestStackBytes,
                                       .stackBudgetBytes = options.budgetBytes,
                                       .nestingCap = {},
                                       .concurrency = concurrencyOf(options.order, options.seed) },
                     _switcher,
                     options.backend != nullptr ? *options.backend
                                                : fiber::backendOf(fiber::hostFiberBackend()),
                     _pool,
                     options.completions != nullptr ? *options.completions : _completions }
    {
    }

    SchedulerHarness(SchedulerHarness const&) = delete;
    SchedulerHarness(SchedulerHarness&&) = delete;
    SchedulerHarness& operator=(SchedulerHarness const&) = delete;
    SchedulerHarness& operator=(SchedulerHarness&&) = delete;
    ~SchedulerHarness() { _scheduler.unwindAll(); }

    /// A thread of a fresh task, which must be made.
    /// @param entry What it runs.
    /// @return It.
    [[nodiscard]] Thread& thread(ThreadEntry entry)
    {
        auto made = _scheduler.createThread(_tasks.begin(0, TaskExclusivity::Shared), std::move(entry));
        REQUIRE(made.has_value());
        return made->get();
    }

    /// @return The scheduler.
    [[nodiscard]] Scheduler& scheduler() noexcept { return _scheduler; }
    /// @return The tasks its threads belong to.
    [[nodiscard]] TaskTable& tasks() noexcept { return _tasks; }
    /// @return The host's completions: none outstanding until a test says so.
    [[nodiscard]] FakeCompletions& completions() noexcept { return _completions; }

    /// @return The switcher.
    [[nodiscard]] FakeSwitcher const& switcher() const noexcept { return _switcher; }
    /// @return The stacks' budget.
    [[nodiscard]] fiber::BudgetedFiberStackAllocator const& budget() const noexcept { return _budgeted; }
    /// @return The stack pool.
    [[nodiscard]] fiber::PooledFiberStackAllocator const& pool() const noexcept { return _pool; }

  private:
    fiber::testing::SystemFiberStacks _system {};
    fiber::BudgetedFiberStackAllocator _budgeted;
    fiber::PooledFiberStackAllocator _pool;
    FakeSwitcher _switcher {};
    TaskTable _tasks {};
    FakeCompletions _completions {};
    Scheduler _scheduler;
};

} // namespace isoline::component::runtime::testing
