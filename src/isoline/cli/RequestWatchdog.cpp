// SPDX-License-Identifier: Apache-2.0
#include <isoline/cli/RequestWatchdog.hpp>

#include <algorithm>
#include <chrono>
#include <utility>
#include <vector>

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

void RequestWatchdog::watch()
{
    auto lock = std::unique_lock { _mutex };
    while (!_isStopping)
    {
        auto due = std::vector<std::shared_ptr<api::Interrupter>> {};
        auto const now = _clock->now();
        std::erase_if(_armed, [&due, now](auto& entry) {
            if (entry.second.deadline > now)
                return false;
            due.push_back(std::move(entry.second.interrupter));
            return true;
        });
        _fired += due.size();
        // interrupt() is wait-free, so it is called under the lock: a disarm that returned has seen it or
        // not.
        for (auto const& interrupter: due)
            interrupter->interrupt();
        _changed.wait_for(lock, WatchInterval);
    }
}

} // namespace isoline::cli
