// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <ranges>
#include <string_view>
#include <variant>
#include <vector>

#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/canonical/Values.hpp>

namespace isoline::component::runtime
{

using canonical::Ownership;
using canonical::ResourceTypeIndex;
using canonical::Trap;

/// A task, as a borrow handle names the call it was lent to (definitions.py's borrow_scope): a serial
/// TaskTable hands out, never reused, so a handle naming a task that has ended names no task at all.
struct TaskId
{
    uint64_t value = 0; ///< The serial; 0 names no task.

    /// Ids compare by their serial.
    auto operator<=>(TaskId const&) const = default;
};

/// A handle lent to a call in progress, by where it is: its instance and index. A lent handle cannot be
/// removed (LendOutstanding), so the pair names it until the call returns, however its table grows.
struct Lender
{
    uint32_t componentInstance = 0; ///< The instance whose table holds it.
    uint32_t handleIndex = 0;       ///< Its index there.

    /// Two lenders are equal when their members are.
    bool operator==(Lender const&) const = default;
};

/// A handle table's slot that holds nothing: never allocated past, or freed.
struct FreeSlot
{
    /// Free slots are all alike.
    bool operator==(FreeSlot const&) const = default;
};

/// A resource handle (definitions.py's ResourceHandle): which resource, whether it owns it, the call a
/// borrow was lent to, and how many calls in progress borrow it from here.
struct ResourceHandle
{
    ResourceTypeIndex type {};            ///< Its runtime resource type.
    uint64_t rep = 0;                     ///< The resource's representation: an i32's or an i64's bits.
    Ownership ownership = Ownership::Own; ///< Whether it owns the resource.
    TaskId borrowScope {};                ///< For a borrow, the task it was lent to; else none.
    uint32_t lendCount = 0;               ///< The calls in progress it is lent to (num_lends).

    /// Two handles are equal when every member is.
    bool operator==(ResourceHandle const&) const = default;
};

class Waitable;
class WaitableSet;

/// Which waitable a WaitableEntry holds (definitions.py's Waitable subclasses): a subtask, or one end of
/// a stream or a future. Each built-in names the kind it expects, and traps WrongHandleType on another.
enum class WaitableKind : uint8_t
{
    Subtask,
    ReadableStream,
    WritableStream,
    ReadableFuture,
    WritableFuture,
};

/// A waitable's handle: its kind, and the waitable, which the handle does not own: the store's WaitableStore
/// owns a subtask, its EndTable (Streams.hpp) an end of a stream or a future.
struct WaitableEntry
{
    WaitableKind kind = WaitableKind::Subtask; ///< Which waitable it is.
    Waitable* waitable = nullptr;              ///< It; its owner outlives the handle.

    /// Two entries are equal when they name the same waitable as the same kind.
    bool operator==(WaitableEntry const&) const = default;
};

/// A waitable set's handle.
struct WaitableSetEntry
{
    WaitableSet* set = nullptr; ///< It; owned by the store's WaitableStore.

