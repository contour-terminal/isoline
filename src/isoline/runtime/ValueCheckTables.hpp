// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>

#include <isoline/binary/Types.hpp>
#include <isoline/meta/EnumRows.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/validate/Subtyping.hpp>

// The tables checkValues() reads (runtime/ValueCheck.cpp), a header of their own so that the reflection
// checks reach them (meta/EnumTables.def). Installed with isoline_core's headers, as every header the
// module surface includes is, and C++23 like each of them.

namespace isoline::runtime
{

/// What a non-null reference's address must name in the store, and so how it is checked.
enum class Referent : uint8_t
{
    Nothing,   ///< A null reference names nothing: the type must admit null, in the null's hierarchy.
    Host,      ///< A host object, whose address is the embedder's: any is accepted.
    Function,  ///< A function, which must exist in the store.
    Exception, ///< An exception, which must be live in the store (Store::isLiveException).
    Object,  ///< A struct or an array, which must be an object of that composite kind in the store's GC heap
             ///< (Store::objectTypeAt()).
    Unboxed, ///< An i31, whose address is its payload: any of 31 bits is accepted.
};

/// One row of ReferenceTable: a reference kind and its referent.
struct ReferenceRow
{
    RefKind kind;      ///< The reference kind; equal to the row's index.
    Referent referent; ///< What its address names, and so how it is checked.
    /// The composite kind of the object an Object referent's header names; nullopt for every other referent.
    std::optional<binary::CompositeKind> composite;
};

/// Every reference kind, one row per RefKind enumerator in enumerator order: what checkValues()
/// requires of a reference of that kind.
inline constexpr auto ReferenceTable = std::to_array<ReferenceRow>({
    { .kind = RefKind::Null, .referent = Referent::Nothing, .composite = std::nullopt },
    { .kind = RefKind::Func, .referent = Referent::Function, .composite = std::nullopt },
    { .kind = RefKind::Extern, .referent = Referent::Host, .composite = std::nullopt },
    { .kind = RefKind::Exn, .referent = Referent::Exception, .composite = std::nullopt },
    { .kind = RefKind::Struct, .referent = Referent::Object, .composite = binary::CompositeKind::Struct },
    { .kind = RefKind::Array, .referent = Referent::Object, .composite = binary::CompositeKind::Array },
    { .kind = RefKind::I31, .referent = Referent::Unboxed, .composite = std::nullopt },
});

static_assert(meta::firstMisplacedRow<LastRefKind>(ReferenceTable, &ReferenceRow::kind)
                  == meta::NoMisplacedRow,
              "ReferenceTable must hold one row per RefKind, at the index of its enumerator");

/// One legal pairing of a non-null reference's kind with the top of the hierarchy that views it (D2): the
/// heap kind such a reference carries, which decides the hierarchy it is checked in.
struct ViewRow
{
    RefKind kind;                  ///< What the reference refers to.
    binary::AbstractHeapType view; ///< The top of the hierarchy viewing it: its Ref::heap.kind.
};

/// Every legal view, one row each: a GC object or an i31 is viewed by any, or by extern once externalized
/// (extern.convert_any); a host object by extern, or by any once internalized (any.convert_extern); a
/// function and an exception only by their own tops. A non-null reference whose (kind, heap kind) has no row
/// is refused (MismatchKind::Heap).
inline constexpr auto ViewTable = std::to_array<ViewRow>({
    { .kind = RefKind::Struct, .view = binary::AbstractHeapType::Any },
    { .kind = RefKind::Struct, .view = binary::AbstractHeapType::Extern },
    { .kind = RefKind::Array, .view = binary::AbstractHeapType::Any },
    { .kind = RefKind::Array, .view = binary::AbstractHeapType::Extern },
    { .kind = RefKind::I31, .view = binary::AbstractHeapType::Any },
    { .kind = RefKind::I31, .view = binary::AbstractHeapType::Extern },
    { .kind = RefKind::Extern, .view = binary::AbstractHeapType::Extern },
    { .kind = RefKind::Extern, .view = binary::AbstractHeapType::Any },
    { .kind = RefKind::Func, .view = binary::AbstractHeapType::Func },
    { .kind = RefKind::Exn, .view = binary::AbstractHeapType::Exn },
});

/// One row of CastTable: an abstract heap below a top, and a reference kind it accepts when viewed by that
/// top.
struct CastRow
{
    binary::AbstractHeapType heap; ///< An abstract heap of rank HeapRank::Abstract.
    RefKind kind;                  ///< A reference kind the heap accepts.
};

/// What each abstract heap between any and none accepts, one row per (heap, kind) accepted: eq every GC
/// object and i31, struct, array and i31 their own kind. An internalized host object is any's alone.
inline constexpr auto CastTable = std::to_array<CastRow>({
    { .heap = binary::AbstractHeapType::Eq, .kind = RefKind::Struct },
    { .heap = binary::AbstractHeapType::Eq, .kind = RefKind::Array },
    { .heap = binary::AbstractHeapType::Eq, .kind = RefKind::I31 },
    { .heap = binary::AbstractHeapType::Struct, .kind = RefKind::Struct },
    { .heap = binary::AbstractHeapType::Array, .kind = RefKind::Array },
    { .heap = binary::AbstractHeapType::I31, .kind = RefKind::I31 },
});

/// @p reference as every engine stores it: a null as its hierarchy's bottom (nullReference()), and anything
/// else with the top of the hierarchy viewing it as its heap (D2, ViewTable), type index 0, since a non-null
/// reference's heap depends only on its view. What a host's reference becomes in a table slot
/// (Store::slotOf()): a non-null one naming a heap below its top is stored with that top, and one naming a
/// concrete heap with its kind's first view.
/// @param reference Any reference.
/// @param kinds What a concrete heap of a null @p reference names.
/// @return Its stored form; a reference of no RefKind as it is.
template <CompositeKindLookup Kinds>
[[nodiscard]] constexpr Ref storedFormOf(Ref const& reference, Kinds const& kinds) noexcept
{
    if (static_cast<std::size_t>(reference.kind) >= ReferenceTable.size())
        return reference;
    if (reference.kind == RefKind::Null)
        return nullReference(reference.heap, kinds);
    auto view = reference.heap.kind;
    if (view == binary::AbstractHeapType::Concrete)
    {
        auto const row = std::ranges::find(ViewTable, reference.kind, &ViewRow::kind);
        if (row != ViewTable.end())
            view = row->view;
    }
    else if (view != binary::AbstractHeapType::Bot
             && static_cast<std::size_t>(view) < validate::HeapTable.size())
        view = validate::topOf(view);
    return Ref { .kind = reference.kind,
                 .heap = binary::HeapType { .kind = view, .typeIndex = 0 },
                 .address = reference.address };
}

/// Which non-null references of its hierarchy a heap of some rank accepts.
enum class Acceptance : uint8_t
{
    None,          ///< None: the bottom holds no reference but null, and bot belongs to no hierarchy.
    All,           ///< Every one: the top.
    ByCast,        ///< Those whose kind CastTable lists for the heap: eq, struct, array and i31.
    ByDefinedType, ///< A function's or a GC object's, when its TypeId (the function's, or the one the
                   ///< object's header names) is the heap's or declared below it (Store::isTypeSubtype()).
};

/// One row of RankTable: a heap's rank, and the non-null references it accepts.
struct RankRow
{
    validate::HeapRank rank; ///< The rank; equal to the row's index.
    Acceptance acceptance;   ///< The non-null references a heap of that rank accepts.
};

/// Every HeapRank, one row per enumerator in enumerator order.
inline constexpr auto RankTable = std::to_array<RankRow>({
    { .rank = validate::HeapRank::Top, .acceptance = Acceptance::All },
    { .rank = validate::HeapRank::Abstract, .acceptance = Acceptance::ByCast },
    { .rank = validate::HeapRank::Defined, .acceptance = Acceptance::ByDefinedType },
    { .rank = validate::HeapRank::Bottom, .acceptance = Acceptance::None },
    { .rank = validate::HeapRank::BelowAll, .acceptance = Acceptance::None },
});

static_assert(meta::firstMisplacedRow<validate::LastHeapRank>(RankTable, &RankRow::rank)
                  == meta::NoMisplacedRow,
              "RankTable must hold one row per HeapRank, at the index of its enumerator");

} // namespace isoline::runtime
