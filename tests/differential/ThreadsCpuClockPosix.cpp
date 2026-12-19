// SPDX-License-Identifier: Apache-2.0
#include <chrono>
#include <ctime>
#include <memory>

#include <pthread.h>

#include "ThreadsCpuClock.hpp"

namespace isoline::differential
{

namespace
{
    /// A thread's CPU clock by its POSIX clock id, which reads while the thread lives.
    class PosixThreadCpu final: public IThreadCpu
    {
      public:
        explicit PosixThreadCpu(clockid_t clock) noexcept: _clock { clock } {}

        [[nodiscard]] core::SteadyDuration read() const noexcept override
        {
            auto cpu = timespec {};
            if (::clock_gettime(_clock, &cpu) != 0)
                return core::SteadyDuration {};
            return std::chrono::duration_cast<core::SteadyDuration>(
                std::chrono::seconds { cpu.tv_sec } + std::chrono::nanoseconds { cpu.tv_nsec });
        }

      private:
        clockid_t _clock;
    };
} // namespace

std::unique_ptr<IThreadCpu> currentThreadCpu()
{
    auto clock = clockid_t {};
    if (::pthread_getcpuclockid(::pthread_self(), &clock) != 0)
        return nullptr;
    return std::make_unique<PosixThreadCpu>(clock);
}

} // namespace isoline::differential
