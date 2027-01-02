// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/async/Task.hpp>
#include <core/net/EventLoop.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <list>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Module.hpp>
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
    MaxGcHeapBytes,     ///< StoreLimits::maxGcHeapBytes: the GC heap, both halves of it.
    MaxExceptionValues, ///< StoreLimits::maxExceptionValues: the payloads of every exception together.
    MaxLiveValueBytes,  ///< ComponentLimits::maxLiveValueBytes: the component values the host holds.
    MaxHandles,         ///< ComponentLimits::maxHandles: the handles of every instance together.
    MaxComponentInstances, ///< ComponentLimits::maxComponentInstances: the handle tables of the store.
    MaxInstanceBytes,      ///< StoreLimits::maxInstanceBytes: the records of the component's instances.
    MaxStreamHostBytes,    ///< WasiLimits::maxStreamHostBytes: what the host holds of the guest's streams.
    MaxOutputBacklog,      ///< WasiLimits::maxOutputBacklog: the output WASI 0.2.9's writes keep queued.
};

/// The last ServeLimit enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastServeLimit = ServeLimit::MaxOutputBacklog;

/// One of serve's limits and its value.
struct ServeLimitRow
{
    ServeLimit limit;      ///< The limit, at its enumerator's index.
    std::string_view name; ///< The field it sets, as docs/cli.md names it.
    uint64_t value;        ///< Its value.
    /// Lowers the field to a value, in whichever of the limits has it.
    void (*lower)(component::ComponentLimits& component,
                  runtime::StoreLimits& store,
                  wasi::WasiLimits& wasi,
                  uint64_t value) noexcept;
};

/// ServeLimitRow::lower of @p Field, a member of ComponentLimits, of StoreLimits or of WasiLimits.
/// @param component The component limits.
/// @param store The store limits.
/// @param wasi The limits of the request's WASI context.
/// @param value The most the field may be.
template <auto Field>
void lowerLimit(component::ComponentLimits& component,
                runtime::StoreLimits& store,
                wasi::WasiLimits& wasi,
                uint64_t value) noexcept
{
    auto& field = [&]() -> auto& {
        if constexpr (std::is_invocable_v<decltype(Field), component::ComponentLimits&>)
            return component.*Field;
        else if constexpr (std::is_invocable_v<decltype(Field), wasi::WasiLimits&>)
            return wasi.*Field;
        else
            return store.*Field;
    }();
    // At most the field's own value, so it fits the field's type.
    field = static_cast<std::remove_reference_t<decltype(field)>>(std::min(uint64_t { field }, value));
}

