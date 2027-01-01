// SPDX-License-Identifier: Apache-2.0
#include <isoline/cli/ServeBounds.hpp>

#include <algorithm>
#include <variant>

#include <isoline/component/canonical/Layout.hpp>
#include <isoline/component/runtime/ComponentStore.hpp>
#include <isoline/component/runtime/HandleTable.hpp>
#include <isoline/component/runtime/Waitables.hpp>
#include <isoline/interpreter/Interpreter.hpp>
#include <isoline/reference/ReferenceInterpreter.hpp>
#include <isoline/runtime/RefSlot.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/wasi/StandardStreams.hpp>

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

    /// The fibers a store may have at once: maxThreads, or fewer where their stacks' budget, which each is
    /// charged its host reserve against, holds fewer.
    [[nodiscard]] uint64_t fibersOf(component::ComponentLimits const& component) noexcept
    {
        return std::min(uint64_t { component.maxThreads },
                        component.maxFiberStackBytes
                            / std::max(component.fiberHostReserveBytes, uint64_t { 1 }));
    }

    /// The most heap the frames of a store's guest code take on @p engine: none where they are on the native
    /// stack.
    [[nodiscard]] uint64_t frameHeapBytesOf(component::ComponentLimits const& component,
                                            api::EngineConfig const& engine) noexcept
    {
        auto const& store = engine.store;
        // Every fiber's nesting, and that of the loop's thread, whose stack no fiber's fitting narrows.
        auto const invocations =
            (fibersOf(component) * component::runtime::fiberNestingOf(engine, component).nesting)
            + std::min(component.maxNestedCalls, store.maxNestedInvocations);
        switch (engine.engine)
        {
            case api::ExecutionEngine::Compiled: break;
            case api::ExecutionEngine::Interpreter:
                // The component model calls core functions of at most MaxFlatResults results.
                return interpreter::heapBytesBound(
                    { .maxStackValues = store.maxStackValues,
                      .maxCallDepth = store.maxCallDepth,
                      .invocations = invocations,
                      .resultsPerInvocation = component::canonical::MaxFlatResults });
            case api::ExecutionEngine::Reference:
                return reference::heapBytesBound({ .maxStackValues = store.maxStackValues,
                                                   .maxCallDepth = store.maxCallDepth,
                                                   .invocations = invocations });
        }
        return 0;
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

void applyServeLimits(component::ComponentLimits& component,
                      runtime::StoreLimits& store,
                      wasi::WasiLimits& wasi) noexcept
{
    for (auto const& row: ServeLimitRows)
        row.lower(component, store, wasi, row.value);
}

GuestUse guestUseOf(std::span<api::Module const> modules) noexcept
{
    auto const allocates = [](api::Module const& module) {
        return std::ranges::any_of(module.types(), [](api::SubType const& type) {
            return !std::holds_alternative<api::FuncType>(type.composite);
        });
    };
    auto const throws = [](api::Module const& module) {
        return module.tagCount() != 0;
    };
    return GuestUse {
        .gcHeap = std::ranges::any_of(modules, allocates) ? GcHeapUse::Allocates : GcHeapUse::None,
        .exceptions = std::ranges::any_of(modules, throws) ? ExceptionUse::Throws : ExceptionUse::None,
    };
}

uint64_t worstCaseStoreBytes(component::ComponentLimits const& component,
                             api::EngineConfig const& engine,
                             wasi::WasiLimits const& wasi,
                             GuestUse use) noexcept
{
    auto const& store = engine.store;
    auto const stacks = fibersOf(component) * component::runtime::fiberStackBytesOf(engine, component);
    auto const tables = store.maxTableElements * sizeof(runtime::RefSlot);
    auto const handles =
        component::runtime::handleTableBytesBound(component.maxHandles, component.maxComponentInstances)
        + (component.maxHandles * component::runtime::UnchargedWaitableBytes);
    auto const gcHeap = use.gcHeap == GcHeapUse::Allocates ? store.maxGcHeapBytes : 0;
    auto const exceptions =
        use.exceptions == ExceptionUse::Throws ? runtime::Store::exceptionBytesBound(store) : 0;
    return store.maxMemoryBytes + tables + stacks + frameHeapBytesOf(component, engine)
           + component.maxLiveValueBytes + handles + gcHeap + exceptions + use.instanceBytes
           + component::runtime::ComponentStore::listSlackBytesBound() + uint64_t { wasi.maxHttpHostBytes }
           + uint64_t { wasi.maxStreamHostBytes } + wasi::outputQueueBytesBound(wasi.maxOutputBacklog);
}

ServeAdmission::ServeAdmission(core::net::EventLoop& loop, AdmissionBounds bounds) noexcept:
    _loop { &loop }, _bounds { bounds }, _slots { slotsOf(bounds) }
{
}

uint64_t ServeAdmission::leftoverBytes()
{
    auto total = uint64_t { 0 };
    std::erase_if(_leftovers, [&total](LeftoverBytes const& leftover) {
        auto const bytes = leftover();
        total += bytes;
        return bytes == 0;
    });
    return total;
}

bool ServeAdmission::hasRoom()
{
    if (_live >= _slots || (_closesAt && _loop->clock().now() >= *_closesAt))
        return false;
    // One more store fits: _slots says so.
    auto const stores = (uint64_t { _live } + 1) * _bounds.perStoreBytes;
    return _bounds.perStoreBytes == 0 || leftoverBytes() <= _bounds.memoryBudget - stores;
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
    if (_admission == nullptr)
        return;
    --_admission->_live;
    _admission->_leftovers.splice(_admission->_leftovers.end(), _leftovers);
}

} // namespace isoline::cli
