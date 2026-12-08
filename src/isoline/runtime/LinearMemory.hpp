// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <span>

#include <isoline/binary/MemoryAccess.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/runtime/Limits.hpp>

namespace isoline::runtime
{

namespace detail
{
    /// The widest row of binary::MemoryAccessTable: every access an executor reads at a masked offset, the
    /// v128 accesses' 16 bytes among them.
    [[nodiscard]] consteval uint64_t widestMaskedAccess() noexcept
    {
        auto widest = uint64_t { 0 };
        for (auto const& access: binary::MemoryAccessTable)
            widest = std::max<uint64_t>(widest, access.width);
        return widest;
    }
} // namespace detail

/// The widest access an executor makes at an offset its Spectre mask chose (interpreter::accessMask()): on
/// a mispredicted bounds check it reads this many bytes at a memory's base, so a memory of fewer bytes is
/// read past its end, speculatively: MaxAccessWidth bytes past the end of a memory of none. Every memory
/// keeps the difference readable, or as a guard, after its end (requiredTailBytesOf()).
inline constexpr auto MaxAccessWidth = detail::widestMaskedAccess();

/// The tail a memory of @p size bytes must keep after its end, readable or as a guard: what an access of
/// MaxAccessWidth bytes at its base reads past it. Whatever its page size: a memory of no pages has no bytes.
/// @param size The memory's size in bytes.
/// @return MaxAccessWidth less @p size, or 0 where the memory holds MaxAccessWidth bytes or more.
[[nodiscard]] constexpr uint64_t requiredTailBytesOf(uint64_t size) noexcept
{
    return MaxAccessWidth - std::min(size, MaxAccessWidth);
}

/// What the store asks a memory's grow() for, as MemoryRequest asks an allocator: the new size, and the tail
/// that size needs.
struct GrowRequest
{
    uint64_t newBytes = 0; ///< The new size in bytes, at least the current one.
    /// The bytes past the new end the memory must keep, readable (ILinearMemory::tailBytes()) or as a guard
    /// (ILinearMemory::guardBytes()), together: requiredTailBytesOf(newBytes). A memory that cannot keep them
    /// refuses the grow with Guard.
    uint64_t requiredTailBytes = requiredTailBytesOf(newBytes);
};

/// A linear memory's storage: the bytes a memory instance reads and writes, wherever they live.
///
/// The store allocates one per memory through the embedder's IMemoryAllocator and reaches its bytes
/// only through bytes(), which a grow may move: whoever holds a span re-fetches it after every grow
/// and every host call, which may grow.
class ILinearMemory
{
  public:
    virtual ~ILinearMemory() = default;

    /// The accessible bytes: the memory's size, a whole number of its pages. Their address and size
    /// change only through grow().
    /// @return Its bytes; valid until the next grow().
    [[nodiscard]] virtual std::span<std::byte> bytes() noexcept = 0;

    /// @copydoc bytes()
    [[nodiscard]] virtual std::span<std::byte const> bytes() const noexcept = 0;

    /// How many inaccessible bytes follow bytes().end(): the guard region an access past the end
    /// faults in rather than reaching other memory. 0 when there is none.
    ///
    /// The store checks it once, at allocation, against what the memory's code relies on
    /// (memoryRequirementsFor(): MemoryRequest::requiredGuardBytes and requiredReachBytes), and relies on
    /// it from then on: the guard must hold after every grow(), behind the grown bytes, as long as the
    /// memory lives. Memories bounds-checked explicitly need none: every memory in explicit mode, and
    /// memory64 and custom page sizes in guard mode too (spec §7), whose requirements are {0, 0}.
    /// @return The guard's size in bytes.
    [[nodiscard]] virtual uint64_t guardBytes() const noexcept = 0;

    /// How many readable bytes the memory's storage holds after bytes().end(), which no access reaches
    /// but a speculative one may read (MaxAccessWidth): bytes the memory owns, never the guest's or another
    /// object's. With guardBytes() they make the tail, which must be at least
    /// requiredTailBytesOf(bytes().size()) at every size the memory has: when it is allocated, which the
    /// store checks against MemoryRequest::requiredTailBytes and refuses with Guard, and after every grow(),
    /// which asks for GrowRequest::requiredTailBytes and refuses with Guard what it cannot keep; a memory
    /// that grew without it lied, which the store checks (a contract violation: the grow cannot be undone). A
    /// tail that shrinks by what a grow adds, as a fixed buffer's does, keeps the rule.
    /// @return The readable bytes past the end; 0 when there are none.
    [[nodiscard]] virtual uint64_t tailBytes() const noexcept = 0;

