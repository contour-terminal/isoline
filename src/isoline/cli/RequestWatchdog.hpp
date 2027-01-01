// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/platform/Clock.hpp>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

#include <isoline/api/Types.hpp>

// `serve`'s per-request deadline (P14b D9, Task 16): a thread of the tool's own that interrupts a store whose
// deadline passed. A guest spinning on the loop's thread cannot be stopped by anything that runs there, so
// the deadline cannot be a timer of the loop.
namespace isoline::cli
{

/// Interrupts each armed store at its deadline, from a std::thread of its own, stopped and joined on
/// destruction. Arming and disarming are thread-safe.
///
/// A deadline counts the time its store could run. While one store's turn holds the loop's thread (a guest
/// spinning in it), no other store runs: their deadlines stop, and a turn of at least MinimumStall moves them
/// on by its length once it ended. Without that, a request whose store was made just before a spinner took
/// the loop would reach its deadline while it waited for the spinner's, and be cut off for the spinner's
/// fault.
class RequestWatchdog
{
  public:
    /// The shortest turn that moves the other stores' deadlines: a shorter one is a store's ordinary share of
    /// the loop, which the deadlines include.
    static constexpr auto MinimumStall = std::chrono::milliseconds { 10 };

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

    /// Lets no store hold the loop's thread past @p end: one whose turn runs then, or later, and has taken at
    /// least MinimumStall, is interrupted, whatever its deadline. Nothing on the loop could end it. A store
    /// that waits, or whose turn is shorter, is left to endNow(). An earlier end stands. Any thread.
    /// @param end When, by the clock.
    void endAt(core::platform::SteadyTimePoint end) noexcept;

    /// Ends every store: those armed are interrupted before it returns, one armed later at once. Any thread.
    void endNow() noexcept;

    /// A turn of @p ticket's store begins: it holds the loop's thread until turnEnded(), and every other
    /// store's deadline stops meanwhile. Turns do not overlap (the stores share one thread); a later one
    /// replaces an earlier one that did not end.
    /// @param ticket The holder's ticket, as arm() returned it.
    void turnStarted(uint64_t ticket) noexcept;

    /// The turn of @p ticket's store ended: when it took at least MinimumStall, every other armed deadline
    /// moves on by its length. A ticket whose turn is not the one in progress is ignored.
    /// @param ticket As turnStarted() was given.
    void turnEnded(uint64_t ticket) noexcept;

    /// The tickets armed and not yet fired or disarmed.
    [[nodiscard]] std::size_t armed() const;

    /// The interrupts it made.
    [[nodiscard]] std::size_t fired() const;

    /// Those of them endAt() or endNow() made, their stores' own deadlines not reached.
    [[nodiscard]] std::size_t ended() const;

  private:
    /// The thread's body: waits, interrupts what is due, until stopped.
    void watch();

    /// Interrupts what is due. Precondition: the caller holds the mutex.
    void interruptDue() noexcept;

    /// One armed deadline.
    struct Armed
    {
        core::platform::SteadyTimePoint deadline;      ///< When.
        std::shared_ptr<api::Interrupter> interrupter; ///< What.
    };

    /// The turn in progress: whose, and since when.
    struct Turn
    {
        uint64_t ticket;                       ///< The holder's.
        core::platform::SteadyTimePoint since; ///< When it began.
    };

    core::platform::IClock const* _clock;
    mutable std::mutex _mutex;
    std::condition_variable _changed;
    std::map<uint64_t, Armed> _armed;
    std::optional<Turn> _turn;
    uint64_t _lastTicket = 0;
    std::optional<core::platform::SteadyTimePoint> _end; ///< endAt()'s.
    bool _isEnded = false;                               ///< Whether endNow() was called.
    std::size_t _fired = 0;
    std::size_t _ended = 0;
    bool _isStopping = false;
    std::thread _thread;
};

} // namespace isoline::cli
