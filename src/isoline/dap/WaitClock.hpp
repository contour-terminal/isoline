// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Clock.hpp>

#include <condition_variable>
#include <mutex>

namespace isoline::dap
{

/// A monotonic clock that a thread can wait on: the server's only source of time.
class IWaitClock: public core::IClock
{
  public:
    /// Waits until @p changed is notified or it is @p deadline, whichever is first, or for no reason at all,
    /// as a condition variable does: the caller looks at both again. Any thread may call it.
    /// @param lock The lock that guards what @p changed tells of, held.
    /// @param changed What is notified.
    /// @param deadline When to stop waiting, by now().
    virtual void waitUntil(std::unique_lock<std::mutex>& lock,
                           std::condition_variable& changed,
                           core::SteadyTimePoint deadline) = 0;
};

/// The system's monotonic clock.
class SteadyWaitClock final: public IWaitClock
{
  public:
    [[nodiscard]] core::SteadyTimePoint now() const noexcept override
    {
        return std::chrono::steady_clock::now();
    }

    void waitUntil(std::unique_lock<std::mutex>& lock,
                   std::condition_variable& changed,
                   core::SteadyTimePoint deadline) override
    {
        static_cast<void>(changed.wait_until(lock, deadline));
    }
};

} // namespace isoline::dap
