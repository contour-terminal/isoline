// SPDX-License-Identifier: Apache-2.0
#include <isoline/wasi/clocks/HostClocks.hpp>

#include <algorithm>
#include <limits>

namespace isoline::wasi::clocks
{

namespace
{
    constexpr auto NanosecondsPerSecond = int64_t { 1'000'000'000 };
} // namespace

Mark markOf(core::platform::SteadyTimePoint time) noexcept
{
    auto const nanoseconds =
        std::chrono::duration_cast<std::chrono::nanoseconds>(time.time_since_epoch()).count();
    return nanoseconds < 0 ? Mark { 0 } : static_cast<Mark>(nanoseconds);
}

Instant instantOf(std::chrono::system_clock::time_point time) noexcept
{
    auto const nanoseconds =
        std::chrono::duration_cast<std::chrono::nanoseconds>(time.time_since_epoch()).count();
    auto seconds = nanoseconds / NanosecondsPerSecond;
    auto remainder = nanoseconds % NanosecondsPerSecond;
    if (remainder < 0)
    {
        seconds -= 1;
        remainder += NanosecondsPerSecond;
    }
    return Instant { .seconds = seconds, .nanoseconds = static_cast<uint32_t>(remainder) };
}

core::async::Task<void> waitUntil(core::net::EventLoop* loop, Mark mark)
{
    auto const maximum = static_cast<Mark>(std::numeric_limits<int64_t>::max());
    auto const deadline =
        core::platform::SteadyTimePoint { std::chrono::duration_cast<core::platform::SteadyDuration>(
            std::chrono::nanoseconds { static_cast<int64_t>(std::min(mark, maximum)) }) };
    co_await loop->sleepUntil(deadline);
}

HostMonotonicClock::HostMonotonicClock(WasiServices const& services) noexcept: _loop { &services.loop }
{
}

typed::HostResult<Mark> HostMonotonicClock::now(typed::HostCall& /*call*/) noexcept
{
    return markOf(_loop->clock().now());
}

typed::HostResult<Duration> HostMonotonicClock::getResolution(typed::HostCall& /*call*/) noexcept
{
    return clockResolutions().monotonic;
}

core::async::Task<typed::HostResult<void>> HostMonotonicClock::waitUntil(typed::HostCall /*call*/, Mark when)
{
    co_await clocks::waitUntil(_loop, when);
    co_return typed::HostResult<void> {};
}

core::async::Task<typed::HostResult<void>> HostMonotonicClock::waitFor(typed::HostCall /*call*/,
                                                                       Duration howLong)
{
    auto const start = markOf(_loop->clock().now());
    auto const when = howLong > std::numeric_limits<Mark>::max() - start ? std::numeric_limits<Mark>::max()
                                                                         : start + howLong;
    co_await clocks::waitUntil(_loop, when);
    co_return typed::HostResult<void> {};
}

HostSystemClock::HostSystemClock(WasiServices const& services) noexcept: _wallClock { &services.wallClock }
{
}

typed::HostResult<Instant> HostSystemClock::now(typed::HostCall& /*call*/) noexcept
{
    return instantOf(_wallClock->now());
}

typed::HostResult<Duration> HostSystemClock::getResolution(typed::HostCall& /*call*/) noexcept
{
    return clockResolutions().system;
}

} // namespace isoline::wasi::clocks