    /// Two entries are equal when they name the same set.
    bool operator==(WaitableSetEntry const&) const = default;
};

/// What a handle table's slot holds (D8). Later P12 tasks append ErrorContext.
using HandleEntry = std::variant<FreeSlot, ResourceHandle, WaitableEntry, WaitableSetEntry>;

/// How a trap names each kind of HandleEntry, one row per alternative, in alternative order; a
/// WaitableEntry is named by its kind instead (WaitableKindWords).
inline constexpr auto HandleKindWords =
    std::to_array<std::string_view>({ "free slot", "resource", "waitable", "waitable set" });

static_assert(HandleKindWords.size() == std::variant_size_v<HandleEntry>,
              "HandleKindWords must hold one row per HandleEntry alternative");

/// How a trap names each WaitableKind, one row per enumerator, in enumerator order.
inline constexpr auto WaitableKindWords = std::to_array<std::string_view>({
    "subtask",
    "readable stream end",
    "writable stream end",
    "readable future end",
    "writable future end",
});

static_assert(WaitableKindWords.size() == static_cast<std::size_t>(WaitableKind::WritableFuture) + 1,
              "WaitableKindWords must hold one row per WaitableKind");

/// How a trap names what @p entry holds.
/// @param entry A handle table's entry.
/// @return Its WaitableKindWords row for a waitable, else its HandleKindWords row.
[[nodiscard]] std::string_view handleKindWords(HandleEntry const& entry) noexcept;

/// The trap of a handle of another kind than the one an operation expects (WrongHandleType).
/// @param index The guest's handle index.
/// @param expected How the kind expected reads, as HandleKindWords and WaitableKindWords word it.
/// @param found The entry at @p index.
/// @return The trap, naming both kinds.
/// @throws std::bad_alloc When its message cannot be stored.
[[nodiscard]] Trap wrongHandleKind(uint32_t index, std::string_view expected, HandleEntry const& found);

/// The greatest index one handle table hands out (definitions.py's Table.MAX_LENGTH, which an add()
/// past traps): an index fits 28 bits, so P12 packs it beside a 4-bit state.
inline constexpr auto HandleTableMaxLength = (uint32_t { 1 } << 28U) - 1;

/// The slots of a table's first chunk; each further chunk holds twice its predecessor's.
inline constexpr auto HandleTableFirstChunkLength = uint32_t { 64 };

/// The handle slots of a store, every handle table's together (ComponentLimits::maxHandles), plus the
/// handles lent to the calls in progress (Subtask::addLender()).
///
/// A table charges a slot when it grows and keeps it, freed or not, until it is destroyed: a freed
/// slot is the table's to reuse (LIFO, as definitions.py's free list), so the store's tables together
/// hold at most the limit's slots, however handles move between them. A table's memory follows its
/// charged slots, not equal to them: chunks double, so it holds up to about twice its charged slots,
/// and its first chunk's 64 slots once it has a handle at all (uncharged), plus a 4-byte free-list entry
/// per freed slot. Not thread-safe: one store runs one call at a time.
class HandleBudget
{
  public:
    /// A budget holding nothing.
    /// @param limit The most slots and lends it holds at once.
    explicit HandleBudget(uint32_t limit) noexcept: _limit { limit } {}

    HandleBudget(HandleBudget const&) = delete;
    HandleBudget& operator=(HandleBudget const&) = delete;
    HandleBudget(HandleBudget&&) = delete;
    HandleBudget& operator=(HandleBudget&&) = delete;
    ~HandleBudget() = default;

    /// Charges one slot or lend.
    /// @return Nothing, or the Handles trap when the budget is at its limit; a refused charge changes
    ///         nothing.
    /// @throws std::bad_alloc When the trap's message cannot be stored.
    [[nodiscard]] std::expected<void, Trap> charge();

    /// Releases slots or lends charged before.
    /// @param count At most what is used (checked).
    void release(uint32_t count) noexcept;

    /// The slots and lends charged and not released.
    /// @return The count.
    [[nodiscard]] uint32_t used() const noexcept { return _used; }

    /// The most slots and lends the budget holds.
    /// @return The limit it was made with.
    [[nodiscard]] uint32_t limit() const noexcept { return _limit; }

  private:
    uint32_t _limit;
    uint32_t _used = 0;
};

/// The most host bytes @p tables handle tables take that share a budget of @p handles slots: per table its
/// first chunk, and per slot charged two in the chunks, which double, and the free list's entry, thrice while
/// that grows. What the handles name is not in it.
/// @param handles The budget's limit.
/// @param tables The tables that hold a handle: at most the store's component instances.
/// @return The bytes.
[[nodiscard]] constexpr uint64_t handleTableBytesBound(uint32_t handles, uint32_t tables) noexcept
{
    auto const used = std::min(handles, tables);
    return (uint64_t { used } * HandleTableFirstChunkLength * sizeof(HandleEntry))
           + (uint64_t { handles } * ((2 * sizeof(HandleEntry)) + (3 * sizeof(uint32_t))));
}

/// One component instance's handle table (definitions.py's Table): slot 0 is never a handle; a new
/// handle takes the slot freed last (a LIFO free list), else a new slot at the end. Indices are what the
/// guest sees, so they follow definitions.py exactly.
///
/// Entries live in chunks that never move: chunk k holds HandleTableFirstChunkLength << k slots, so an
/// entry's address is stable across add(). Still, nothing holds an entry across an add(): a reference
/// get() returns is for the one operation at hand, and anything kept names a handle by (instance,
/// index) (Lender). Every slot the table grows by is charged to the store's HandleBudget, and released
/// when the table is destroyed.
class HandleTable
{
  public:
    /// An empty table: one slot, 0, which is never a handle and costs nothing.
    /// @param budget The store's budget; it outlives the table.
    /// @param maxIndex The greatest index it hands out: HandleTableMaxLength, or less (checked) for a
    ///        test that reaches it.
    explicit HandleTable(HandleBudget& budget, uint32_t maxIndex = HandleTableMaxLength) noexcept;

