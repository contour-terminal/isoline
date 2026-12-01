// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

/// The CPU time a thread has run, for tests that bound one stretch of work by another on a machine whose load
/// they do not own: a wall clock also counts the time the thread waited for a CPU, which the scheduler of a
/// loaded machine decides, where the thread's CPU time counts only the work, user and kernel alike. The
/// platform's half is CMake-selected (ThreadCpuTimePosix.cpp, ThreadCpuTimeWindows.cpp). Tests only.
namespace isoline::runtime::testing
{

/// The CPU time the calling thread has run so far, user and kernel mode, in the platform's ticks:
/// nanoseconds on POSIX (CLOCK_THREAD_CPUTIME_ID), cycles on Windows (QueryThreadCycleTime, whose
/// GetThreadTimes counterpart moves in scheduler quanta of about 15.6 ms). Two readings compare with each
/// other only, taken on the same machine.
/// @return The ticks so far; 0 where the platform reports none.
[[nodiscard]] uint64_t threadCpuTicks() noexcept;

} // namespace isoline::runtime::testing
