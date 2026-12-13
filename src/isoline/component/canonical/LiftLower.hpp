// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Assert.hpp>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/api/Types.hpp>
#include <isoline/component/canonical/GuestMemory.hpp>
#include <isoline/component/canonical/Layout.hpp>
#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/types/TypeArena.hpp>

namespace isoline::component::canonical
{

/// The handle operations lifting and lowering an `own`, a `borrow`, a `stream` or a `future` takes
/// (definitions.py's lift_own, lift_borrow, lower_own, lower_borrow, lift_async_value and
/// lower_async_value), on the handle table of the instance whose side
/// of the call is lifted or lowered. runtime::ResourceOperations implements them; tests use a fake.
///
/// @p type is always a resource of the LiftContext's arena, the side's own view of it: the
/// implementation maps it to the runtime ResourceTypeIndex that instance bound it to.
class HandleOps
{
  public:
    virtual ~HandleOps() = default;

    /// lift_own: removes the own handle at @p index.
    /// @param type The resource type the value's type names.
    /// @param index The handle index the guest passed.
    /// @return The resource it held; or UnknownHandle, WrongHandleType, LendOutstanding, or
    ///         OwnExpected for a borrow handle.
    [[nodiscard]] virtual std::expected<ResourceValue, Trap> liftOwn(types::ResourceTypeId type,
                                                                     uint32_t index) = 0;

    /// lift_borrow: the handle at @p index, lent to the current call.
    /// @param type The resource type the value's type names.
    /// @param index The handle index the guest passed.
    /// @return The resource it names, as a borrow; or UnknownHandle or WrongHandleType, or Handles when
    ///         the store's handles cannot take the lend.
    [[nodiscard]] virtual std::expected<ResourceValue, Trap> liftBorrow(types::ResourceTypeId type,
                                                                        uint32_t index) = 0;

    /// lower_own: adds an own handle of @p value to the table.
    /// @param type The resource type the destination's type names.
    /// @param value The resource.
    /// @return Its new handle index; or Handles when the store's handles are exhausted.
    [[nodiscard]] virtual std::expected<uint32_t, Trap> lowerOwn(types::ResourceTypeId type,
                                                                 ResourceValue value) = 0;

    /// lower_borrow: the representation, when the destination implements the resource; else a borrow
    /// handle added to the table for the current call.
    /// @param type The resource type the destination's type names.
    /// @param value The resource.
    /// @return The core value to pass; or Handles when the store's handles are exhausted.
    [[nodiscard]] virtual std::expected<uint32_t, Trap> lowerBorrow(types::ResourceTypeId type,
                                                                    ResourceValue value) = 0;

    /// lift_async_value: removes the readable end at @p index, which no instance holds then. Not pure: the
    /// handle operations of a side whose types hold no end need no body, and asking them for one is a
    /// contract violation (checked).
    /// @param arena The side's types.
    /// @param type The stream or future type of @p arena the value is lifted as.
    /// @param index The handle index the guest passed.
    /// @return The end; or UnknownHandle, WrongHandleType for another kind of handle or an end of other
    ///         elements, RemoveBusyStream or RemoveBusyFuture while it copies, LiftDroppedStream or
    ///         LiftDoneFuture once it is done, or LiftInWaitableSet.
    [[nodiscard]] virtual std::expected<EndValue, Trap> liftEnd(types::TypeArena const& arena,
                                                                types::TypeId type,
                                                                uint32_t index);

