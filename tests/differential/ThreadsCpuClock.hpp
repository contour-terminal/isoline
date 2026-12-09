// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Clock.hpp>

#include <memory>
#include <mutex>
#include <vector>

// The CPU time of the threads a threads run starts for its agents, as a core::IClock: what the run's budget
// (ThreadsGuard) is measured on. A wall clock also counts the time the agents waited for a CPU, which the
// scheduler of a loaded machine decides; the process's CPU time also counts every other thread of the process
// (libFuzzer's, the sanitizer's, whatever runs beside the agents). The agents' own CPU time counts only their
// work, user and kernel mode alike. The platform's half is CMake-selected (ThreadsCpuClockPosix.cpp,
// ThreadsCpuClockMacOS.cpp, ThreadsCpuClockWindows.cpp).
namespace isoline::differential
{

/// One thread's CPU clock, readable from any thread while the thread lives: the platform's half.
class IThreadCpu
{
  public:
    IThreadCpu() = default;
    IThreadCpu(IThreadCpu const&) = delete;
    IThreadCpu(IThreadCpu&&) = delete;
    IThreadCpu& operator=(IThreadCpu const&) = delete;
    IThreadCpu& operator=(IThreadCpu&&) = delete;
    virtual ~IThreadCpu() = default;

    /// The CPU time the thread has run so far.
    /// @return It; zero where the platform reports none.
    [[nodiscard]] virtual core::SteadyDuration read() const noexcept = 0;
};

/// The calling thread's CPU clock.
/// @return It; null where the platform has none.
[[nodiscard]] std::unique_ptr<IThreadCpu> currentThreadCpu();

/// The CPU time its enlisted threads have run since each enlisted, together, as a monotonic clock whose epoch
/// is its construction. A thread counts from its enlist() until its Enlistment ends, and what it ran keeps
/// counting after that.
class ThreadsCpuClock final: public core::IClock
{
  public:
    /// A thread's enlistment, ended on the same thread, while it still lives.
    class Enlistment
    {
      public:
        Enlistment(Enlistment const&) = delete;
        Enlistment(Enlistment&&) = delete;
        Enlistment& operator=(Enlistment const&) = delete;
        Enlistment& operator=(Enlistment&&) = delete;
        ~Enlistment();

      private:
        friend class ThreadsCpuClock;
        Enlistment(ThreadsCpuClock& clock, IThreadCpu const* thread) noexcept;

        ThreadsCpuClock* _clock;
        IThreadCpu const* _thread;
    };

    ThreadsCpuClock() = default;

    /// Enlists the calling thread until the returned enlistment ends, which it must on this thread.
    /// @return The enlistment.
    [[nodiscard]] Enlistment enlist();

    /// The CPU time the enlisted threads have run since each enlisted.
    /// @return It, as a time point since the clock's epoch.
    [[nodiscard]] core::SteadyTimePoint now() const noexcept override;

  private:
    /// One enlisted thread: its clock, and its reading when it enlisted.
    struct Enlisted
    {
        std::unique_ptr<IThreadCpu> cpu;
        core::SteadyDuration start {};
    };

    /// Ends @p thread's enlistment, adding what it ran to _withdrawn.
    void withdraw(IThreadCpu const* thread) noexcept;

    mutable std::mutex _mutex;
    std::vector<Enlisted> _enlisted;    ///< The threads enlisted now.
    core::SteadyDuration _withdrawn {}; ///< What the threads whose enlistment ended ran while enlisted.
};

} // namespace isoline::differential
