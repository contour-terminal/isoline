// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <memory>
#include <mutex>
#include <span>

#include <isoline/binary/Types.hpp>
#include <isoline/runtime/AtomicAccess.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/runtime/MemoryView.hpp>
#include <isoline/runtime/WaiterTable.hpp>

namespace isoline::runtime
{

/// How executors keep accesses to a memory within its bounds (D9), which decides what a shared memory
/// reserves.
enum class BoundsCheck : uint8_t
{
    Explicit,   ///< Every access is checked against the length: the reservation covers the maximum.
    GuardPages, ///< The index check is elided: the reservation covers the memory32 index range and a guard.
};

/// The bounds strategy a shared memory is reserved for, fixed at its creation.
struct SharedBoundsStrategy
{
    BoundsCheck check = BoundsCheck::Explicit; ///< How accesses are kept in bounds.
    /// GuardPages: the inaccessible bytes past the memory32 index range (sharedBoundsStrategyFor());
    /// 0 for Explicit.
    uint64_t guardBytes = 0;

    /// Equal when both check alike with the same guard.
    bool operator==(SharedBoundsStrategy const&) const = default;
};

/// The bytes a memory32 index reaches: what a GuardPages reservation covers before its guard.
inline constexpr auto Memory32IndexBytes = uint64_t { 1 } << 32;

/// The strategy a shared memory is reserved for where it must provide @p requirements
/// (memoryRequirementsFor() of its store's layout and its type): GuardPages where they ask for a guard or a
/// reach, with the guard that covers both past the memory32 index range, Explicit otherwise (memory64, custom
/// page sizes and explicit mode require nothing, spec §7). A GuardPages reservation holds the whole index
/// range, so it meets an IndexOnly layout's guard as well as an Elided one's reach, whatever the memory's
/// length.
/// @param requirements What the memory must provide.
/// @return The strategy.
[[nodiscard]] constexpr SharedBoundsStrategy sharedBoundsStrategyFor(
    MemoryRequirements const& requirements) noexcept
{
    if (requirements.guardBytes == 0 && requirements.reachBytes == 0)
        return SharedBoundsStrategy {};
    auto const pastIndexRange =
        requirements.reachBytes > Memory32IndexBytes ? requirements.reachBytes - Memory32IndexBytes : 0;
    return SharedBoundsStrategy { .check = BoundsCheck::GuardPages,
                                  .guardBytes = std::max(requirements.guardBytes, pastIndexRange) };
}

/// The address space a shared memory of at most @p maximumBytes reserves under @p strategy (D4): Explicit
/// reserves the maximum and the tail an access at its end may read speculatively (requiredTailBytesOf()), so
/// every length up to the maximum keeps its tail; GuardPages the memory32 index range and the guard,
/// whatever the maximum, saturating.
/// @param strategy The bounds strategy.
/// @param maximumBytes The memory's effective maximum in bytes.
/// @return The bytes to reserve.
[[nodiscard]] constexpr uint64_t reservationBytes(SharedBoundsStrategy const& strategy,
                                                  uint64_t maximumBytes) noexcept
{
    if (strategy.check == BoundsCheck::GuardPages)
        return strategy.guardBytes > std::numeric_limits<uint64_t>::max() - Memory32IndexBytes
                   ? std::numeric_limits<uint64_t>::max()
                   : Memory32IndexBytes + strategy.guardBytes;
    return maximumBytes + requiredTailBytesOf(maximumBytes);
}

/// A shared linear memory (the threads proposal): one memory several agents, each a store on a thread of
/// its own, read, write and grow at once.
///
/// It belongs to no store: every store that defines or imports it holds it by reference count
/// (MemoryInstance::shared()), so it lives as long as the last of them. It is reserved once, at its
/// effective maximum, and never moves (base()); a grow commits pages under its own lock, which serializes
/// grows from every store, and only then publishes the new length, so no agent sees a length whose bytes
/// are not readable yet (D4). Its bytes are reached only through the shared primitives (AtomicAccess.hpp,
/// SharedBulk.hpp, read(), write()): never as a span, which would invite a data race (D5).
///
/// Thread-safe: every member may be called from any thread at once.
class SharedLinearMemory
{
    /// The passkey of the constructor: only create() constructs one.
    struct Key
    {
        explicit Key() = default;
    };

