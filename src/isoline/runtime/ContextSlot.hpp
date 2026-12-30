// SPDX-License-Identifier: Apache-2.0
#pragma once
// What `canon context.get` and `canon context.set` do, as every engine sees it: which of a component thread's
// context slots an access reads or writes, and how wide (docs/interpreter.md, "Calls"). Standard-library only
// and in isoline_identity's header set, as the cache, which links no engine, keys code by a list of them.

#include <cstddef>
#include <cstdint>

namespace isoline::runtime
{

/// How many context slots a component thread has, each of 64 bits.
inline constexpr auto ContextSlotCount = std::size_t { 2 };

/// Whether an access reads a slot or writes it.
enum class ContextSlotDirection : uint8_t
{
    Get, ///< `context.get`: () -> (t).
    Set, ///< `context.set`: (t) -> ().
};

/// The last ContextSlotDirection enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastContextSlotDirection = ContextSlotDirection::Set;

/// The core type an access carries.
enum class ContextSlotWidth : uint8_t
{
    Bits32, ///< i32: a get reads the slot's low half, a set clears its high half.
    Bits64, ///< i64: the whole slot.
};

/// The last ContextSlotWidth enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastContextSlotWidth = ContextSlotWidth::Bits64;

/// One access of a context slot: what a function made by makeContextSlotFunction() (HostCall.hpp) does.
struct ContextSlotAccess
{
    ContextSlotDirection direction; ///< Whether it reads or writes.
    ContextSlotWidth width;         ///< Its core type.
    uint8_t slot;                   ///< The slot, below ContextSlotCount.

    bool operator==(ContextSlotAccess const&) const = default;
};

/// A module's function import that every instance binds to one context access. A list of them is ascending by
/// function, without repeats.
struct ContextSlotImport
{
    uint32_t function;        ///< The import's index in the module's function index space.
    ContextSlotAccess access; ///< What it is bound to.

    bool operator==(ContextSlotImport const&) const = default;
};

} // namespace isoline::runtime
