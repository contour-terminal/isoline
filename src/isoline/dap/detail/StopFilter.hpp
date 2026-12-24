// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>

#include <isoline/dap/Protocol.hpp>
#include <isoline/debug/Debugger.hpp>

namespace isoline::dap::detail
{

/// Whether an exception is thrown for the first time.
enum class Thrown : uint8_t
{
    Anew,  ///< By a `throw`.
    Again, ///< By a `throw_ref`: a clean-up that passes it on.
};

/// Whether the program is run to be debugged.
enum class Debugging : uint8_t
{
    Off, ///< The launch said `noDebug`: no breakpoint, trap or throw stops it, but a pause does, and a step.
    On,
};

/// What of a stop is decided on the guest's thread, without the session's: the debugger is made with entry,
/// traps and throws on, as its options cannot change, and what nobody asked for goes on from here. The
/// session's thread changes it at any time. It runs on fibers.
class StopFilter
{
  public:
    /// The filters are as ExceptionFilterTable has them by default.
    /// @param entry Whether the first instruction of the program is a stop.
    /// @param debugging Whether anything but a pause is.
    explicit StopFilter(Stops entry, Debugging debugging = Debugging::On) noexcept:
        _debugging { debugging }, _entry { entry }
    {
        for (auto const& row: ExceptionFilterTable)
            set(row.filter, row.byDefault);
    }

    /// Turns a filter on or off.
    void set(ExceptionFilter filter, Stops stops) noexcept
    {
        _filters[static_cast<std::size_t>(filter)].store(stops, std::memory_order_relaxed);
    }

    /// The guest was shown stopped: an entry that comes later is no news. It would be that of another call,
    /// where the first one's instruction stopped for a breakpoint.
    void useUpEntry() noexcept { _entry.store(Stops::No, std::memory_order_relaxed); }

    /// Whether the guest goes on from a stop at once. An entry is a stop once.
    /// @param reason Why it stopped.
    /// @param thrown For StopReason::Throw, whether the exception is thrown anew.
    /// @return True if it does, by ResumeKind::Proceed; else the session decides.
    [[nodiscard]] bool passes(debug::StopReason reason, Thrown thrown = Thrown::Anew) noexcept
    {
        // A person asked for these, by `pause` and by a step from it.
        if (reason == debug::StopReason::Pause || reason == debug::StopReason::Step)
            return false;
        if (_debugging == Debugging::Off)
            return true;
        switch (reason)
        {
            case debug::StopReason::Entry:
                return _entry.exchange(Stops::No, std::memory_order_relaxed) == Stops::No;
            case debug::StopReason::Trap: return isOff(ExceptionFilter::Trap);
            case debug::StopReason::Throw: return thrown == Thrown::Again || isOff(ExceptionFilter::Throw);
            case debug::StopReason::Breakpoint:
            case debug::StopReason::Step:
            case debug::StopReason::Pause: break;
        }
        return false;
    }

  private:
    [[nodiscard]] bool isOff(ExceptionFilter filter) const noexcept
    {
        return _filters[static_cast<std::size_t>(filter)].load(std::memory_order_relaxed) == Stops::No;
    }

    Debugging _debugging;      ///< Whether anything but a pause stops.
    std::atomic<Stops> _entry; ///< Whether the next entry does.
    std::array<std::atomic<Stops>, ExceptionFilterTable.size()> _filters {}; ///< By ExceptionFilter.
};

} // namespace isoline::dap::detail