    /// Grows the memory to @p request's newBytes, the added bytes zeroed, keeping its requiredTailBytes past
    /// the new end, readable or guarded. The store calls it only within the allocation request's maximumBytes
    /// and the store's budget, never to shrink, and charges the budget only when this succeeds. A grow it
    /// grants leaves bytes() exactly newBytes large; one it refuses leaves them where and as large as they
    /// were (an empty memory's address may change, since an empty view views nothing). The store checks both
    /// after every call, and a memory that breaks either violates its contract: compiled code keeps a view of
    /// the bytes while Store::memoryGeneration() is unchanged.
    /// @param request The new size, and the tail it needs.
    /// @return Nothing; or, the memory unchanged, why it was refused: Embedder when the embedder
    ///         declines it, HostMemory when the host has no memory for it, Guard when it cannot keep the
    ///         request's requiredTailBytes. Any other refusal is the store's alone to decide, so the store
    ///         reports it as Embedder.
    [[nodiscard]] virtual std::expected<void, Refusal> grow(GrowRequest const& request) noexcept = 0;
};

/// What the store asks an IMemoryAllocator for: one memory, its size now and the most it may grow to.
struct MemoryRequest
{
    binary::MemoryType type {}; ///< The memory's type, as the module declares it.
    uint64_t initialBytes = 0;  ///< Its size to begin with: its minimum pages, in bytes.
    /// The most it may grow to: its maximum, capped by its address type's reach and by the store's
    /// StoreLimits::maxMemoryBytes, rounded down to whole pages. An allocator reserving address space
    /// needs no more.
    uint64_t maximumBytes = 0;
    /// The guard the memory's code relies on after the accessible bytes (MemoryRequirements::guardBytes,
    /// under StoreServices::guardPageLayout); a memory whose guardBytes() is smaller is refused with Guard.
    uint64_t requiredGuardBytes = 0;
    /// The bytes past the end a memory of initialBytes must keep, readable (ILinearMemory::tailBytes()) or as
    /// a guard (ILinearMemory::guardBytes()), together: requiredTailBytesOf(initialBytes), what a speculative
    /// access at its base reads past its end (MaxAccessWidth). A memory whose tail and guard together are
    /// smaller is refused with Guard.
    uint64_t requiredTailBytes = 0;
    /// How far from its base the memory's code relies on every address past the accessible bytes being
    /// inaccessible (MemoryRequirements::reachBytes): a memory whose bytes().size() + guardBytes() is
    /// smaller is refused with Guard. 0 requires none; where checks are elided it is the layout's
    /// reservation plus its guard, which an allocator reserving address space reserves.
    uint64_t requiredReachBytes = 0;
};

/// Whether @p memory keeps the tail its size needs (requiredTailBytesOf()), readable or guarded.
/// @param memory The memory.
/// @return Whether its tail and guard together are at least that.
[[nodiscard]] inline bool keepsItsTail(ILinearMemory const& memory) noexcept
{
    auto const required = requiredTailBytesOf(memory.bytes().size());
    auto const tail = memory.tailBytes();
    return tail >= required || memory.guardBytes() >= required - tail;
}

/// Allocates the store's linear memories: the seam an embedder provides its own storage through.
///
/// Under the compiled engine a memory.grow reaches it inside a runtime stub, on the stack generated code
/// left: within the stub reserve its prologues keep free (16 KiB, the stub's own frames at most 8 KiB of it),
/// so an allocator keeps its own frames shallow.
class IMemoryAllocator
{
  public:
    virtual ~IMemoryAllocator() = default;

    /// Allocates one memory of @p request's initialBytes, zeroed.
    /// @param request What the memory is and may become.
    /// @return The memory; or why it was refused: Embedder when the embedder declines it, HostMemory
    ///         when the host has no memory for it, Guard when it cannot provide the request's
    ///         requiredGuardBytes, requiredReachBytes or requiredTailBytes. Any other refusal is the store's
    ///         alone to decide, so the store reports it as Embedder. A memory must not be null (checked).
    [[nodiscard]] virtual std::expected<std::unique_ptr<ILinearMemory>, Refusal> allocate(
        MemoryRequest const& request) noexcept = 0;
};

/// The default allocator: each memory a std::vector on the heap, with no guard region (guardBytes()
/// is 0), so a store requiring a guard refuses it, and MaxAccessWidth zeroed bytes after its end at every
/// size (tailBytes()), so that a speculative access at a small memory's base, even of no bytes, reads only
/// them. A grow resizes the vector and zero-fills the added bytes in one unpolled host operation, bounded by
/// StoreLimits::maxMemoryBytes; std::bad_alloc, or a size past what a vector can hold, is refused with
/// HostMemory.
class HeapMemoryAllocator final: public IMemoryAllocator
{
  public:
    /// @copydoc IMemoryAllocator::allocate
    [[nodiscard]] std::expected<std::unique_ptr<ILinearMemory>, Refusal> allocate(
        MemoryRequest const& request) noexcept override;
};

/// A shared memory's address space (SharedLinearMemory): reserved once, at its largest, and committed from
/// its start as the memory grows. Its base never moves, so every agent of every store may keep it.
///
/// The fault contract: committed bytes stay readable and writable for the reservation's whole life, and a
/// fault at a guest access site anywhere in its reach is the guest's trap (OutOfBoundsMemoryAccess), never
/// passed on to another handler. The engine relies on it: another agent may grow the memory between an
/// access and the fault handler's look, so the handler cannot tell a committed page from one past the length
/// (execution/FaultClassification.cpp). An embedder's reservation must therefore not protect, truncate or
/// unmap committed pages to observe accesses (dirty tracking, a shared file that another process shrinks):
/// such a fault would trap the guest instead of reaching the embedder's handler.
class ISharedMemoryReservation
{
  public:
    virtual ~ISharedMemoryReservation() = default;