  public:
    /// Creates a shared memory of @p type's minimum pages, zeroed, reserving its effective maximum: the
    /// declared maximum clamped to the smallest of what its address type reaches, @p budgetBytes
    /// (MaximumClamp::Budget), and what @p allocator can reserve
    /// (MaximumClamp::Reservable), in whole pages. The clamp is kept (maximumClamp()), so a guest declaring
    /// more than the host holds is not refused, and a grow past it fails.
    ///
    /// Precondition (checked): @p type is shared, declares a maximum, as the validator ensures of every
    /// shared memory, and its pageSizeLog2 is below binary::PageSizeLog2Limit.
    /// @param type Its type.
    /// @param budgetBytes Its creator's budget (D4): for a store's own memory, what is left of the store's
    ///                    StoreLimits::maxMemoryBytes, its memories' bytes deducted; for one the embedder
    ///                    creates, options.maxBytes.
    /// @param strategy The bounds strategy its reservation serves.
    /// @param options Its limits.
    /// @param allocator What reserves its address space; referenced during the call only.
    /// @return The memory; or why not: Limit when the budget is below its minimum, HostMemory when the
    ///         reservable address space is, or the reservation or the commit fails, TypeMaximum when its
    ///         minimum is past its address type's reach, or Embedder, the allocator's, or for a reservation
    ///         whose base is not aligned to SharedReservationAlignment.
    [[nodiscard]] static std::expected<std::shared_ptr<SharedLinearMemory>, Refusal> create(
        binary::MemoryType const& type,
        uint64_t budgetBytes,
        SharedBoundsStrategy strategy,
        SharedMemoryOptions const& options,
        ISharedMemoryAllocator& allocator) noexcept;

    /// Through create() only.
    SharedLinearMemory(Key key,
                       binary::MemoryType const& type,
                       SharedBoundsStrategy strategy,
                       SharedMemoryOptions const& options,
                       uint64_t effectiveMaximumPages,
                       MaximumClamp clamp,
                       std::unique_ptr<ISharedMemoryReservation> reservation,
                       uint64_t initialBytes) noexcept;

    /// A shared memory is reached by reference count and by its base: it is never copied or moved.
    SharedLinearMemory(SharedLinearMemory const&) = delete;
    SharedLinearMemory(SharedLinearMemory&&) = delete;
    SharedLinearMemory& operator=(SharedLinearMemory const&) = delete;
    SharedLinearMemory& operator=(SharedLinearMemory&&) = delete;
    ~SharedLinearMemory() = default;

    /// Its type, as created: the declared limits, not the clamp.
    /// @return The type.
    [[nodiscard]] binary::MemoryType const& type() const noexcept { return _type; }

    /// Its first byte, the same for its whole life.
    /// @return The base.
    [[nodiscard]] std::byte* base() const noexcept { return _base; }

    /// Its size in bytes now: a seq_cst load of length(), as memory.size reads it.
    /// @return The bytes, a whole number of pages.
    [[nodiscard]] uint64_t sizeBytes() const noexcept { return loadLength<std::memory_order_seq_cst>(); }

    /// Its size in bytes now, a relaxed load of its length: how the interpreters read their bound at every
    /// access (D4).
    /// @return The bytes, a whole number of pages.
    [[nodiscard]] uint64_t relaxedSizeBytes() const noexcept
    {
        return loadLength<std::memory_order_relaxed>();
    }

