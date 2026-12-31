// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/async/Task.hpp>
#include <core/net/EventLoop.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <deque>
#include <optional>
#include <string_view>
#include <utility>

#include <isoline/api/Engine.hpp>
#include <isoline/component/Limits.hpp>
#include <isoline/meta/EnumRows.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/wasi/WasiLimits.hpp>

// `serve`'s resource bounds (P14b D9, Task 16): every request's store held to serve's own limits, and
// admitted only while the stores' worst case fits the memory budget and the concurrency cap; the rest wait in
// a bounded queue, and past it are refused (503).
namespace isoline::cli
{

/// A limit `serve` sets lower than a component's default, one row of ServeLimitRows each.
enum class ServeLimit : uint8_t
{
    MaxThreads,         ///< ComponentLimits::maxThreads: the fibers one request's guest may run.
    MaxFiberStackBytes, ///< ComponentLimits::maxFiberStackBytes: their host reserves together.
    MaxMemoryBytes,     ///< StoreLimits::maxMemoryBytes: every memory of the store together.
    MaxTableElements,   ///< StoreLimits::maxTableElements: every table of the store together.
    MaxStackValues,     ///< StoreLimits::maxStackValues: the stack values of every fiber's frames together.
};

/// The last ServeLimit enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastServeLimit = ServeLimit::MaxStackValues;

/// One of serve's limits and its value.
struct ServeLimitRow
{
    ServeLimit limit;      ///< The limit, at its enumerator's index.
    std::string_view name; ///< The field it sets, as docs/cli.md names it.
    uint64_t value;        ///< Its value.
};

/// The limits every request's store is held to (D9): 16 fibers, smaller memory, table and stack
/// caps. Adding one is adding a row and its case in applyServeLimits().
inline constexpr auto ServeLimitRows = std::to_array<ServeLimitRow>({
    { .limit = ServeLimit::MaxThreads, .name = "maxThreads", .value = 16 },
    { .limit = ServeLimit::MaxFiberStackBytes, .name = "maxFiberStackBytes", .value = uint64_t { 64 } << 20 },
    { .limit = ServeLimit::MaxMemoryBytes, .name = "maxMemoryBytes", .value = uint64_t { 64 } << 20 },
    { .limit = ServeLimit::MaxTableElements, .name = "maxTableElements", .value = 1'000'000 },
    // 10'000 calls (StoreLimits::maxCallDepth) of 26 values each: what a function of about 20 locals takes.
    { .limit = ServeLimit::MaxStackValues, .name = "maxStackValues", .value = uint64_t { 256 } << 10 },
});

static_assert(meta::firstMisplacedRow<LastServeLimit>(ServeLimitRows, &ServeLimitRow::limit)
                  == meta::NoMisplacedRow,
              "ServeLimitRows must hold one row per ServeLimit, at the index of its enumerator");

/// Holds @p component and @p store to ServeLimitRows: each limit lowered to its row's value, never raised.
/// Before the engine is chosen (engineConfigFrom()), whose native stack covers the store's limits in
/// Deterministic mode.
/// @param component A request's component limits.
/// @param store The limits every store of the engine has.
void applyServeLimits(component::ComponentLimits& component, runtime::StoreLimits& store) noexcept;

/// The most host memory one request's store may take for its guest's memories, tables and calls and for its
/// wasi:http objects, under @p component, @p engine and @p wasi's limits: every memory and every table at the
/// store's cap (whatever its declared maximum, which the cap bounds); the whole stack of every fiber the
/// limits allow, since a stack keeps the pages it ever touched; on an interpreter, whose frames are on the
/// heap, the most its invocations hold (heapBytesBound()); and its fields, requests and responses at
/// WasiLimits::maxHttpHostBytes.
///
/// Not counted, for serve sets no limit on it (docs/cli.md lists it): the GC heap, live component values,
/// handles and exceptions; nor what a grow of a memory or a table holds beside its new size: the old storage
/// while it is copied, on the loop's one thread and so of one store at a time, and room the vector reserves
/// ahead and has not touched.
/// @param component The component limits.
/// @param engine The engine's configuration.
/// @param wasi The WASI limits of the request's context.
/// @return The bytes.
[[nodiscard]] uint64_t worstCaseStoreBytes(component::ComponentLimits const& component,
                                           api::EngineConfig const& engine,
                                           wasi::WasiLimits const& wasi) noexcept;

/// How many requests `serve` lets have a store at once, and how many may wait for one.
struct AdmissionBounds
{
    uint32_t maxConcurrent = 256;                 ///< `--max-concurrent-requests`.
    uint32_t maxQueued = 1024;                    ///< `--max-queued-requests`.
    uint64_t memoryBudget = uint64_t { 4 } << 30; ///< `--memory-budget`.
    uint64_t perStoreBytes = 0;                   ///< worstCaseStoreBytes() of one store.
    std::chrono::milliseconds maxWait { 10'000 }; ///< The longest a request waits in the queue.
};

class ServeAdmission;

/// The slot of an admitted request, released when this goes: held until its store is gone.
class AdmissionSlot
{
  public:
    AdmissionSlot(AdmissionSlot const&) = delete;
    AdmissionSlot& operator=(AdmissionSlot const&) = delete;
    /// Takes @p other's slot over: that holds none any more.
    AdmissionSlot(AdmissionSlot&& other) noexcept: _admission { std::exchange(other._admission, nullptr) } {}
    AdmissionSlot& operator=(AdmissionSlot&&) = delete;
    ~AdmissionSlot();

