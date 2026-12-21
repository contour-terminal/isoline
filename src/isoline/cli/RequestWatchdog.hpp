// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/platform/Clock.hpp>

#include <condition_variable>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <thread>

#include <isoline/api/Types.hpp>

// `serve`'s per-request deadline (P14b D9, Task 16): a thread of the tool's own that interrupts a store whose
// deadline passed. A guest spinning on the loop's thread cannot be stopped by anything that runs there, so
// the deadline cannot be a timer of the loop.
namespace isoline::cli
{

/// Interrupts each armed store at its deadline, from a std::thread of its own, stopped and joined on
/// destruction. Arming and disarming are thread-safe.
class RequestWatchdog
{
  public:
    /// Starts the thread.
    /// @param clock What deadlines are read against; thread-safe, outlives the watchdog.
    explicit RequestWatchdog(core::platform::IClock const& clock);

    /// Stops the thread and joins it: no store is interrupted after it returns.
    ~RequestWatchdog();

    RequestWatchdog(RequestWatchdog const&) = delete;
    RequestWatchdog& operator=(RequestWatchdog const&) = delete;
    RequestWatchdog(RequestWatchdog&&) = delete;
    RequestWatchdog& operator=(RequestWatchdog&&) = delete;

    /// Interrupts @p interrupter at @p deadline, unless disarmed first.
    /// @param deadline When, by the clock.
    /// @param interrupter The store's interrupter; held until it fires or is disarmed.
    /// @return The ticket that disarms it.
    [[nodiscard]] uint64_t arm(core::platform::SteadyTimePoint deadline,
                               std::shared_ptr<api::Interrupter> interrupter);

    /// Disarms @p ticket: its interrupter is not interrupted by it, and released. A ticket that fired or was
    /// disarmed is ignored.
    void disarm(uint64_t ticket) noexcept;

    /// The tickets armed and not yet fired or disarmed.
    [[nodiscard]] std::size_t armed() const;

    /// The interrupts it made.
    [[nodiscard]] std::size_t fired() const;

  private:
    /// The thread's body: waits, interrupts what is due, until stopped.
    void watch();

    /// One armed deadline.
    struct Armed
    {
        core::platform::SteadyTimePoint deadline;      ///< When.
        std::shared_ptr<api::Interrupter> interrupter; ///< What.
    };

    core::platform::IClock const* _clock;
    mutable std::mutex _mutex;
    std::condition_variable _changed;
    std::map<uint64_t, Armed> _armed;
    uint64_t _lastTicket = 0;
    std::size_t _fired = 0;
    bool _isStopping = false;
    std::thread _thread;
};

} // namespace isoline::cli
