// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <string_view>

#include <isoline/garbagecollection/CollectionPoll.hpp>
#include <isoline/garbagecollection/Heap.hpp>
#include <isoline/garbagecollection/Roots.hpp>
#include <isoline/meta/EnumRows.hpp>

namespace isoline::garbagecollection
{

/// Why a collection runs.
enum class CollectionCause : uint8_t
{
    HeapFull,           ///< An allocation found no room the heap could grow to.
    ExceptionArenaFull, ///< An exception found the arena full (D8).
    HostRequest,        ///< The host asked for one (api::Store::collect()).
    Stress,             ///< The stress collector collects at every safepoint.
    Resume,             ///< A heap access completes a paused collection (D7).
};

/// Whether a collector moves the objects it keeps.
enum class MovesObjects : uint8_t
{
    No,  ///< Objects stay where they were allocated.
    Yes, ///< Objects move: every root and field referring to one is rewritten.
};

/// The write barrier a collector needs at every reference store (D4).
enum class BarrierKind : uint8_t
{
    None,      ///< None: no store is recorded.
    Recording, ///< Test-only: records every reference store, so that tests see the hook fire at every site.
};

/// What engines must know of a collector.
struct CollectorTraits
{
    MovesObjects moves;  ///< Whether it moves objects.
    BarrierKind barrier; ///< The barrier it needs.

    [[nodiscard]] bool operator==(CollectorTraits const&) const = default;
};

/// Whether a collection resumed from outside guest code polls.
enum class PollMode : uint8_t
{
    None,  ///< It completes without polling: a host accessor, which has no trap channel (D7).
    Polls, ///< It polls as a collection does, and may pause again: a guest re-entry.
};

/// Whether a collection reached an exception before.
enum class ExceptionReach : uint8_t
{
    Again, ///< It was reached before in this collection: its payload is traced already.
    First, ///< It is reached for the first time in this collection: its payload is to be traced.
};

/// The exception arena as a collection sees it: a space whose exceptions never move (D8). A collection
/// reaches some of them (reach()), traces what their payloads refer to (visitPayload()), and reclaims the
/// rest (reclaimUnreached()).
class IExceptionSpace
{
  public:
    virtual ~IExceptionSpace();

    /// Records that the collection reached the live exception at @p address.
    /// @param address The exception's store address.
    /// @return Whether it was reached before in this collection.
    [[nodiscard]] virtual ExceptionReach reach(uint32_t address) noexcept = 0;

    /// Reaches every exception that is a root by itself: one that escaped to the host. It is their only
    /// owner: no root source reports them (RootCategory::Store), so each is reached once.
    /// @param tracer Receives each (IRootTracer::reachException()).
    virtual void reachEscaped(IRootTracer& tracer) = 0;

    /// Visits the payload of the live exception at @p address, each value a ValueCell root, rewritten in
    /// place when its object moves.
    /// @param address The exception's store address.
    /// @param visitor Receives the payload's values.
    /// @return Stop once the visitor stopped the walk (RootVisitor::visit()), the rest of the payload
    /// unvisited.
    [[nodiscard]] virtual RootWalk visitPayload(uint32_t address, RootVisitor& visitor) = 0;

    /// Reclaims every exception the collection did not reach, and forgets which it reached: the collection's
    /// end.
    virtual void reclaimUnreached() noexcept = 0;
};

/// What one collection works on: the heap, the exception space, the root sources in their order and the poll.
struct CollectionContext
{
    std::reference_wrapper<Heap> heap;                  ///< The GC heap.
    std::reference_wrapper<IExceptionSpace> exceptions; ///< The exception arena, which never moves (D8).
    RootSources roots;                            ///< The root sources, visited in RootOrderTable's order.
    std::reference_wrapper<ICollectionPoll> poll; ///< How the collection polls (D7).
};

/// A garbage collector: what reclaims the GC heap's unreachable objects and the arena's exceptions.
class ICollector
{
  public:
    virtual ~ICollector();

    /// What engines must know of it.
    [[nodiscard]] virtual CollectorTraits traits() const noexcept = 0;

    /// Collects.
    /// @param cause Why.
    /// @param context What it works on.
    /// @return Nothing once it completed; or why it stopped: paused (Interrupted, StepLimitExceeded), or
    ///         ReservationRefused with nothing moved.
    [[nodiscard]] virtual std::expected<void, CollectionStop> collect(CollectionCause cause,
                                                                      CollectionContext& context) = 0;

    /// Whether a collection is paused (D7): any heap access must resume it first.
    [[nodiscard]] virtual bool isPaused() const noexcept = 0;

    /// Resumes a paused collection, re-visiting every current root source; nothing when none is paused.
    /// @param context What it works on now.
    /// @param mode Whether it polls: a guest re-entry polls, a host accessor completes it.
    /// @return Nothing once it completed; or why it paused again (only when @p mode polls).
    [[nodiscard]] virtual std::expected<void, CollectionStop> resume(CollectionContext& context,
                                                                     PollMode mode) = 0;
};

/// A collector that never reclaims: Wasmtime's null collector's analogue, the benchmark floor, and what
/// short-lived stores choose. Its collections do nothing, so an allocation the heap has no room for fails.
/// @return A new one.
[[nodiscard]] std::unique_ptr<ICollector> makeNullCollector();

/// The collectors a store can be given.
enum class CollectorKind : uint8_t
{
    Copying, ///< The Cheney semispace collector, the default (D4).
    None,    ///< The null collector: never reclaims.
};

/// The last CollectorKind enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastCollectorKind = CollectorKind::None;

/// One row of CollectorTable: a collector, its name and how one is built.
struct CollectorRow
{
    CollectorKind kind;    ///< The collector; equal to the row's index.
    std::string_view name; ///< Its name.
    /// Builds one; null until the collector exists: the copying collector arrives with P20 Task 10.
    std::unique_ptr<ICollector> (*factory)();
};

/// Every collector, one row each, in CollectorKind order.
inline constexpr auto CollectorTable = std::to_array<CollectorRow>({
    { .kind = CollectorKind::Copying, .name = "copying", .factory = nullptr },
    { .kind = CollectorKind::None, .name = "none", .factory = makeNullCollector },
});

static_assert(meta::firstMisplacedRow<LastCollectorKind>(CollectorTable, &CollectorRow::kind)
                  == meta::NoMisplacedRow,
              "CollectorTable must hold one row per CollectorKind, at the index of its enumerator");

} // namespace isoline::garbagecollection
