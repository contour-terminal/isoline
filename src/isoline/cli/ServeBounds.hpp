// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/async/Task.hpp>
#include <core/net/EventLoop.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <deque>
#include <string_view>

#include <isoline/api/Engine.hpp>
#include <isoline/component/Limits.hpp>
#include <isoline/meta/EnumRows.hpp>

// `serve`'s resource bounds (P14b D9, Task 16): every request's store held to serve's own limits, and
// admitted only while the stores' worst case fits the memory budget and the concurrency cap; the rest wait in
// a bounded queue, and past it are refused (503).
namespace isoline::cli
{

/// A limit `serve` sets lower than a component's default, one row of ServeLimitRows each.
enum class ServeLimit : uint8_t
{
    MaxThreads,         ///< ComponentLimits::maxThreads: the fibers one request's guest may run.
    MaxFiberStackBytes, ///< ComponentLimits::maxFiberStackBytes: their stacks together.
    MaxMemoryBytes,     ///< StoreLimits::maxMemoryBytes: every memory of the store together.
    MaxTableElements,   ///< StoreLimits::maxTableElements: every table of the store together.
};

/// The last ServeLimit enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastServeLimit = ServeLimit::MaxTableElements;

/// One of serve's limits and its value.
struct ServeLimitRow
{
    ServeLimit limit;      ///< The limit, at its enumerator's index.
    std::string_view name; ///< The field it sets, as docs/cli.md names it.
    uint64_t value;        ///< Its value.
};

/// The limits every request's store is held to (D9): 16 fibers, smaller memory and table caps. Adding one is
/// adding a row and its case in applyServeLimits().
inline constexpr auto ServeLimitRows = std::to_array<ServeLimitRow>({
    { .limit = ServeLimit::MaxThreads, .name = "maxThreads", .value = 16 },
    { .limit = ServeLimit::MaxFiberStackBytes, .name = "maxFiberStackBytes", .value = uint64_t { 64 } << 20 },
    { .limit = ServeLimit::MaxMemoryBytes, .name = "maxMemoryBytes", .value = uint64_t { 64 } << 20 },
    { .limit = ServeLimit::MaxTableElements, .name = "maxTableElements", .value = 1'000'000 },
});

static_assert(meta::firstMisplacedRow<LastServeLimit>(ServeLimitRows, &ServeLimitRow::limit)
                  == meta::NoMisplacedRow,
              "ServeLimitRows must hold one row per ServeLimit, at the index of its enumerator");

/// Holds @p component and @p engine to ServeLimitRows: each limit lowered to its row's value, never raised.
/// @param component A request's component limits.
/// @param engine The engine's configuration, whose store limits every store has.
void applyServeLimits(component::ComponentLimits& component, api::EngineConfig& engine) noexcept;

/// The most host memory one request's store may take under @p component and @p engine's limits: every memory
/// at the store's cap (whatever its declared maximum, which the cap bounds) and its fibers' stacks at their
/// budget (or at the fibers' count times one stack, where that is less).
/// @param component The component limits.
/// @param engine The engine's configuration.
/// @return The bytes.
[[nodiscard]] uint64_t worstCaseStoreBytes(component::ComponentLimits const& component,
                                           api::EngineConfig const& engine) noexcept;

/// What admission decided for a request.
enum class Admission : uint8_t
{
    Refused = 0, ///< No room, and the queue is full or the wait ran out: answered 503.
    Admitted,    ///< Its store may be made; release() once it is gone.
};

/// How many requests `serve` lets have a store at once, and how many may wait for one.
struct AdmissionBounds
{
    uint32_t maxConcurrent = 256;                 ///< `--max-concurrent-requests`.
    uint32_t maxQueued = 1024;                    ///< `--max-queued-requests`.
    uint64_t memoryBudget = uint64_t { 4 } << 30; ///< `--memory-budget`.
    uint64_t perStoreBytes = 0;                   ///< worstCaseStoreBytes() of one store.
    std::chrono::milliseconds maxWait { 10'000 }; ///< The longest a request waits in the queue.
};

/// Admits requests to a store: while fewer than the concurrency cap hold one and their worst case fits the
/// memory budget; else into a FIFO queue up to its bound, each waiting at most maxWait; else refused. A
/// request holds its slot until its store is destroyed (release()). On the loop's thread.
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
    /// @return Admitted (the caller release()s once its store is gone), or Refused.
    [[nodiscard]] core::async::Task<Admission> admit();

    /// A store admitted before is gone: its slot is free.
    void release() noexcept;

    /// The requests that hold a slot.
    [[nodiscard]] uint32_t live() const noexcept { return _live; }

    /// The requests waiting for one.
    [[nodiscard]] std::size_t queued() const noexcept { return _queue.size(); }

  private:
    core::net::EventLoop* _loop;
    AdmissionBounds _bounds;
    uint32_t _slots;
    uint32_t _live = 0;
    uint64_t _lastTicket = 0;
    std::deque<uint64_t> _queue;
};

} // namespace isoline::cli
