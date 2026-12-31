// SPDX-License-Identifier: Apache-2.0
#include <isoline/cli/RequestWatchdog.hpp>

#include <algorithm>
#include <chrono>
#include <utility>

namespace isoline::cli
{

namespace
{
    /// How long the thread sleeps between two looks at the clock: the deadline's resolution. The clock is
    /// injected (a test's manual one), so the thread cannot sleep until a deadline of the system's clock.
    constexpr auto WatchInterval = std::chrono::milliseconds { 2 };
} // namespace

RequestWatchdog::RequestWatchdog(core::platform::IClock const& clock):
    _clock { &clock }, _thread { [this] { watch(); } }
{
}

RequestWatchdog::~RequestWatchdog()
{
    {
        auto const lock = std::scoped_lock { _mutex };
        _isStopping = true;
        _armed.clear();
    }
    _changed.notify_all();
    _thread.join();
}

uint64_t RequestWatchdog::arm(core::platform::SteadyTimePoint deadline,
                              std::shared_ptr<api::Interrupter> interrupter)
{
    auto const lock = std::scoped_lock { _mutex };
    auto const ticket = ++_lastTicket;
    _armed.emplace(ticket, Armed { .deadline = deadline, .interrupter = std::move(interrupter) });
    _changed.notify_all();
    return ticket;
}

void RequestWatchdog::disarm(uint64_t ticket) noexcept
{
    auto released = std::shared_ptr<api::Interrupter> {};
    auto const lock = std::scoped_lock { _mutex };
    if (auto const found = _armed.find(ticket); found != _armed.end())
    {
        released = std::move(found->second.interrupter);
        _armed.erase(found);
    }
}

void RequestWatchdog::turnStarted(uint64_t ticket) noexcept
{
    auto const lock = std::scoped_lock { _mutex };
    _turn = Turn { .ticket = ticket, .since = _clock->now() };
}

void RequestWatchdog::turnEnded(uint64_t ticket) noexcept
{
    auto const lock = std::scoped_lock { _mutex };
    if (!_turn || _turn->ticket != ticket)
        return;
    auto const stalled = _clock->now() - std::exchange(_turn, std::nullopt)->since;
    if (stalled < MinimumStall)
        return;
    for (auto& [armedTicket, armed]: _armed)
        if (armedTicket != ticket)
            armed.deadline += stalled;
}

std::size_t RequestWatchdog::armed() const
{
    auto const lock = std::scoped_lock { _mutex };
    return _armed.size();
}

std::size_t RequestWatchdog::fired() const
{
    auto const lock = std::scoped_lock { _mutex };
    return _fired;
}

std::size_t RequestWatchdog::ended() const
{
    auto const lock = std::scoped_lock { _mutex };
    return _ended;
}

void RequestWatchdog::endAt(core::platform::SteadyTimePoint end) noexcept
{
    auto const lock = std::scoped_lock { _mutex };
    _end = std::min(_end.value_or(end), end);
}

void RequestWatchdog::endNow() noexcept
{
    auto const lock = std::scoped_lock { _mutex };
    _isEnded = true;
    interruptDue();
}

void RequestWatchdog::interruptDue() noexcept
{
    auto const now = _clock->now();
    // While a turn holds the loop, the other stores' clocks stand at its start.
    auto const othersNow = _turn ? std::min(now, _turn->since) : now;
    auto const holder = _turn ? std::optional { _turn->ticket } : std::nullopt;
    // Past the end only a turn that keeps the loop from ending its store is cut off: a store that waits, and
    // looks again in a short turn, would else end before or after the loop closed its connection, by chance.
    auto const isHolderPastEnd = _end && _turn && now >= std::max(*_end, _turn->since + MinimumStall);
    // interrupt() is wait-free, so it is called under the lock: a disarm that returned has seen it or not.
    std::erase_if(_armed, [&](auto const& entry) {
        auto const isHolder = entry.first == holder;
        auto const isDue = entry.second.deadline <= (isHolder ? now : othersNow);
        if (!isDue && !_isEnded && !(isHolder && isHolderPastEnd))
            return false;
        // One that was interrupted before is not counted again: a store at its response's end is armed anew.
        auto& interrupter = *entry.second.interrupter;
        if (interrupter.state() == api::InterruptState::Interrupted)
            return true;
        interrupter.interrupt();
        ++_fired;
        if (!isDue)
            ++_ended;
        return true;
    });
}

void RequestWatchdog::watch()
{
    auto lock = std::unique_lock { _mutex };
    while (!_isStopping)
    {
        interruptDue();
        _changed.wait_for(lock, WatchInterval);
    }
}

} // namespace isoline::cli