    /// lower_async_value: adds a handle of the readable end @p value to the table. Not pure, as liftEnd().
    /// @param arena The side's types.
    /// @param type The stream or future type of @p arena the value is lowered as.
    /// @param value The end.
    /// @return Its new handle index; or LowerWrongEnd when @p value is no idle end of @p type that no
    ///         instance holds, which only a host can pass, or Handles when the store's handles are
    ///         exhausted.
    [[nodiscard]] virtual std::expected<uint32_t, Trap> lowerEnd(types::TypeArena const& arena,
                                                                 types::TypeId type,
                                                                 EndValue value);
};

/// Counts the bytes one canonical call copies, transcodes or reads back through guest memory, and polls
/// the store for every api::BulkPollBytes of them (Global Constraints, interrupt latency): one counter
/// for the whole call, so strings and lists copied by separate loads and stores still poll on time.
class BulkPolls
{
  public:
    /// Counts @p bytes of host work, polling once for each whole granule they complete.
    /// @param memory The memory whose poll() reaches the store.
    /// @param bytes The bytes.
    /// @return Nothing, or the trap a poll ended in (Interrupted, or the step charge's).
    [[nodiscard]] std::expected<void, Trap> copied(IGuestMemoryAccess& memory, uint64_t bytes)
    {
        // The common case inline: no granule completed.
        if (bytes < isoline::api::BulkPollBytes - _sincePoll)
        {
            _sincePoll += bytes;
            return {};
        }
        return pollGranules(memory, bytes);
    }

  private:
    /// copied() once @p bytes complete a granule: polls once for each.
    [[nodiscard]] std::expected<void, Trap> pollGranules(IGuestMemoryAccess& memory, uint64_t bytes);

    uint64_t _sincePoll = 0; ///< The bytes counted since the last poll.
};

/// The host buffers one store's lifts and lowers reuse: a lease takes a buffer of BufferBytes, unzeroed,
/// and gives it back when it ends, so that a call allocates none once the pool holds as many buffers as
/// were ever leased at once (Task 23b). Leases may end in any order. One thread at a time, as its store.
class ScratchPool
{
  public:
    /// The bytes of each buffer.
    static constexpr auto BufferBytes = std::size_t { 4096 };
    /// The most buffers the pool keeps between leases (Task 23b, M7): capped, not charged to the store's
    /// budget, since what it keeps is no guest's doing but the depth its types nest to, which maxTypeDepth
    /// bounds only as an embedder sets it. A lease past them is a buffer of its own, freed as it ends.
    static constexpr auto MaxKeptBuffers = std::size_t { 16 };

    /// One buffer, the pool's again when the lease ends.
    class Lease
    {
      public:
        Lease(Lease&& other) noexcept:
            _pool { std::exchange(other._pool, nullptr) }, _buffer { std::move(other._buffer) }
        {
        }
        Lease(Lease const&) = delete;
        Lease& operator=(Lease const&) = delete;
        Lease& operator=(Lease&&) = delete;
        ~Lease();

        /// The buffer: BufferBytes, whatever a previous lease left in them.
        [[nodiscard]] std::span<std::byte> bytes() const noexcept { return { _buffer.get(), BufferBytes }; }

      private:
        friend class ScratchPool;

        Lease(ScratchPool& pool, std::unique_ptr<std::byte[]> buffer) noexcept:
            _pool { &pool }, _buffer { std::move(buffer) }
        {
        }

        ScratchPool* _pool;
        std::unique_ptr<std::byte[]> _buffer;
    };

    ScratchPool() = default;
    ScratchPool(ScratchPool const&) = delete;
    ScratchPool& operator=(ScratchPool const&) = delete;
    ScratchPool(ScratchPool&&) = delete;
    ScratchPool& operator=(ScratchPool&&) = delete;
    /// Precondition (checked): no lease outlives the pool.
    ~ScratchPool();

    /// A buffer: one given back before, or a new one when every buffer is leased.
    /// @return Its lease.
    /// @throws std::bad_alloc When a new buffer cannot be allocated.
    [[nodiscard]] Lease lease();

    /// Holds at least @p count buffers, so that as many leases at once allocate nothing: what a binding
    /// whose values nest that deep reserves once. At most MaxKeptBuffers.
    /// @param count The buffers.
    /// @throws std::bad_alloc When the buffers cannot be allocated.
    void reserve(std::size_t count);

    /// The buffers the pool holds, leased or not: at most MaxKeptBuffers once no lease past them is held.
    [[nodiscard]] std::size_t size() const noexcept { return _held; }

  private:
    /// Allocates one more buffer into the free ones.
    void grow();

