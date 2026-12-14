// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <type_traits>

#include <isoline/runtime/DispatchRows.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::runtime
{

class Store;

/// Where a RefSlot's fields lie, for generated code, which reads and writes them at fixed offsets.
struct RefSlotLayout
{
    std::size_t size;       ///< sizeof(RefSlot).
    std::size_t wordOffset; ///< The offset of the reference's word, eight bytes.
    std::size_t rowOffset;  ///< The offset of its function's dispatch row, one pointer.
};

/// A table element as tables hold it: the reference's word (wordOf()), and the dispatch row of the function
/// it names, so that a call through the table reaches the row without computing it from the word.
///
/// The row is the word's duplicate, and a call jumps through it, so only a store makes a slot
/// (Store::slotOf()), which gives a function's reference its own row in that store's rows and every other
/// reference none; generated code makes one only in storeRef, which computes the row the same way, its
/// address clamped. Anything else copies the slots a store made, which carry their rows with them.
class RefSlot
{
  public:
    /// The reference the slot holds.
    /// @return It, in its stored form.
    [[nodiscard]] constexpr Ref ref() const noexcept { return refOf(_word); }

    /// The reference's word.
    /// @return kind | heap.kind << 8 | address << 32.
    [[nodiscard]] constexpr uint64_t word() const noexcept { return _word; }

    /// The dispatch row of the function the reference names.
    /// @return The row, in the rows of the store that made the slot; null for a null or a non-function
    ///         reference, and for every reference of a store without rows.
    [[nodiscard]] constexpr FunctionDispatch const* row() const noexcept { return _row; }

    /// Where the fields lie (RefSlotLayout).
    /// @return The layout on this host.
    [[nodiscard]] static constexpr RefSlotLayout layout() noexcept;

    bool operator==(RefSlot const&) const = default;

  private:
    friend class Store;

    /// @param word The reference's word.
    /// @param row Its function's dispatch row, or null.
    constexpr RefSlot(uint64_t word, FunctionDispatch const* row) noexcept: _word { word }, _row { row } {}

    uint64_t _word;               ///< The reference's word.
    FunctionDispatch const* _row; ///< Its function's dispatch row, or null.
};

constexpr RefSlotLayout RefSlot::layout() noexcept
{
    return RefSlotLayout { .size = sizeof(RefSlot),
                           .wordOffset = offsetof(RefSlot, _word),
                           .rowOffset = offsetof(RefSlot, _row) };
}

static_assert(
    std::is_standard_layout_v<RefSlot> && std::is_trivially_copyable_v<RefSlot>,
    "generated code reads a slot's fields at offsets, which only a standard-layout, trivially copyable "
    "type has");
static_assert(RefSlot::layout().wordOffset == 0 && RefSlot::layout().rowOffset == sizeof(uint64_t));
static_assert(sizeof(void const*) != 8 || sizeof(RefSlot) == 16, "a slot is two words on a 64-bit host");

} // namespace isoline::runtime