    /// Its view, as compiled code reads it (MemoryInstance::view()): its base, and its length, the one atomic
    /// every agent reads its bound from, at a stable address for its whole life. Every store that shares it
    /// points its instance context's memory slot here (D4). Written only by grow(), atomically, after the
    /// bytes are committed; C++ reads the length only through sizeBytes() and relaxedSizeBytes().
    /// @return The view.
    [[nodiscard]] MemoryView const& view() const noexcept { return _view; }

    /// The most pages it may reach: its declared maximum, clamped at creation (maximumClamp()); immutable.
    /// @return The pages.
    [[nodiscard]] uint64_t effectiveMaximumPages() const noexcept { return _effectiveMaximumPages; }

    /// What clamped its maximum, if anything did: the clamp note (D4).
    /// @return The clamp.
    [[nodiscard]] MaximumClamp maximumClamp() const noexcept { return _clamp; }

    /// The bounds strategy it was reserved for.
    /// @return The strategy.
    [[nodiscard]] SharedBoundsStrategy const& boundsStrategy() const noexcept { return _strategy; }

    /// How many bytes its reservation covers from base(): at least reservationBytes() of its strategy and
    /// effective maximum.
    /// @return The reserved bytes.
    [[nodiscard]] uint64_t reservedBytes() const noexcept { return _reservation->reservedBytes(); }

    /// The limits it was created with.
    /// @return The options.
    [[nodiscard]] SharedMemoryOptions const& options() const noexcept { return _options; }

    /// Grows it by @p deltaPages zeroed pages, as memory.grow does: under its lock, so grows from every
    /// store are serialized, it commits the pages, then publishes the new length with a seq_cst store. It
    /// charges no store: the creator was charged the effective maximum (D4).
    /// @param deltaPages The pages to add.
    /// @return The old size in pages; or, the size unchanged, TypeMaximum past its declared maximum or its
    ///         address type's reach, its clamp's refusal (MaximumClampTable) past the effective maximum, or
    ///         the reservation's refusal of the commit.
    [[nodiscard]] std::expected<uint64_t, Refusal> grow(uint64_t deltaPages) noexcept;

    /// Copies the bytes from @p offset on into a buffer no other agent sees, in relaxed steps
    /// (sharedCopy()). Precondition (checked): the range is within sizeBytes().
    /// @param offset The first byte read.
    /// @param destination Receives the bytes.
    void read(uint64_t offset, std::span<std::byte> destination) const noexcept;

    /// Writes @p source, bytes no other agent sees, from @p offset on, in relaxed steps (sharedWrite()).
    /// Precondition (checked): the range is within sizeBytes().
    /// @param offset The first byte written.
    /// @param source The bytes.
    void write(uint64_t offset, std::span<std::byte const> source) noexcept;

    /// Its wait queues (D7), which every store sharing it and the host wait and notify through; const, as a
    /// wait or a notify changes no byte and no length.
    /// @return Them.
    [[nodiscard]] WaiterTable& waiters() const noexcept { return _waiters; }

  private:
    /// The length, loaded with @p Order: an atomic access of the view's `bytes`.
    template <std::memory_order Order>
    [[nodiscard]] uint64_t loadLength() const noexcept
    {
        return AtomicCell::load<Order, uint64_t>(reinterpret_cast<std::byte const*>(&_view.bytes));
    }

    binary::MemoryType _type;
    SharedBoundsStrategy _strategy;
    SharedMemoryOptions _options;
    uint64_t _effectiveMaximumPages;
    MaximumClamp _clamp;
    std::unique_ptr<ISharedMemoryReservation> _reservation;
    std::byte* _base;   ///< _reservation's base, kept so that base() is a plain load.
    std::mutex _growth; ///< Serializes grow(): the commit and the length's publication.
    /// The base, and the bytes committed and published (view()): the length is written by grow() and read by
    /// every agent, only ever atomically, through AtomicCell.
    MemoryView _view;
    /// Its wait queues over _base: mutable, as they are synchronized state of their own, like a lock.
    mutable WaiterTable _waiters;
};

} // namespace isoline::runtime
