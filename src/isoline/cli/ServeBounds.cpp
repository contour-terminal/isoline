// SPDX-License-Identifier: Apache-2.0
#include <isoline/cli/ServeBounds.hpp>

#include <algorithm>
#include <limits>

namespace isoline::cli
{

namespace
{
    /// A request's place in the queue, given up when this goes: its turn came, or it waits no longer.
    class QueuePlace
    {
      public:
        /// Takes the place at the end of @p queue under @p ticket.
        QueuePlace(std::deque<uint64_t>& queue, uint64_t ticket): _queue { &queue }, _ticket { ticket }
        {
            queue.push_back(ticket);
        }

        QueuePlace(QueuePlace const&) = delete;
        QueuePlace& operator=(QueuePlace const&) = delete;
        QueuePlace(QueuePlace&&) = delete;
        QueuePlace& operator=(QueuePlace&&) = delete;
        ~QueuePlace() { std::erase(*_queue, _ticket); }

        /// Whether it is the first.
        [[nodiscard]] bool isFirst() const noexcept { return _queue->front() == _ticket; }

      private:
        std::deque<uint64_t>* _queue;
        uint64_t _ticket;
    };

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

core::async::Task<std::optional<AdmissionSlot>> ServeAdmission::admit()
{
    if (_isClosed)
        co_return std::nullopt;
    if (_queue.empty() && hasRoom())
    {
        co_return AdmissionSlot { *this };
    }
    if (_queue.size() >= _bounds.maxQueued)
        co_return std::nullopt;
    auto const place = QueuePlace { _queue, ++_lastTicket };
    auto const deadline = _loop->clock().now() + _bounds.maxWait;
    while (_isClosed || !place.isFirst() || !hasRoom())
    {
        if (_isClosed || _loop->clock().now() >= deadline)
            co_return std::nullopt;
        co_await _loop->delay(QueuePoll);
    }
    co_return AdmissionSlot { *this };
}

void ServeAdmission::closeWithin(std::chrono::milliseconds delay) noexcept
{
    auto const end = _loop->clock().now() + delay;
    _closesAt = std::min(_closesAt.value_or(end), end);
}

AdmissionSlot::AdmissionSlot(ServeAdmission& admission) noexcept: _admission { &admission }
{
    ++_admission->_live;
}

AdmissionSlot::~AdmissionSlot()
{
    if (_admission != nullptr)
        --_admission->_live;
}

} // namespace isoline::cli
