// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Clock.hpp>

#include <chrono>
#include <condition_variable>
#include <mutex>

#include <isoline/dap/WaitClock.hpp>

namespace isoline::dap::testing
{

/// A clock a test moves. A thread that waits on it looks at it every millisecond of real time, so that a test
/// need not know what the thread waits on.
class ManualWaitClock final: public IWaitClock
{
  public:
    /// Moves the time on.
    void advance(core::SteadyDuration by) { _clock.advance(by); }

    [[nodiscard]] core::SteadyTimePoint now() const noexcept override { return _clock.now(); }

    void waitUntil(std::unique_lock<std::mutex>& lock,
                   std::condition_variable& changed,
                   core::SteadyTimePoint deadline) override
    {
        if (_clock.now() < deadline)
            static_cast<void>(changed.wait_for(lock, std::chrono::milliseconds { 1 }));
    }

  private:
    core::ManualClock _clock {};
};

} // namespace isoline::dap::testing