    HandleTable(HandleTable const&) = delete;
    HandleTable& operator=(HandleTable const&) = delete;
    HandleTable(HandleTable&&) = delete;
    HandleTable& operator=(HandleTable&&) = delete;
    /// Releases every slot the table charged.
    ~HandleTable();

    /// Adds @p entry: at the slot freed last, else at a new slot past the end.
    /// @param entry A handle (checked: not a FreeSlot).
    /// @return Its index, never 0; or Handles when a new slot's index would pass the table's greatest,
    ///         or its slot the store's budget. A refused add changes nothing.
    /// @throws std::bad_alloc When a new chunk cannot be allocated; the table is unchanged.
    [[nodiscard]] std::expected<uint32_t, Trap> add(HandleEntry entry);

    /// The handle at @p index, for the operation at hand only: never kept across an add().
    /// @param index A guest's handle index.
    /// @return It; or UnknownHandle for 0, an index past the end, or a free slot.
    /// @throws std::bad_alloc When the trap's message cannot be stored.
    [[nodiscard]] std::expected<std::reference_wrapper<HandleEntry>, Trap> get(uint32_t index);

    /// Removes the handle at @p index, freeing its slot for the next add().
    /// @param index A guest's handle index.
    /// @return The handle it held; or UnknownHandle as get() reports it, the table unchanged.
    /// @throws std::bad_alloc When the free list cannot grow; the table is unchanged.
    [[nodiscard]] std::expected<HandleEntry, Trap> remove(uint32_t index);

    /// The table's slots, slot 0 and free slots included.
    /// @return The length definitions.py's array would have.
    [[nodiscard]] uint32_t length() const noexcept { return _length; }

    /// Ends every lend of its handles, releasing the lends' charges: what a locked-down store does before it
    /// destroys the subtasks they were lent to, none of which may deliver its resolution afterwards
    /// (Subtask::deliverResolve()).
    void endLends() noexcept;

    /// Empties the table, releasing every slot it charged (its lends were ended: endLends()): what a
    /// locked-down store does with its handles once its threads unwound
    /// (ComponentStore::unwindIfLockedDown()). It holds no handle afterwards and may grow again; whatever its
    /// handles named is the caller's to have released.
    void clear() noexcept;

    /// Calls @p visit with each slot's index and entry, free slots included, in index order: for a
    /// store's teardown, which runs no guest code.
    /// @param visit Called as visit(uint32_t index, HandleEntry&); it must not add to the table.
    template <typename Visit>
    void forEachSlot(Visit visit)
    {
        for (auto const index: std::views::iota(uint32_t { 1 }, _length))
            visit(index, slot(index));
    }

  private:
    /// The chunks index HandleTableMaxLength needs: chunks 0 to 22 hold 64 x (2^23 - 1) slots, past 2^28.
    static constexpr auto ChunkCount = std::size_t { 23 };

    /// The slot @p index (checked: below the length).
    [[nodiscard]] HandleEntry& slot(uint32_t index) noexcept;

    HandleBudget* _budget;
    uint32_t _maxIndex;
    uint32_t _length = 1;
    /// The chunks, each sized once when the table first grows into it and never resized after, so its
    /// entries never move.
    std::array<std::vector<HandleEntry>, ChunkCount> _chunks {};
    std::vector<uint32_t> _free {};
};

} // namespace isoline::component::runtime
