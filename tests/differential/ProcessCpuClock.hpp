// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Clock.hpp>

// The CPU time the process has run, as a core::IClock: what a threads run's budget (ThreadsGuard) is measured
// on. A wall clock also counts the time the process waited for a CPU, which the scheduler of a loaded machine
// decides; the process's CPU time counts only the work its threads did, user and kernel mode alike, so a run
// that a starved machine stretches on the wall clock spends no more of it. The platform's half is
// CMake-selected (ProcessCpuClockPosix.cpp, ProcessCpuClockWindows.cpp).
namespace isoline::differential
{

/// The process's CPU time, all its threads together, as a monotonic clock: its epoch is the process's start.
class ProcessCpuClock final: public core::IClock
{
  public:
    /// The CPU time the process has run so far.
    /// @return It, as a time point since the clock's epoch; the epoch itself where the platform reports none.
    [[nodiscard]] core::SteadyTimePoint now() const noexcept override;
};

} // namespace isoline::differential