    std::vector<std::unique_ptr<std::byte[]>> _free {}; ///< Those not leased; capacity for all of them.
    std::size_t _held = 0;                              ///< Every buffer, leased or not.
};

/// What one side of a canonical lift or lower works with: its types and their layouts, its memory and
/// string encoding (the canonical options), the store's live-bytes budget, and its handle table.
///
/// One per canonical call: its BulkPolls counts the bytes every lift and lower of the call copies.
struct LiftContext
{
    types::TypeArena const& arena;   ///< The side's types: every TypeId given is of it.
    std::span<Layout const> layouts; ///< The layouts of @ref arena's types, by TypeId.
    /// The side's memory; null without a `memory` option, which validation allows only where no value
    /// reaches memory (checked).
    IGuestMemoryAccess* memory;
    StringEncoding encoding; ///< The side's `string-encoding` option, which strings lift and lower in.
    /// The budget lifted values are charged to: the store's, or a host call's within it; it outlives the
    /// context, which refers to it rather than counting a reference of its own each call.
    std::shared_ptr<LiveBytesBudget> const& budget;
    HandleOps& handles;   ///< The side's handle table.
    ScratchPool& scratch; ///< The buffers its writers lease: the store's.
    /// The memory's pointer type (definitions.py's ptr_type): of its pointers and lengths in memory and
    /// flat, and of the layouts of its strings and lists. I32 without a memory.
    PointerType pointer = PointerType::I32;
    BulkPolls polls {}; ///< The bytes the call copied since its last poll.
};

/// A pointer or a length as the core value of @p pointer that carries it (definitions.py's flat `ptr_type`
/// value).
/// @param pointer The memory's pointer type.
/// @param bits The value: for I32, below 2^32 (checked), as every address and length of a 32-bit memory is.
/// @return An I32 or an I64.
[[nodiscard]] inline isoline::api::Value pointerValue(PointerType pointer, uint64_t bits) noexcept
{
    if (pointer == PointerType::I64)
        return isoline::api::I64 { bits };
    Require(bits <= std::numeric_limits<uint32_t>::max());
    return isoline::api::I32 { static_cast<uint32_t>(bits) };
}

/// The bits of a pointer or a length passed as the core value of @p pointer.
/// @param pointer The memory's pointer type.
/// @param value An I32 for I32, an I64 for I64 (checked).
/// @return Its bits, zero-extended.
[[nodiscard]] inline uint64_t pointerBits(PointerType pointer, isoline::api::Value const& value) noexcept
{
    if (pointer == PointerType::I64)
    {
        Require(std::holds_alternative<isoline::api::I64>(value));
        return std::get<isoline::api::I64>(value).bits;
    }
    Require(std::holds_alternative<isoline::api::I32>(value));
    return std::get<isoline::api::I32>(value).bits;
}

/// The trap of a ValueBuilder's refusal during a lift: LiveValueBytes when the budget refused; any other
/// refusal means the lift built a value its type does not admit (checked).
/// @param context The lifting side, whose budget's limit the trap names.
/// @param error The builder's error.
/// @return LiveValueBytes.
/// @throws std::bad_alloc When the trap's message cannot be stored.
[[nodiscard]] Trap builderTrap(LiftContext const& context, ValueError const& error);

/// The most bytes a list lifted from guest memory spans (definitions.py's MAX_LIST_BYTE_LENGTH).
inline constexpr auto MaxListByteLength = (uint32_t { 1 } << 28U) - 1;

/// checkList() for a list it does not admit: its precondition (checked), then its trap.
/// @return As checkList().
/// @throws std::bad_alloc When the trap's message cannot be stored.
[[nodiscard]] std::expected<void, Trap> listTrap(
    LiftContext& context, uint64_t address, uint64_t length, uint64_t elementSize, uint32_t alignment);

/// definitions.py's load_list_from_range's checks, in order and in 64-bit arithmetic: the list's bytes at
/// most MaxListByteLength, its block aligned and in the context's memory. The common case inline; no
/// product or sum wraps, whatever 64-bit length a guest passes.
/// @param context The lifting side; it has a memory (checked).
/// @param address The list's first element.
/// @param length Its elements.
/// @param elementSize The bytes of one.
/// @param alignment Their alignment, a power of two (checked).
/// @return Nothing, or OutOfBounds or UnalignedPointer.
/// @throws std::bad_alloc When the trap's message cannot be stored.
[[nodiscard]] inline std::expected<void, Trap> checkList(
    LiftContext& context, uint64_t address, uint64_t length, uint64_t elementSize, uint32_t alignment)
{
    // An element is below MaxValueByteSize, so a length within MaxListByteLength keeps the product in range.
    auto const bytes =
        length <= MaxListByteLength ? length * elementSize : uint64_t { MaxListByteLength } + 1;
    if (context.memory != nullptr && bytes <= MaxListByteLength && std::has_single_bit(alignment)
        && address % alignment == 0 && address <= context.memory->size()
        && bytes <= context.memory->size() - address)
        return {};
    return listTrap(context, address, length, elementSize, alignment);
}

/// Writes bytes into a block of guest memory in order, through a buffer: one write() per BufferBytes,
/// and the context's BulkPolls counts every byte written. No view of guest memory is kept: a `realloc`
/// between two writes may move or grow the memory. The buffer is leased from the context's ScratchPool at
/// the first put(), unzeroed: every byte of it written is read only after it is written, and neither
/// zeroing 4 KiB nor allocating them per lowered string or list may cost more than lowering a short one. It
/// is not charged: one per block being lowered, as many as the nesting the type's depth cap allows, as the
/// stack buffer it replaces was.
class BlockWriter
{
  public:
    /// The bytes one write() copies at most.
    static constexpr auto BufferBytes = ScratchPool::BufferBytes;

