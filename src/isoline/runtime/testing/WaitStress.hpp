// SPDX-License-Identifier: Apache-2.0
#pragma once

// The lost-wakeup stress run of a WaiterTable: agents wait on one address in rounds, each through an
// environment the test makes, while a notifier wakes them. Shared by the host-independent rows
// (WaiterTable_test.cpp) and the futex's own (linux/WaitingLinux_test.cpp). Tests only.

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <future>
#include <limits>
#include <ranges>
#include <span>
#include <thread>
#include <vector>

#include <isoline/runtime/AtomicAccess.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/WaiterTable.hpp>
#include <isoline/runtime/Waiting.hpp>

namespace isoline::runtime::testing
{

/// A fixed sequence of 64-bit words (splitmix64), the same on every run: what the notifier's pauses are drawn
/// from, so that a failing run is repeated as it was.
class PauseSequence
{
  public:
    explicit PauseSequence(uint64_t state) noexcept: _state { state } {}

    /// The next word below @p bound (non-zero).
    uint64_t below(uint64_t bound) noexcept
    {
        _state += 0x9E37'79B9'7F4A'7C15ULL;
        auto mix = _state;
        mix = (mix ^ (mix >> 30U)) * 0xBF58'476D'1CE4'E5B9ULL;
        mix = (mix ^ (mix >> 27U)) * 0x94D0'49BB'1331'11EBULL;
        return (mix ^ (mix >> 31U)) % bound;
    }

  private:
    uint64_t _state;
};

/// How long the notifier sleeps before a notify: before one notify in two, a pause drawn uniformly from
/// [shortest, longest], so that the agents both race the notifies and fall asleep in the pauses.
struct NotifierPause
{
    std::chrono::microseconds shortest {}; ///< The shortest pause.
    std::chrono::microseconds longest {};  ///< The longest pause; 0, the default, never pauses.
};

/// One stress run.
struct WaitStressPlan
{
    std::span<uint32_t const> counts;  ///< The notifies' counts, taken in turn.
    std::span<int64_t const> timeouts; ///< Each agent's timeout in nanoseconds, one per environment.
    uint32_t rounds = 0;               ///< The waits each agent makes.
    NotifierPause pause {};            ///< How the notifier paces itself.
    /// How long the agents may take; a clean-up after it, which ends any park a lost wakeup left, as long.
    std::chrono::nanoseconds deadline {};
};

/// What a stress run saw.
struct WaitStressOutcome
{
    uint64_t notified = 0;    ///< The notifies' results, summed: the records they woke.
    uint64_t woken = 0;       ///< The waits that returned Woken.
    bool isFinished = false;  ///< Every agent finished its rounds within the deadline, before any clean-up.
    bool isWellFormed = true; ///< Every wait returned Woken or TimedOut.
    uint32_t waitersLeft = 0; ///< The table's waiters after the run.
};

/// Runs @p plan: one agent per environment, each waiting plan.rounds times on one address with its timeout,
/// while this thread notifies with plan.counts in turn until every agent is done or the deadline passed.
/// A lost wakeup leaves an agent parked on a record its notify already dequeued, which no later notify
/// reaches: the clean-up then wakes every environment's interrupt wake (where it has one) as well as
/// notifying, and the park's re-check sees the record notified, so the run fails (isFinished) rather than
/// hangs. A sliced environment re-checks at its next slice by itself.
/// @param environments What each agent parks through.
/// @param plan The run.
/// @return What it saw: a run that lost no wakeup is finished, and woke as many waits as its notifies
///         counted.
[[nodiscard]] inline WaitStressOutcome runWaitStress(std::span<IWaitEnvironment* const> environments,
                                                     WaitStressPlan const& plan)
{
    constexpr auto Address = uint64_t { 64 };
    constexpr auto Held = uint32_t { 5 };
    alignas(8) auto bytes = std::array<std::byte, 4'096> {};
    atomicStore<uint32_t>(bytes.data() + Address, Held);
    auto table = WaiterTable { bytes.data() };

    auto running = std::atomic<std::size_t> { environments.size() };
    auto woken = std::atomic<uint64_t> { 0 };
    auto isWellFormed = std::atomic<bool> { true };
    auto agents = std::vector<std::future<void>> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, environments.size()))
        agents.push_back(std::async(std::launch::async, [&, index] {
            auto& environment = *environments[index];
            auto const interrupter = Interrupter {};
            auto const context = WaitContext { .waiter = environment.waiter(),
                                               .clock = environment.clock(),
                                               .interrupter = interrupter,
                                               .maxWaiters = 65'536 };
            for (auto const round: std::views::iota(uint32_t { 0 }, plan.rounds))
            {
                static_cast<void>(round);
                auto const result = table.wait(
                    Address, ExpectedValue { .value = Held, .widthBytes = 4 }, plan.timeouts[index], context);
                if (result == WaitOutcome::Woken)
                    woken.fetch_add(1, std::memory_order_relaxed);
                else if (result != WaitOutcome::TimedOut)
                    isWellFormed.store(false, std::memory_order_relaxed);
            }
            running.fetch_sub(1, std::memory_order_acq_rel);
        }));

    auto outcome = WaitStressOutcome {};
    auto random = PauseSequence { 20'261'208 };
    auto const shortest = static_cast<uint64_t>(plan.pause.shortest.count());
    auto const spread = static_cast<uint64_t>(plan.pause.longest.count()) - shortest + 1;
    auto turn = std::size_t { 0 };
    auto const isRunning = [&] {
        return running.load(std::memory_order_acquire) != 0;
    };
    auto const end = std::chrono::steady_clock::now() + plan.deadline;
    while (isRunning() && std::chrono::steady_clock::now() < end)
    {
        if (plan.pause.longest.count() != 0 && random.below(2) == 0)
            std::this_thread::sleep_for(
                std::chrono::microseconds { static_cast<int64_t>(shortest + random.below(spread)) });
        outcome.notified += table.notify(Address, plan.counts[turn % plan.counts.size()]);
        ++turn;
    }
    outcome.isFinished = !isRunning();

    auto const cleanupEnd = std::chrono::steady_clock::now() + plan.deadline;
    while (isRunning() && std::chrono::steady_clock::now() < cleanupEnd)
    {
        outcome.notified += table.notify(Address, std::numeric_limits<uint32_t>::max());
        for (auto* const environment: environments)
            if (auto const wake = environment->interruptWake(); wake != nullptr)
                wake->wake();
        std::this_thread::yield();
    }
    for (auto& agent: agents)
        agent.get();
    outcome.woken = woken.load(std::memory_order_relaxed);
    outcome.isWellFormed = isWellFormed.load(std::memory_order_relaxed);
    outcome.waitersLeft = table.waiters();
    return outcome;
}

} // namespace isoline::runtime::testing
