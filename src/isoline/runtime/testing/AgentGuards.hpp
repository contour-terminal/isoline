// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <chrono>
#include <memory>
#include <thread>
#include <utility>
#include <vector>

#include <isoline/runtime/Interrupt.hpp>

// What keeps a test that runs agents on threads of their own from hanging when it fails: a bounded wait for a
// condition another agent brings about, and an interrupt of every agent before their futures are destroyed.

namespace isoline::runtime::testing
{

/// Interrupts the stores of agents that run on threads of their own when it leaves its scope. Declared after
/// the futures of those agents, it is destroyed before them: an agent that still spins or waits, because a
/// REQUIRE failed before what it waits for happened, ends at its next poll, so that the futures' destructors,
/// which join the agents' threads, return. An interrupt of a store whose call has returned changes nothing.
class InterruptOnExit
{
  public:
    /// @param interrupters The interrupters of the agents' stores.
    explicit InterruptOnExit(std::vector<std::shared_ptr<Interrupter>> interrupters) noexcept:
        _interrupters { std::move(interrupters) }
    {
    }

    InterruptOnExit(InterruptOnExit const&) = delete;
    InterruptOnExit(InterruptOnExit&&) = delete;
    InterruptOnExit& operator=(InterruptOnExit const&) = delete;
    InterruptOnExit& operator=(InterruptOnExit&&) = delete;

    ~InterruptOnExit()
    {
        for (auto const& interrupter: _interrupters)
            interrupter->interrupt();
    }

  private:
    std::vector<std::shared_ptr<Interrupter>> _interrupters; ///< Whom it interrupts.
};

/// Yields until @p holds() is true, or @p timeout has passed.
/// @param holds The condition, which another thread brings about.
/// @param timeout How long it waits at most.
/// @return Whether the condition holds.
template <typename Condition>
[[nodiscard]] bool yieldUntil(Condition const& holds, std::chrono::steady_clock::duration timeout)
{
    auto const deadline = std::chrono::steady_clock::now() + timeout;
    while (!holds())
    {
        if (std::chrono::steady_clock::now() >= deadline)
            return false;
        std::this_thread::yield();
    }
    return true;
}

} // namespace isoline::runtime::testing
