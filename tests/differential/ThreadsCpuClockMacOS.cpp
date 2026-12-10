// SPDX-License-Identifier: Apache-2.0
// A thread's CPU clock on macOS: its Mach thread port, which thread_info() reads from any thread of the task.
// macOS has no pthread_getcpuclockid(), and its CLOCK_THREAD_CPUTIME_ID reads the calling thread alone.

#include <chrono>
#include <memory>

#include <pthread.h>

#include "ThreadsCpuClock.hpp"
#include <mach/mach.h>

namespace isoline::differential
{

namespace
{
    /// @p time, a Mach time value of seconds and microseconds, as a duration.
    [[nodiscard]] core::SteadyDuration durationOf(time_value_t const& time) noexcept
    {
        return std::chrono::duration_cast<core::SteadyDuration>(
            std::chrono::seconds { time.seconds } + std::chrono::microseconds { time.microseconds });
    }

    /// A thread's CPU clock by its Mach thread port: the user and system time THREAD_BASIC_INFO reports. The
    /// port is the thread's own, which libpthread holds while the thread lives, so it reads while the thread
    /// lives and takes no reference of its own.
    class MachThreadCpu final: public IThreadCpu
    {
      public:
        explicit MachThreadCpu(thread_inspect_t thread) noexcept: _thread { thread } {}

        [[nodiscard]] core::SteadyDuration read() const noexcept override
        {
            auto info = thread_basic_info_data_t {};
            auto count = mach_msg_type_number_t { THREAD_BASIC_INFO_COUNT };
            if (::thread_info(_thread, THREAD_BASIC_INFO, reinterpret_cast<thread_info_t>(&info), &count)
                != KERN_SUCCESS)
                return core::SteadyDuration {};
            return durationOf(info.user_time) + durationOf(info.system_time);
        }

      private:
        thread_inspect_t _thread;
    };
} // namespace

std::unique_ptr<IThreadCpu> currentThreadCpu()
{
    auto const thread = ::pthread_mach_thread_np(::pthread_self());
    if (thread == MACH_PORT_NULL)
        return nullptr;
    return std::make_unique<MachThreadCpu>(thread);
}

} // namespace isoline::differential