  private:
    friend class ServeAdmission;

    /// Takes a slot of @p admission, which outlives this.
    explicit AdmissionSlot(ServeAdmission& admission) noexcept;

    ServeAdmission* _admission; ///< Where it is released; null: moved from.
};

/// Admits requests to a store: while fewer than the concurrency cap hold one and their worst case fits the
/// memory budget; else into a FIFO queue up to its bound, each waiting at most maxWait; else refused. A
/// request holds its slot (AdmissionSlot) until its store is destroyed. On the loop's thread.
class ServeAdmission
{
  public:
    /// @param loop Where a queued request waits.
    /// @param bounds The bounds.
    ServeAdmission(core::net::EventLoop& loop, AdmissionBounds bounds) noexcept;

    /// The stores the bounds allow at once: the concurrency cap, or fewer where the memory budget holds fewer
    /// worst cases. 0: not even one store fits the budget.
    [[nodiscard]] uint32_t slots() const noexcept { return _slots; }

    /// Admits a request, waiting in the queue if it must.
    /// @return Its slot; none: there is no room, and the queue is full or the wait ran out (answered 503).
    [[nodiscard]] core::async::Task<std::optional<AdmissionSlot>> admit();

    /// Admits nobody past @p delay from now: a request in the queue then, or that asks later, waits for
    /// close(), at most maxWait. An earlier end stands.
    void closeWithin(std::chrono::milliseconds delay) noexcept;

    /// Admits nobody from now on: every request in the queue is refused on the loop's next turns, and one
    /// that asks later at once.
    void close() noexcept { _isClosed = true; }

    /// The requests that hold a slot.
    [[nodiscard]] uint32_t live() const noexcept { return _live; }

    /// The requests waiting for one.
    [[nodiscard]] std::size_t queued() const noexcept { return _queue.size(); }

  private:
    friend class AdmissionSlot;

    /// Whether a request that is next may have a slot: one is free, and closeWithin()'s end has not come.
    [[nodiscard]] bool hasRoom() const noexcept
    {
        return _live < _slots && (!_closesAt || _loop->clock().now() < *_closesAt);
    }

    core::net::EventLoop* _loop;
    AdmissionBounds _bounds;
    std::optional<core::platform::SteadyTimePoint> _closesAt; ///< closeWithin()'s; none: it stays open.
    bool _isClosed = false;                                   ///< Whether close() was called.
    uint32_t _slots;
    uint32_t _live = 0;
    uint64_t _lastTicket = 0;
    std::deque<uint64_t> _queue;
};

} // namespace isoline::cli
