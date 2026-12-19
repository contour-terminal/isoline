// SPDX-License-Identifier: Apache-2.0
#include <chrono>
#include <cstdint>
#include <memory>
#include <ratio>

#include <windows.h>

#include "ThreadsCpuClock.hpp"

namespace isoline::differential
{

namespace
{
    /// The ticks a FILETIME holds: 100 ns each.
    using FileTimeTicks = std::chrono::duration<int64_t, std::ratio<1, 10'000'000>>;

    /// @p time's ticks.
    [[nodiscard]] FileTimeTicks ticksOf(FILETIME const& time) noexcept
    {
        return FileTimeTicks { static_cast<int64_t>((static_cast<uint64_t>(time.dwHighDateTime) << 32U)
                                                    | time.dwLowDateTime) };
    }

    /// A thread's CPU clock by a handle of its own, which reads while the handle is open.
    class WindowsThreadCpu final: public IThreadCpu
    {
      public:
        explicit WindowsThreadCpu(HANDLE thread) noexcept: _thread { thread } {}
        WindowsThreadCpu(WindowsThreadCpu const&) = delete;
        WindowsThreadCpu(WindowsThreadCpu&&) = delete;
        WindowsThreadCpu& operator=(WindowsThreadCpu const&) = delete;
        WindowsThreadCpu& operator=(WindowsThreadCpu&&) = delete;
        ~WindowsThreadCpu() override { ::CloseHandle(_thread); }

        [[nodiscard]] core::SteadyDuration read() const noexcept override
        {
            auto creation = FILETIME {};
            auto exit = FILETIME {};
            auto kernel = FILETIME {};
            auto user = FILETIME {};
            if (::GetThreadTimes(_thread, &creation, &exit, &kernel, &user) == 0)
                return core::SteadyDuration {};
            return std::chrono::duration_cast<core::SteadyDuration>(ticksOf(kernel) + ticksOf(user));
        }

      private:
        HANDLE _thread;
    };
} // namespace

std::unique_ptr<IThreadCpu> currentThreadCpu()
{
    auto thread = HANDLE {};
    if (::DuplicateHandle(::GetCurrentProcess(),
                          ::GetCurrentThread(),
                          ::GetCurrentProcess(),
                          &thread,
                          THREAD_QUERY_LIMITED_INFORMATION,
                          FALSE,
                          0)
        == 0)
        return nullptr;
    return std::make_unique<WindowsThreadCpu>(thread);
}

} // namespace isoline::differential
