// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <variant>

#include <isoline/api/CallError.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/runtime/SharedLinearMemory.hpp>

/// The embedder's handle of a shared linear memory (the threads proposal, plan D4, D5): one memory that
/// agents, each a store on a thread of its own, read, write, grow and wait on at once.
namespace isoline::api
{

class Engine;
class Store;

namespace testing
{
    struct RuntimeAccess;
} // namespace testing

/// What is wrong with a shared memory SharedMemory::create() was asked for: nothing was reserved.
enum class InvalidSharedMemory : uint8_t
{
    ThreadsDisabled, ///< The engine's features lack the threads proposal, so no module of it imports one.
    Unshared,        ///< The type is not shared.
    NoMaximum,       ///< The type declares no maximum, as the validator requires of every shared memory.
    PageSize,        ///< Its page size is one custom-page-sizes does not admit.
};

/// The last InvalidSharedMemory enumerator; it must name whichever enumerator is listed last above. The C
/// API's error rows (c/detail/ErrorRows.hpp) hold one row per enumerator up to it.
inline constexpr auto LastInvalidSharedMemory = InvalidSharedMemory::PageSize;

/// Why SharedMemory::create() made no memory: what is wrong with what it was asked for, or the refusal of
/// its reservation (AllocationFailure of Memory: TypeMaximum for a minimum above its maximum or past its
/// address type's reach, Limit for a minimum past SharedMemoryOptions::maxBytes, HostMemory when the address
/// space could not be reserved or the pages committed, or the allocator's Embedder).
using SharedMemoryError = std::variant<InvalidSharedMemory, AllocationFailure>;

/// The widths of an atomic access to a shared memory, as the guest's atomics have them.
template <typename T>
concept SharedAtomicValue = std::same_as<T, uint8_t> || std::same_as<T, uint16_t> || std::same_as<T, uint32_t>
                            || std::same_as<T, uint64_t>;

/// A shared linear memory: a handle, cheap to copy, that keeps the memory alive.
///
/// It belongs to no store. Every store that imports it (Imports::define()) or defines it (a module's own
/// shared memory, reached through Instance::sharedMemory()) holds the same memory, never a copy, so a write
/// or a grow through any of them, or through this handle, is seen by all. It outlives every store that holds
/// it, and they it.
///
/// Its bytes are never a span (D5): a span would race with the agents writing them meanwhile. They are read
/// and written through the shared primitives instead, each access relaxed or sequentially consistent.
///
/// Thread-safe: every member may be called from any thread at once, while guests run.
class SharedMemory
{
  public:
    /// Creates a shared memory of @p type's minimum pages, zeroed, for the stores of @p engine. It reserves
    /// its effective maximum at once and never moves: the declared maximum clamped to options.maxBytes and to
    /// the address space @p allocator can reserve (D4), so that a type declaring more than the host holds is
    /// not refused; effectiveMaximumPages() reports the clamp, and a grow past it fails.
    /// @param engine The engine whose stores import it: its features must enable the threads proposal, and
    /// its
    ///               bounds strategy decides the reservation.
    /// @param type Its type: shared, with a maximum and a page size custom-page-sizes admits.
    /// @param options Its limits: the bytes it may reach, the agents that may wait on it at once.
    /// @param allocator What reserves its address space: an embedder's or a test's; referenced during the
    ///                  call only. Its reservations keep runtime::ISharedMemoryReservation's fault contract:
    ///                  committed pages stay readable and writable, and every fault at a guest access in
    ///                  the reservation is the guest's trap, never the embedder's handler's; and their base
    ///                  is aligned to runtime::SharedReservationAlignment (4 KiB), or they are refused with
    ///                  Embedder.
    /// @return The memory; or why not (SharedMemoryError).
    [[nodiscard]] static std::expected<SharedMemory, SharedMemoryError> create(
        Engine const& engine,
        MemoryType const& type,
        SharedMemoryOptions const& options,
        ISharedMemoryAllocator& allocator) noexcept;

    /// As create() with an allocator, reserving through @p engine's (Engine::sharedMemoryAllocator()), over
    /// its virtual memory.
    /// @param engine As above.
    /// @param type As above.
    /// @param options As above.
    /// @return As above.
    [[nodiscard]] static std::expected<SharedMemory, SharedMemoryError> create(
        Engine const& engine, MemoryType const& type, SharedMemoryOptions const& options = {}) noexcept;

    /// The handle of @p memory: what callerSharedMemory() makes of its caller's shared memory.
    /// @param memory The memory (checked: not null).
    explicit SharedMemory(std::shared_ptr<runtime::SharedLinearMemory> memory) noexcept;

    /// Its type as created: its declared limits, not the clamp.
    /// @return The type.
    [[nodiscard]] MemoryType const& type() const noexcept { return _memory->type(); }

    /// Its size now, which any agent may grow at any time: a sequentially consistent load of its length.
    /// @return The bytes, a whole number of pages.
    [[nodiscard]] uint64_t sizeBytes() const noexcept { return _memory->sizeBytes(); }

    /// The most pages it may reach: its declared maximum, clamped at creation (D4); immutable.
    /// @return The pages.
    [[nodiscard]] uint64_t effectiveMaximumPages() const noexcept { return _memory->effectiveMaximumPages(); }