    /// The first byte of the reservation; the same for its whole life.
    /// @return The base.
    [[nodiscard]] virtual std::byte* base() const noexcept = 0;

    /// How many bytes it reserves from base(): what it was reserved with, or more. Past what is committed,
    /// they are inaccessible: an access there faults rather than reaching other memory.
    /// @return The reserved bytes.
    [[nodiscard]] virtual uint64_t reservedBytes() const noexcept = 0;

    /// Makes the first @p bytes readable and writable, those not committed before zeroed; the committed
    /// bytes before them keep their contents, and the base stays where it is. Called with a growing count,
    /// under its memory's lock, before the memory publishes its new length.
    ///
    /// The zeros must be the host's, not stores of the caller's thread: an agent reads the length relaxed
    /// (D4), so nothing orders its reads of the new bytes after this call but the host's own page tables. The
    /// fresh pages of a mapping never touched read zero (POSIX mprotect() of PROT_NONE anonymous pages,
    /// Windows MEM_COMMIT), and the commit returns only once every thread may reach them. A reservation must
    /// not recycle pages and zero them with stores: no agent's relaxed load would order its reads after them.
    /// @param bytes How many bytes from base() are to be committed, at most reservedBytes() (checked by
    ///              the caller).
    /// @return Nothing; or, nothing committed past what was, HostMemory when the host has no memory for it,
    ///         or Embedder when the embedder declines it.
    [[nodiscard]] virtual std::expected<void, Refusal> commit(uint64_t bytes) noexcept = 0;
};

/// Reserves the address space of shared memories: the seam an embedder provides it through, and a test a
/// host's limits (a FreeBSD-like address-space cap, a reservation that fails, a commit held on a latch).
/// Unlike an IMemoryAllocator's memory, a reservation never moves: shared memories are reached by several
/// agents at once, so none could follow a move.
class ISharedMemoryAllocator
{
  public:
    virtual ~ISharedMemoryAllocator() = default;

    /// The most address space one reservation may take: the host's cap (RLIMIT_AS, a 32-bit address space),
    /// which clamps a shared memory's maximum (D4, MaximumClamp::Reservable).
    /// @return The reservable bytes; the largest uint64_t where the host sets no cap.
    [[nodiscard]] virtual uint64_t reservableBytes() const noexcept = 0;

    /// Reserves @p bytes of address space, nothing of it committed.
    /// @param bytes How many bytes, at most reservableBytes().
    /// @return The reservation, of at least @p bytes and never null (checked); or HostMemory when the host
    ///         cannot reserve them, or Embedder when the embedder declines.
    [[nodiscard]] virtual std::expected<std::unique_ptr<ISharedMemoryReservation>, Refusal> reserve(
        uint64_t bytes) noexcept = 0;
};

/// The default shared memory allocator: address space from the operating system, reserved inaccessible
/// (mmap with PROT_NONE, VirtualAlloc with MEM_RESERVE) and committed in whole host pages as a memory grows
/// (mprotect, MEM_COMMIT), zeroed by the system. Stateless, so one instance serves every store.
class ReservedSharedMemoryAllocator final: public ISharedMemoryAllocator
{
  public:
    /// @copydoc ISharedMemoryAllocator::reservableBytes
    [[nodiscard]] uint64_t reservableBytes() const noexcept override;

    /// @copydoc ISharedMemoryAllocator::reserve
    [[nodiscard]] std::expected<std::unique_ptr<ISharedMemoryReservation>, Refusal> reserve(
        uint64_t bytes) noexcept override;
};

/// The process's ReservedSharedMemoryAllocator: what a store reserves its shared memories through unless
/// its StoreServices name another. It holds no state, so sharing it couples nothing.
/// @return The allocator.
[[nodiscard]] ISharedMemoryAllocator& reservedSharedMemoryAllocator() noexcept;

} // namespace isoline::runtime
