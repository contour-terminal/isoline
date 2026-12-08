// SPDX-License-Identifier: Apache-2.0
#pragma once

// Linux's futex park-wake row (ParkWake::Futex), declared for its tests, which drive it through the windows
// of park() (runtime/linux/WaitingLinux_test.cpp). Defined in WaitingLinux.cpp, so only Linux links it;
// installed with runtime/'s other headers, as no embedder's API.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <optional>

#include <isoline/runtime/Waiting.hpp>

namespace isoline::runtime
{

/// A waiter parking with FUTEX_WAIT on a word it owns; a wake bumps the word and calls FUTEX_WAKE, so a wake
/// after the arm() changes the word and the wait returns at once. The wake skips FUTEX_WAKE where no thread
/// sleeps: a block counts itself before FUTEX_WAIT, and a signal bumps the word before it reads the count,
/// both sequentially consistent, so a signal that reads no sleeper bumped the word before the block counted
/// itself, and FUTEX_WAIT, comparing the word after that, returns at once.
class FutexParkWake: public ParkWakeWaiter
{
  public:
    /// A waiter measuring deadlines on @p clock and spinning as @p spin says (ParkWakeWaiter).
    FutexParkWake(IMonotonicClock const& clock, ParkSpin spin) noexcept;

  protected:
    [[nodiscard]] uint32_t arm() noexcept override;
    void block(uint32_t ticket, std::optional<std::chrono::nanoseconds> timeout) noexcept override;
    void signal() noexcept override;

  private:
    std::atomic<uint32_t> _word { 0 }; ///< What FUTEX_WAIT compares a ticket against; bumped by each signal.
    /// The threads in FUTEX_WAIT or about to enter it: a signal that reads 0 makes no FUTEX_WAKE.
    std::atomic<uint32_t> _sleepers { 0 };

    static_assert(std::atomic<uint32_t>::is_always_lock_free
                      && sizeof(std::atomic<uint32_t>) == sizeof(uint32_t),
                  "the futex word is a plain 32-bit integer the kernel reads");
};

} // namespace isoline::runtime