    /// A writer at the start of a block.
    /// @param context The lowering side; it has a memory (checked).
    /// @param block The block's address, which a checked reallocate() returned.
    /// @param size Its size: no byte is written past it (checked).
    BlockWriter(LiftContext& context, uint64_t block, uint64_t size) noexcept;

    /// Appends @p bytes.
    /// @param bytes The bytes.
    /// @return Nothing, or the trap a write or a poll ended in.
    [[nodiscard]] std::expected<void, Trap> put(std::span<std::byte const> bytes);

    /// Writes the bytes buffered.
    /// @return Nothing, or the trap the write or a poll ended in.
    [[nodiscard]] std::expected<void, Trap> flush();

    /// Continues at the same offset in the block a `realloc` resized this one to (checked: flushed).
    /// @param block The block's address.
    /// @param size Its size.
    void moveTo(uint64_t block, uint64_t size) noexcept;

    /// Continues at @p offset of the block (checked: flushed, and inside it).
    /// @param offset The offset.
    void seek(uint64_t offset) noexcept;

    /// The bytes appended since the block's start, buffered ones included.
    /// @return The offset the next byte goes to.
    [[nodiscard]] uint64_t offset() const noexcept { return _flushed + _filled; }

  private:
    LiftContext* _context;
    uint64_t _block;
    uint64_t _size;
    uint64_t _flushed = 0;                       ///< The offset the buffer's first byte goes to.
    std::size_t _filled = 0;                     ///< The bytes buffered.
    std::optional<ScratchPool::Lease> _lease {}; ///< BufferBytes, unzeroed; leased at the first put().
};

/// Lifts values of @p types from core values (definitions.py's lift_flat_values): flat when their
/// flattening has at most @p maxFlat core values, else from the tuple @p flat's one pointer points at.
///
/// Integers wrap to their width, a bool is any nonzero value, a float's NaN is canonicalized, a `char`
/// traps past 0x10FFFF and on surrogates, unknown flag bits are ignored, and a variant's payload is
/// read from the joined core values its cases share, bit-cast to what the case holds. A string or a
/// list is read from memory, its length and its range checked before anything is allocated for it
/// (Strings.hpp); a list of scalars is copied at once. Every value is charged to the context's budget
/// before it is built, and every api::BulkPollBytes copied polls the store.
/// @param context The lifting side.
/// @param types The values' types, of the context's arena.
/// @param flat The core values: the flattening of @p types, or one pointer of the context's pointer type
///        (checked).
/// @param maxFlat MaxFlatParams, MaxFlatResults or MaxFlatAsyncParams (checked: at most MaxFlatParams).
/// @return The values, one root per type; or the first trap.
/// @throws std::bad_alloc When the host cannot allocate what the budget allowed.
[[nodiscard]] std::expected<Values, Trap> liftFlat(LiftContext& context,
                                                   std::span<types::TypeId const> types,
                                                   std::span<isoline::api::Value const> flat,
                                                   uint32_t maxFlat);

/// Lifts values of @p types from memory, laid out as a tuple of them at @p address (definitions.py's
/// load of a TupleType): the address must be aligned to the tuple and the tuple lie in memory.
/// @param context The lifting side; it has a memory (checked).
/// @param types The values' types, of the context's arena.
/// @param address The tuple's address.
/// @return The values, one root per type; or the first trap.
/// @throws std::bad_alloc When the host cannot allocate what the budget allowed.
[[nodiscard]] std::expected<Values, Trap> load(LiftContext& context,
                                               std::span<types::TypeId const> types,
                                               uint64_t address);

/// Lifts @p count values of @p element laid out as a list's elements from @p address (definitions.py's
/// load_list_from_valid_range): a range the caller checked aligned and in memory (GuestBuffer's checks).
/// @param context The lifting side; it has a memory (checked).
/// @param element The elements' type, of the context's arena.
/// @param address The first element.
/// @param count The elements.
/// @return The values, one root per element; or the first trap, LiveValueBytes among them.
/// @throws std::bad_alloc When the host cannot allocate what the budget allowed.
[[nodiscard]] std::expected<Values, Trap> loadElements(LiftContext& context,
                                                       types::TypeId element,
                                                       uint64_t address,
                                                       uint32_t count);

/// Stores each root of @p values as @p element, one after another from @p address, as a list's elements
/// (definitions.py's store_list_into_valid_range): a range the caller checked aligned and in memory.
/// @param context The lowering side; it has a memory (checked).
/// @param element The destination type, of the context's arena.
/// @param values One root per element, each of the same structure (checked).
/// @param address Where the first goes.
/// @return Nothing, or the first trap: a `realloc`'s, a block's, a poll's, or a handle's.
/// @throws std::bad_alloc When a trap's message cannot be stored.
[[nodiscard]] std::expected<void, Trap> storeElements(LiftContext& context,
                                                      types::TypeId element,
                                                      Values const& values,
                                                      uint64_t address);

/// Lowers @p values as @p types into core values (definitions.py's lower_flat_values): flat when the
/// flattening has at most @p maxFlat core values, else into a tuple in memory, at @p resultPointer
/// when given (a lowered function's results), else in a block the context's `realloc` allocates, whose
/// address is the one core value returned.
///
/// Walks the destination types and the source values side by side (D9): the values may come from
/// another arena, and are read by structure, never by their TypeIds. A NaN is canonicalized. A string
/// or a list goes into a block the context's `realloc` allocates, in definitions.py's order of calls,
/// each result checked; its pointer pair is written once its elements are.
/// @param context The lowering side, whose types @p types are.
/// @param types The destination types.
/// @param values One value per type, of the same structure (checked).
/// @param maxFlat MaxFlatParams, MaxFlatResults or MaxFlatAsyncParams (checked: at most MaxFlatParams).
/// @param resultPointer Where a tuple that does not fit flat goes; empty to allocate it.
/// @return The core values; empty when written at @p resultPointer; or the first trap: a `realloc`'s,
///         a misaligned or out-of-bounds block's, a poll's, or a handle's.
/// @throws std::bad_alloc When the core values cannot be stored.
[[nodiscard]] std::expected<std::vector<isoline::api::Value>, Trap> lowerFlat(
    LiftContext& context,
    std::span<types::TypeId const> types,
    std::span<ValueView const> values,
    uint32_t maxFlat,
    std::optional<uint64_t> resultPointer);

/// Stores @p value as @p type at @p address (definitions.py's store): the address must be aligned to
/// the type and the value lie in memory.
/// @param context The lowering side; it has a memory (checked).
/// @param type The destination type, of the context's arena.
/// @param value A value of the same structure (checked).
/// @param address Where it goes.
/// @return Nothing, or the first trap.
/// @throws std::bad_alloc When a trap's message cannot be stored.
[[nodiscard]] std::expected<void, Trap> store(LiftContext& context,
                                              types::TypeId type,
                                              ValueView value,
                                              uint64_t address);

} // namespace isoline::component::canonical
