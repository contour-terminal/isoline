// SPDX-License-Identifier: Apache-2.0
#pragma once
// What `canon context.get` and `canon context.set` do, as every engine sees it: which of a component thread's
// context slots an access reads or writes, and how wide (docs/interpreter.md, "Calls").

#include <cstddef>
#include <cstdint>

#include <isoline/binary/Types.hpp>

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

/// The core type an access carries.
enum class ContextSlotWidth : uint8_t
{
    Bits32, ///< i32: a get reads the slot's low half, a set clears its high half.
    Bits64, ///< i64: the whole slot.
};

/// One access of a context slot: what a function made by makeContextSlotFunction() (HostCall.hpp) does.
struct ContextSlotAccess
{
    ContextSlotDirection direction; ///< Whether it reads or writes.
    ContextSlotWidth width;         ///< Its core type.
    uint8_t slot;                   ///< The slot, below ContextSlotCount.

    bool operator==(ContextSlotAccess const&) const = default;
};

/// The type of a function that makes @p access.
/// @param access What it reads or writes.
/// @return () -> (t) for a get, (t) -> () for a set, t being the access's core type.
[[nodiscard]] inline binary::FuncType contextSlotType(ContextSlotAccess access)
{
    auto const carried = access.width == ContextSlotWidth::Bits64 ? binary::I64 : binary::I32;
    if (access.direction == ContextSlotDirection::Get)
        return binary::FuncType { .params = {}, .results = { carried } };
    return binary::FuncType { .params = { carried }, .results = {} };
}

/// A module's function import that every instance binds to one context access. A list of them is ascending by
/// function, without repeats.
struct ContextSlotImport
{
    uint32_t function;        ///< The import's index in the module's function index space.
    ContextSlotAccess access; ///< What it is bound to.

    bool operator==(ContextSlotImport const&) const = default;
};

} // namespace isoline::runtime
