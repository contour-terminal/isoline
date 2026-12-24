// SPDX-License-Identifier: Apache-2.0
#pragma once
// wasi:clocks (P14a Task 12): monotonic-clock on the event loop's clock, system-clock on the injected wall
// clock. wasi:clocks/timezone is @unstable at the pin and not defined (D2).

#include <core/async/Task.hpp>
#include <core/net/EventLoop.hpp>
#include <core/platform/Clock.hpp>

#include <chrono>
#include <cstdint>

#include <isoline/wasi/WasiServices.hpp>
#include <isoline/wasi/generated/clocks/monotonicClock.hpp>
#include <isoline/wasi/generated/clocks/systemClock.hpp>

namespace isoline::wasi::clocks
{

using generated::clocks::monotonicClock::Mark;
using generated::clocks::systemClock::Instant;
using generated::clocks::types::Duration;

/// The resolutions of this operating system's clocks: a row of ClockResolutionRows<OS>.cpp, which CMake
/// selects.
struct ClockResolutions
{
    Duration monotonic = 1; ///< wasi:clocks/monotonic-clock#get-resolution, in nanoseconds.
    Duration system = 1;    ///< wasi:clocks/system-clock#get-resolution, in nanoseconds.
};

/// This operating system's row.
[[nodiscard]] ClockResolutions clockResolutions() noexcept;

/// @p time as nanoseconds since the clock's epoch, saturated at 0.
[[nodiscard]] Mark markOf(core::platform::SteadyTimePoint time) noexcept;

/// @p time as WASI's instant: whole seconds and nanoseconds below 10^9, a time before the epoch as negative
/// seconds with positive nanoseconds.
[[nodiscard]] Instant instantOf(std::chrono::system_clock::time_point time) noexcept;

/// Waits on @p loop until its clock reads @p mark: at once for a mark passed, after one turn for the present.
/// Throws core::async::OperationCancelled when the awaiting task is stopped first (a cancelled call).
/// @param loop The loop (not null); outlives the task.
/// @param mark The mark.
[[nodiscard]] core::async::Task<void> waitUntil(core::net::EventLoop* loop, Mark mark);

/// wasi:clocks/monotonic-clock.
class HostMonotonicClock final: public generated::clocks::monotonicClock::IHost
{
  public:
    /// The clock of @p services' loop, which outlives the host.
    explicit HostMonotonicClock(WasiServices const& services) noexcept;

    [[nodiscard]] typed::HostResult<Mark> now(typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<Duration> getResolution(typed::HostCall& call) noexcept override;
    [[nodiscard]] core::async::Task<typed::HostResult<void>> waitUntil(typed::HostCall call,
                                                                       Mark when) override;
    [[nodiscard]] core::async::Task<typed::HostResult<void>> waitFor(typed::HostCall call,
                                                                     Duration howLong) override;

  private:
    core::net::EventLoop* _loop;
};

/// wasi:clocks/system-clock.
class HostSystemClock final: public generated::clocks::systemClock::IHost
{
  public:
    /// The wall clock of @p services, which outlives the host.
    explicit HostSystemClock(WasiServices const& services) noexcept;

    [[nodiscard]] typed::HostResult<Instant> now(typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<Duration> getResolution(typed::HostCall& call) noexcept override;

  private:
    core::platform::IWallClock const* _wallClock;
};

} // namespace isoline::wasi::clocks
