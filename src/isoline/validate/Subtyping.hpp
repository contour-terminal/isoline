// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Assert.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include <isoline/binary/Types.hpp>
#include <isoline/meta/EnumRows.hpp>

namespace isoline::validate
{

/// Where an abstract heap type stands in its hierarchy.
enum class HeapRank : uint8_t
{
    Top,      ///< The hierarchy's top: every heap of the hierarchy is a subtype of it.
    Abstract, ///< An abstract heap between the top and the bottom: GC's eq, i31, struct and array.
    Defined,  ///< A concrete type: a subtype of the top, and of an equivalent concrete type.
    Bottom,   ///< The hierarchy's bottom: a subtype of every heap of the hierarchy.
    BelowAll, ///< Below every hierarchy (bot): a subtype of every heap of every hierarchy.
};

/// The last HeapRank enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastHeapRank = HeapRank::BelowAll;

/// One row of HeapTable: an abstract heap type, the top and the bottom of its hierarchy, and its rank there.
struct HeapRow
{
    binary::AbstractHeapType kind;   ///< The heap type; equal to the row's index.
    binary::AbstractHeapType top;    ///< The top of the hierarchy it belongs to.
    HeapRank rank;                   ///< Where it stands in that hierarchy.
    binary::AbstractHeapType bottom; ///< The bottom of its hierarchy: what every engine stores its null as.
};

/// The heap hierarchies, one row per AbstractHeapType in enumerator order: func with the concrete
/// (function) types beneath it and nofunc at the bottom, extern over noextern, exn over noexn, any
/// over GC's abstract heaps and none; and bot beneath them all, which belongs to none and is its own
/// row's top and bottom. A concrete type's bottom is its composite kind's, a function's: no other kind
/// of type is ranked yet. A heap is a subtype of another of its own hierarchy when they are equal, the other is
/// the top, or it is the bottom; two concrete types when they are equivalent; bot of every heap.
/// Which abstract heap of any lies below which (i31, struct and array below eq) is not a row yet: an
/// abstract heap's supertypes are itself and any, and its subtypes itself, none and bot. Every concrete
/// type sits under func here, struct and array types too, which the validator keeps from mattering by
/// refusing a value type that names one outside the type section as unsupported; P20 Task 4 gives
/// concrete types their hierarchy by composite kind and removes that refusal.
inline constexpr auto HeapTable = std::to_array<HeapRow>({
    { .kind = binary::AbstractHeapType::Func,
      .top = binary::AbstractHeapType::Func,
      .rank = HeapRank::Top,
      .bottom = binary::AbstractHeapType::NoFunc },
    { .kind = binary::AbstractHeapType::Extern,
      .top = binary::AbstractHeapType::Extern,
      .rank = HeapRank::Top,
      .bottom = binary::AbstractHeapType::NoExtern },
    { .kind = binary::AbstractHeapType::Exn,
      .top = binary::AbstractHeapType::Exn,
      .rank = HeapRank::Top,
      .bottom = binary::AbstractHeapType::NoExn },
    { .kind = binary::AbstractHeapType::NoFunc,
      .top = binary::AbstractHeapType::Func,
      .rank = HeapRank::Bottom,
      .bottom = binary::AbstractHeapType::NoFunc },
    { .kind = binary::AbstractHeapType::NoExtern,
      .top = binary::AbstractHeapType::Extern,
      .rank = HeapRank::Bottom,
      .bottom = binary::AbstractHeapType::NoExtern },
    { .kind = binary::AbstractHeapType::NoExn,
      .top = binary::AbstractHeapType::Exn,
      .rank = HeapRank::Bottom,
      .bottom = binary::AbstractHeapType::NoExn },
    { .kind = binary::AbstractHeapType::Bot,
      .top = binary::AbstractHeapType::Bot,
      .rank = HeapRank::BelowAll,
      .bottom = binary::AbstractHeapType::Bot },
    { .kind = binary::AbstractHeapType::Any,
      .top = binary::AbstractHeapType::Any,
      .rank = HeapRank::Top,
      .bottom = binary::AbstractHeapType::None },
    { .kind = binary::AbstractHeapType::Eq,
      .top = binary::AbstractHeapType::Any,
      .rank = HeapRank::Abstract,
      .bottom = binary::AbstractHeapType::None },
    { .kind = binary::AbstractHeapType::I31,
      .top = binary::AbstractHeapType::Any,
      .rank = HeapRank::Abstract,
      .bottom = binary::AbstractHeapType::None },
    { .kind = binary::AbstractHeapType::Struct,
      .top = binary::AbstractHeapType::Any,
      .rank = HeapRank::Abstract,
      .bottom = binary::AbstractHeapType::None },
    { .kind = binary::AbstractHeapType::Array,
      .top = binary::AbstractHeapType::Any,
      .rank = HeapRank::Abstract,
      .bottom = binary::AbstractHeapType::None },
    { .kind = binary::AbstractHeapType::None,
      .top = binary::AbstractHeapType::Any,
      .rank = HeapRank::Bottom,
      .bottom = binary::AbstractHeapType::None },
    { .kind = binary::AbstractHeapType::Concrete,
      .top = binary::AbstractHeapType::Func,
      .rank = HeapRank::Defined,
      .bottom = binary::AbstractHeapType::NoFunc },
});

static_assert(meta::firstMisplacedRow<binary::LastAbstractHeapType>(HeapTable, &HeapRow::kind)
                  == meta::NoMisplacedRow,
              "HeapTable must hold one row per AbstractHeapType, at the index of its enumerator");

/// Whether every row of @p rows names a bottom of its own hierarchy: a heap whose top is the row's top,
/// ranked Bottom, or for bot, which belongs to no hierarchy, bot itself.
/// @param rows The table.
/// @return Whether every bottom is one.
template <std::size_t Count>
[[nodiscard]] consteval bool bottomsAreBottoms(std::array<HeapRow, Count> const& rows) noexcept
{
    for (auto const& row: rows)
    {
        if (row.rank == HeapRank::BelowAll)
        {
            if (row.bottom != row.kind)
                return false;
            continue;
        }
        auto const& bottom = rows[static_cast<std::size_t>(row.bottom)];
        if (bottom.top != row.top || bottom.rank != HeapRank::Bottom)
            return false;
    }
    return true;
}

static_assert(bottomsAreBottoms(HeapTable),
              "every HeapTable row's bottom must be ranked Bottom in the row's own hierarchy (bot its own)");

/// The row of HeapTable describing @p kind.
/// @param kind The abstract heap type.
/// @return Its row.
[[nodiscard]] constexpr HeapRow const& heapRow(binary::AbstractHeapType kind) noexcept
{
    return HeapTable[static_cast<std::size_t>(kind)];
}

/// The top of the hierarchy @p kind belongs to: func, extern, exn or any.
///
/// Precondition (checked): @p kind is not bot, which belongs to no hierarchy.
/// @param kind The abstract heap type.
/// @return The top of its hierarchy.
[[nodiscard]] constexpr binary::AbstractHeapType topOf(binary::AbstractHeapType kind) noexcept
{
    Require(kind != binary::AbstractHeapType::Bot);
    return heapRow(kind).top;
}

/// Whether @p sub is a subtype of @p super, the two concrete types of a pair compared by
/// @p equivalent(sub's type index, super's type index): numbers and vectors when equal; references when
/// @p sub admits null only if @p super does and its heap is a subtype of @p super's (HeapTable). Without
/// GC no concrete type declares a supertype, so two are related only when equivalent. The rule
/// isSubtype() applies within a module, isStoreSubtype() in a store, and TypeMatcher across two modules.
/// @param sub The type a value has.
/// @param super The type required of it.
/// @param equivalent Whether a concrete type of @p sub's indices and one of @p super's are equivalent.
/// @return Whether a value of @p sub may stand where @p super is required.
template <typename Equivalent>
[[nodiscard]] bool isSubtypeWith(binary::ValueType const& sub,
                                 binary::ValueType const& super,
                                 Equivalent const& equivalent)
{
    if (sub.kind != binary::ValueKind::Ref || super.kind != binary::ValueKind::Ref)
        return sub.kind == super.kind;
    if (sub.nullable == binary::Nullable::Yes && super.nullable == binary::Nullable::No)
        return false;
    auto const& subRow = heapRow(sub.heap.kind);
    auto const& superRow = heapRow(super.heap.kind);
    if (subRow.rank == HeapRank::BelowAll)
        return true;
    if (subRow.top != superRow.top)
        return false;
    if (sub.heap.kind == binary::AbstractHeapType::Concrete
        && super.heap.kind == binary::AbstractHeapType::Concrete)
        return equivalent(sub.heap.typeIndex, super.heap.typeIndex);
    return sub.heap.kind == super.heap.kind || superRow.rank == HeapRank::Top
           || subRow.rank == HeapRank::Bottom;
}

/// Whether @p first and @p second are equivalent, each a subtype of the other: of one kind, and
/// references of one nullability and one heap, two concrete heaps compared by
/// @p equivalent(first's type index, second's type index).
/// @param first One type.
/// @param second The other.
/// @param equivalent Whether a concrete type of @p first's indices and one of @p second's are equivalent.
/// @return Whether the two are equivalent.
template <typename Equivalent>
[[nodiscard]] bool isEquivalentWith(binary::ValueType const& first,
                                    binary::ValueType const& second,
                                    Equivalent const& equivalent)
{
    if (first.kind != second.kind)
        return false;
    if (first.kind != binary::ValueKind::Ref)
        return true;
    if (first.nullable != second.nullable || first.heap.kind != second.heap.kind)
        return false;
    return first.heap.kind != binary::AbstractHeapType::Concrete
           || equivalent(first.heap.typeIndex, second.heap.typeIndex);
}

/// Whether @p sub matches @p super in a module: numbers and vectors when equal; references when
/// @p sub admits null only if @p super does and its heap is a subtype of @p super's (HeapTable),
/// two concrete types when their canonical ids are equal (no declared subtypes without GC).
///
/// Precondition (checked): every concrete type index is below @p canonical's size.
/// @param sub The type a value has.
/// @param super The type required of it.
/// @param canonical The module's canonical type ids (binary::canonicalTypeIds).
/// @return Whether a value of @p sub may stand where @p super is required.
[[nodiscard]] bool isSubtype(binary::ValueType sub,
                             binary::ValueType super,
                             std::span<uint32_t const> canonical) noexcept;

/// Whether @p sub matches @p super in the store, where every concrete type index is a TypeId, the
/// same for equal types: as isSubtype(), with concrete types compared by their ids.
/// @param sub The type a value has, in store form.
/// @param super The type required of it, in store form.
/// @return Whether a value of @p sub may stand where @p super is required.
[[nodiscard]] bool isStoreSubtype(binary::ValueType sub, binary::ValueType super) noexcept;

} // namespace isoline::validate
