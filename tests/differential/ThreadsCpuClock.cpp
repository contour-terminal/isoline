// SPDX-License-Identifier: Apache-2.0
#include "ThreadsCpuClock.hpp"

#include <algorithm>
#include <mutex>
#include <utility>

namespace isoline::differential
{

ThreadsCpuClock::Enlistment::Enlistment(ThreadsCpuClock& clock, IThreadCpu const* thread) noexcept:
    _clock { &clock }, _thread { thread }
{
}

ThreadsCpuClock::Enlistment::~Enlistment()
{
    _clock->withdraw(_thread);
}

ThreadsCpuClock::Enlistment ThreadsCpuClock::enlist()
{
    auto cpu = currentThreadCpu();
    auto const* const thread = cpu.get();
    if (cpu)
    {
        auto const start = cpu->read();
        auto const lock = std::scoped_lock { _mutex };
        _enlisted.push_back(Enlisted { .cpu = std::move(cpu), .start = start });
    }
    return Enlistment { *this, thread };
}

core::SteadyTimePoint ThreadsCpuClock::now() const noexcept
{
    auto const lock = std::scoped_lock { _mutex };
    auto total = _withdrawn;
    for (auto const& enlisted: _enlisted)
        total += enlisted.cpu->read() - enlisted.start;
    return core::SteadyTimePoint { total };
}

void ThreadsCpuClock::withdraw(IThreadCpu const* thread) noexcept
{
    if (thread == nullptr)
        return;
    auto const lock = std::scoped_lock { _mutex };
    auto const enlisted =
        std::ranges::find(_enlisted, thread, [](Enlisted const& entry) { return entry.cpu.get(); });
    if (enlisted == _enlisted.end())
        return;
    _withdrawn += enlisted->cpu->read() - enlisted->start;
    _enlisted.erase(enlisted);
}

} // namespace isoline::differential