    /// Grows it by @p deltaPages zeroed pages, as memory.grow does, serialized with every agent's grows. It
    /// charges no store: its creator was charged its effective maximum, or none was (D4).
    /// @param deltaPages The pages to add.
    /// @return The old size in pages; or, the size unchanged, the Refusal memory.grow would have met:
    ///         TypeMaximum past its declared maximum, the clamp's refusal past its effective maximum (Limit,
    ///         HostMemory), or the commit's.
    [[nodiscard]] std::expected<uint64_t, MemoryGrowthError> grow(uint64_t deltaPages) noexcept;

    /// Copies the bytes from @p offset on into @p into, in relaxed steps: what other agents write meanwhile
    /// may or may not be seen, byte by byte, as a guest's plain loads would.
    /// @param offset The first byte read.
    /// @param into Receives the bytes; an empty one reads nothing, at any offset.
    /// @return Nothing; OutOfBounds when a byte lies outside the memory, @p into untouched.
    [[nodiscard]] std::expected<void, MemoryAccessError> read(uint64_t offset,
                                                              std::span<std::byte> into) const noexcept;

    /// Writes @p from to the bytes from @p offset on, in relaxed steps, as a guest's plain stores would.
    /// @param offset The first byte written.
    /// @param from The bytes; an empty one writes nothing, at any offset.
    /// @return Nothing; OutOfBounds when a byte lies outside the memory, nothing written.
    [[nodiscard]] std::expected<void, MemoryAccessError> write(uint64_t offset,
                                                               std::span<std::byte const> from) noexcept;

    /// A sequentially consistent atomic load of the little-endian value at @p offset, as the guest's
    /// i32.atomic.load and its kin read it.
    /// @tparam T Its width.
    /// @param offset The first byte.
    /// @return The value; Unaligned when @p offset is not a multiple of sizeof(T), before OutOfBounds when a
    ///         byte lies outside the memory, as the guest's atomic traps (AtomicTrapOrderTable).
    template <SharedAtomicValue T>
    [[nodiscard]] std::expected<T, MemoryAccessError> atomicLoad(uint64_t offset) const noexcept;

    /// A sequentially consistent atomic store of @p value as little-endian bytes at @p offset.
    /// @tparam T Its width.
    /// @param offset The first byte.
    /// @param value The value.
    /// @return Nothing; Unaligned or OutOfBounds as atomicLoad(), nothing written.
    template <SharedAtomicValue T>
    [[nodiscard]] std::expected<void, MemoryAccessError> atomicStore(uint64_t offset, T value) noexcept;

    /// Wakes up to @p count of the agents waiting at @p offset (memory.atomic.wait32 and wait64), first come
    /// first woken, each through the waiter of the store that parked it, as the guest's memory.atomic.notify
    /// does.
    /// @param offset The address waited on.
    /// @param count The most agents to wake.
    /// @return How many it woke; Unaligned when @p offset is not a multiple of 4, before OutOfBounds when the
    ///         4 bytes at it lie outside the memory.
    [[nodiscard]] std::expected<uint32_t, MemoryAccessError> notify(uint64_t offset, uint32_t count) noexcept;

    /// Two handles are equal when they name the same memory.
    [[nodiscard]] bool operator==(SharedMemory const& other) const noexcept
    {
        return _memory == other._memory;
    }

  private:
    // The store imports the memory itself, and the tests read its waiters; no embedder may reach its base
    // (D5).
    friend class Store;
    friend struct testing::RuntimeAccess;

    /// The memory itself, which a store imports (runtime::Store::importSharedMemory()).
    /// @return It; never null.
    [[nodiscard]] std::shared_ptr<runtime::SharedLinearMemory> const& linearMemory() const noexcept
    {
        return _memory;
    }

    std::shared_ptr<runtime::SharedLinearMemory> _memory; ///< The memory; never null.
};

/// The shared memory @p index of the instance that called a host function, as a handle (D5): what the host
/// reads, writes, waits on and notifies through. It may keep it: the memory lives as long as its last holder.
/// An unshared memory is HostContext::callerMemory()'s.
/// @param context The host function's context.
/// @param index The memory's index in the caller instance's memory index space.
/// @return The handle; nullopt without a caller instance, when it has no memory @p index, or when that memory
///         is unshared.
[[nodiscard]] std::optional<SharedMemory> callerSharedMemory(HostContext const& context,
                                                             uint32_t index) noexcept;

extern template std::expected<uint8_t, MemoryAccessError> SharedMemory::atomicLoad<uint8_t>(
    uint64_t) const noexcept;
extern template std::expected<uint16_t, MemoryAccessError> SharedMemory::atomicLoad<uint16_t>(
    uint64_t) const noexcept;
extern template std::expected<uint32_t, MemoryAccessError> SharedMemory::atomicLoad<uint32_t>(
    uint64_t) const noexcept;
extern template std::expected<uint64_t, MemoryAccessError> SharedMemory::atomicLoad<uint64_t>(
    uint64_t) const noexcept;
extern template std::expected<void, MemoryAccessError> SharedMemory::atomicStore<uint8_t>(uint64_t,
                                                                                          uint8_t) noexcept;
extern template std::expected<void, MemoryAccessError> SharedMemory::atomicStore<uint16_t>(uint64_t,
                                                                                           uint16_t) noexcept;
extern template std::expected<void, MemoryAccessError> SharedMemory::atomicStore<uint32_t>(uint64_t,
                                                                                           uint32_t) noexcept;
extern template std::expected<void, MemoryAccessError> SharedMemory::atomicStore<uint64_t>(uint64_t,
                                                                                           uint64_t) noexcept;

} // namespace isoline::api