/// The limits every request's store is held to (D9). Adding one is adding a row, and its part of
/// worstCaseStoreBytes().
inline constexpr auto ServeLimitRows = std::to_array<ServeLimitRow>({
    { .limit = ServeLimit::MaxThreads,
      .name = "maxThreads",
      .value = 16,
      .lower = lowerLimit<&component::ComponentLimits::maxThreads> },
    { .limit = ServeLimit::MaxFiberStackBytes,
      .name = "maxFiberStackBytes",
      .value = uint64_t { 64 } << 20,
      .lower = lowerLimit<&component::ComponentLimits::maxFiberStackBytes> },
    { .limit = ServeLimit::MaxMemoryBytes,
      .name = "maxMemoryBytes",
      .value = uint64_t { 64 } << 20,
      .lower = lowerLimit<&runtime::StoreLimits::maxMemoryBytes> },
    { .limit = ServeLimit::MaxTableElements,
      .name = "maxTableElements",
      .value = 1'000'000,
      .lower = lowerLimit<&runtime::StoreLimits::maxTableElements> },
    // 10'000 calls (StoreLimits::maxCallDepth) of 26 values each: what a function of about 20 locals takes.
    { .limit = ServeLimit::MaxStackValues,
      .name = "maxStackValues",
      .value = uint64_t { 256 } << 10,
      .lower = lowerLimit<&runtime::StoreLimits::maxStackValues> },
    // 32 MiB of objects that live, since a collection copies them.
    { .limit = ServeLimit::MaxGcHeapBytes,
      .name = "maxGcHeapBytes",
      .value = uint64_t { 64 } << 20,
      .lower = lowerLimit<&runtime::StoreLimits::maxGcHeapBytes> },
    // One for each of the 65'536 exceptions (StoreLimits::maxExceptions).
    { .limit = ServeLimit::MaxExceptionValues,
      .name = "maxExceptionValues",
      .value = uint64_t { 64 } << 10,
      .lower = lowerLimit<&runtime::StoreLimits::maxExceptionValues> },
    // Every request pays for it, whatever its component, as any string or list that crosses its border, and
    // any stream, is charged to it: so no more than one list of 16 MiB. Bodies pass in streams, in chunks.
    { .limit = ServeLimit::MaxLiveValueBytes,
      .name = "maxLiveValueBytes",
      .value = uint64_t { 16 } << 20,
      .lower = lowerLimit<&component::ComponentLimits::maxLiveValueBytes> },
    // Every request pays for it too: a service has some for each stream and each header list it holds.
    { .limit = ServeLimit::MaxHandles,
      .name = "maxHandles",
      .value = uint64_t { 16 } << 10,
      .lower = lowerLimit<&component::ComponentLimits::maxHandles> },
    { .limit = ServeLimit::MaxComponentInstances,
      .name = "maxComponentInstances",
      .value = 1'000,
      .lower = lowerLimit<&component::ComponentLimits::maxComponentInstances> },
    // A request pays for what its component takes of it (GuestUse::instanceBytes), which is known once the
    // first store is made; this bounds that store too.
    { .limit = ServeLimit::MaxInstanceBytes,
      .name = "maxInstanceBytes",
      .value = uint64_t { 64 } << 20,
      .lower = lowerLimit<&runtime::StoreLimits::maxInstanceBytes> },
    // Every request pays for it. 128 streams at once always fit, and 256 do where none has a chunk larger
    // than its reserve; seven have a whole chunk of 64 KiB at the same time.
    { .limit = ServeLimit::MaxStreamHostBytes,
      .name = "maxStreamHostBytes",
      .value = uint64_t { 1 } << 20,
      .lower = lowerLimit<&wasi::WasiLimits::maxStreamHostBytes> },
    { .limit = ServeLimit::MaxOutputBacklog,
      .name = "maxOutputBacklog",
      .value = uint64_t { 64 } << 10,
      .lower = lowerLimit<&wasi::WasiLimits::maxOutputBacklog> },
});

static_assert(meta::firstMisplacedRow<LastServeLimit>(ServeLimitRows, &ServeLimitRow::limit)
                  == meta::NoMisplacedRow,
              "ServeLimitRows must hold one row per ServeLimit, at the index of its enumerator");

/// Holds @p component, @p store and @p wasi to ServeLimitRows: each limit lowered to its row's value, never
/// raised. Before the engine is chosen (engineConfigFrom()), whose native stack covers the store's limits in
/// Deterministic mode.
/// @param component A request's component limits.
/// @param store The limits every store of the engine has.
/// @param wasi The limits of a request's WASI context.
void applyServeLimits(component::ComponentLimits& component,
                      runtime::StoreLimits& store,
                      wasi::WasiLimits& wasi) noexcept;

/// Whether a component's code can allocate on the GC heap.
enum class GcHeapUse : uint8_t
{
    None = 0,  ///< No core module of it has a struct or an array type, which every allocation names.
    Allocates, ///< One has.
};

/// Whether a component's code can throw.
enum class ExceptionUse : uint8_t
{
    None = 0, ///< No core module of it has a tag, which every exception is thrown with.
    Throws,   ///< One has.
};

/// What a component makes a store hold: the parts of worstCaseStoreBytes() that differ by component. The
/// first two are read from its core modules' types and tags (guestUseOf()), the last from a store it is
/// instantiated in.
struct GuestUse
{
    GcHeapUse gcHeap = GcHeapUse::None;           ///< The GC heap.
    ExceptionUse exceptions = ExceptionUse::None; ///< The exceptions.
    /// What its instances take, api::Limit::InstanceBytes of a store they are in: every store's, as it is
    /// counted by what is instantiated, and nothing is instantiated later.
    uint64_t instanceBytes = 0;
};

/// What @p modules can make a store hold.
/// @param modules Every core module of a component (api::Component::coreModules()).
/// @return It, but for its instances, which the modules do not tell.
[[nodiscard]] GuestUse guestUseOf(std::span<api::Module const> modules) noexcept;

