// SPDX-License-Identifier: Apache-2.0
#include <isoline/cli/ServeBounds.hpp>

#include <algorithm>
#include <limits>

namespace isoline::cli
{

namespace
{
    /// How often a queued request looks whether it is its turn.
    constexpr auto QueuePoll = std::chrono::milliseconds { 1 };

    /// The field @p limit sets, in @p component or @p engine.
    [[nodiscard]] uint64_t& fieldOf(ServeLimit limit,
                                    component::ComponentLimits& component,
                                    api::EngineConfig& engine,
                                    uint64_t& threads) noexcept
    {
        switch (limit)
        {
            case ServeLimit::MaxThreads: return threads;
            case ServeLimit::MaxFiberStackBytes: return component.maxFiberStackBytes;
            case ServeLimit::MaxMemoryBytes: return engine.store.maxMemoryBytes;
            case ServeLimit::MaxTableElements: break;
        }
        return engine.store.maxTableElements;
    }

    /// The stores @p bounds allow at once.
    [[nodiscard]] uint32_t slotsOf(AdmissionBounds const& bounds) noexcept
    {
        if (bounds.perStoreBytes == 0)
            return bounds.maxConcurrent;
        auto const fitting = bounds.memoryBudget / bounds.perStoreBytes;
        return static_cast<uint32_t>(std::min<uint64_t>(bounds.maxConcurrent, fitting));
    }
} // namespace

void applyServeLimits(component::ComponentLimits& component, api::EngineConfig& engine) noexcept
{
    auto threads = uint64_t { component.maxThreads };
    for (auto const& row: ServeLimitRows)
    {
        auto& field = fieldOf(row.limit, component, engine, threads);
        field = std::min(field, row.value);
    }
    component.maxThreads =
        static_cast<uint32_t>(std::min<uint64_t>(threads, std::numeric_limits<uint32_t>::max()));
}

uint64_t worstCaseStoreBytes(component::ComponentLimits const& component,
                             api::EngineConfig const& engine,
                             wasi::WasiLimits const& wasi) noexcept
{
    auto const perFiber = engine.nativeStackBytes + component.fiberHostReserveBytes;
    auto const fibers = std::min(component.maxFiberStackBytes, uint64_t { component.maxThreads } * perFiber);
    return engine.store.maxMemoryBytes + fibers + uint64_t { wasi.maxHttpHostBytes };
}

ServeAdmission::ServeAdmission(core::net::EventLoop& loop, AdmissionBounds bounds) noexcept:
    _loop { &loop }, _bounds { bounds }, _slots { slotsOf(bounds) }
{
}

core::async::Task<Admission> ServeAdmission::admit()
{
    if (_queue.empty() && _live < _slots)
    {
        ++_live;
        co_return Admission::Admitted;
    }
    if (_queue.size() >= _bounds.maxQueued)
        co_return Admission::Refused;
    auto const ticket = ++_lastTicket;
    _queue.push_back(ticket);
    auto const deadline = _loop->clock().now() + _bounds.maxWait;
    while (_queue.front() != ticket || _live >= _slots)
    {
        if (_loop->clock().now() >= deadline)
        {
            std::erase(_queue, ticket);
            co_return Admission::Refused;
        }
        co_await _loop->delay(QueuePoll);
    }
    _queue.pop_front();
    ++_live;
    co_return Admission::Admitted;
}

void ServeAdmission::release() noexcept
{
    if (_live > 0)
        --_live;
}

} // namespace isoline::cli