/// The most host memory one request's store may take for its guest and for its wasi:http objects, under
/// @p component, @p engine and @p wasi's limits: every memory and every table at the store's cap (whatever
/// its declared maximum, which the cap bounds); the whole stack of every fiber the limits allow, since a
/// stack keeps the pages it ever touched; on an interpreter, whose frames are on the heap, the most its
/// invocations hold (heapBytesBound()); its live component values, its handles and what those name; the GC
/// heap and the exceptions, where the component can have any (@p use); what its instances take (@p use), and
/// what the lists that keep their records have empty (ComponentStore::listSlackBytesBound()); its
/// fields, requests and responses at WasiLimits::maxHttpHostBytes; its streams at
/// WasiLimits::maxStreamHostBytes; and what it queues on its standard streams (outputQueueBytesBound()).
///
/// Not counted: what a grow of a memory or a table holds beside its new size, which is the old storage while
/// it is copied, on the loop's one thread and so of one store at a time, and room the vector reserves ahead
/// and has not touched; and the objects of the store itself, of its WASI context and of the functions it
/// imports, which no guest adds to.
/// @param component The component limits.
/// @param engine The engine's configuration.
/// @param wasi The WASI limits of the request's context.
/// @param use What the component makes it hold.
/// @return The bytes.
[[nodiscard]] uint64_t worstCaseStoreBytes(component::ComponentLimits const& component,
                                           api::EngineConfig const& engine,
                                           wasi::WasiLimits const& wasi,
                                           GuestUse use) noexcept;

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

/// Reads how many bytes of an ended store something still holds: a chunk a stalled reader has not taken. They
/// only get fewer. Called on the loop's thread; refers to nothing that may be gone.
using LeftoverBytes = std::function<uint64_t()>;

/// The slot of an admitted request, released when this goes: held until its store is gone.
class AdmissionSlot
{
  public:
    AdmissionSlot(AdmissionSlot const&) = delete;
    AdmissionSlot& operator=(AdmissionSlot const&) = delete;
    /// Takes @p other's slot over: that holds none any more.
    AdmissionSlot(AdmissionSlot&& other) noexcept:
        _admission { std::exchange(other._admission, nullptr) }, _leftovers { std::move(other._leftovers) }
    {
    }
    AdmissionSlot& operator=(AdmissionSlot&&) = delete;
    ~AdmissionSlot();

    /// Has the admission count what @p leftover reads, from when the slot is released until it reads 0.
    void leaves(LeftoverBytes leftover) { _leftovers.push_back(std::move(leftover)); }

  private:
    friend class ServeAdmission;

    /// Takes a slot of @p admission, which outlives this.
    explicit AdmissionSlot(ServeAdmission& admission) noexcept;

    ServeAdmission* _admission;             ///< Where it is released; null: moved from.
    std::list<LeftoverBytes> _leftovers {}; ///< A list, whose splice cannot fail.
};

/// Admits requests to a store: while fewer than the concurrency cap hold one and their worst case fits the
/// memory budget; else into a FIFO queue up to its bound, each waiting at most maxWait; else refused. A
/// request holds its slot (AdmissionSlot) until its store is destroyed. What outlives the store
/// (LeftoverBytes) holds no slot, since a reader that stands still would hold it for ever: it counts against
/// the budget as the bytes it is, and live() does not tell of it, so nothing that waits for the stores waits
/// for it. On the loop's thread.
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

    /// Whether a request that is next may have a slot: one is free, one more store fits beside what the ended
    /// ones left, and closeWithin()'s end has not come.
    [[nodiscard]] bool hasRoom();

    /// The bytes the ended stores left; forgets those that are gone.
    [[nodiscard]] uint64_t leftoverBytes();

    core::net::EventLoop* _loop;
    AdmissionBounds _bounds;
    std::optional<core::platform::SteadyTimePoint> _closesAt; ///< closeWithin()'s; none: it stays open.
    bool _isClosed = false;                                   ///< Whether close() was called.
    uint32_t _slots;
    uint32_t _live = 0;
    uint64_t _lastTicket = 0;
    std::deque<uint64_t> _queue;
    std::list<LeftoverBytes> _leftovers; ///< Of the stores that ended.
};

} // namespace isoline::cli
