// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Assert.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>

#include <isoline/binary/Types.hpp>
#include <isoline/meta/EnumRows.hpp>
#include <isoline/validate/ValidationError.hpp>

namespace isoline::validate
{

/// Where an abstract heap type stands in its hierarchy.
enum class HeapRank : uint8_t
{
    Top,      ///< The hierarchy's top: every heap of the hierarchy is a subtype of it.
    Abstract, ///< An abstract heap between the top and the bottom: GC's eq, i31, struct and array.
    Defined,  ///< A concrete type: below its composite kind's heap, and its declared supertypes.
    Bottom,   ///< The hierarchy's bottom: a subtype of every heap of the hierarchy.
    BelowAll, ///< Below every hierarchy (bot): a subtype of every heap of every hierarchy.
};

/// The last HeapRank enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastHeapRank = HeapRank::BelowAll;

/// One row of HeapTable: an abstract heap type, the top and the bottom of its hierarchy, its rank there,
/// and the heap directly above it.
struct HeapRow
{
    binary::AbstractHeapType kind;  ///< The heap type; equal to the row's index.
    binary::AbstractHeapType top;   ///< The top of the hierarchy it belongs to; Concrete's is its own kind's.
    HeapRank rank;                  ///< Where it stands in that hierarchy.
    binary::AbstractHeapType above; ///< The heap directly above it; a top, bot and Concrete name themselves.
    binary::AbstractHeapType bottom; ///< The bottom of its hierarchy: what every engine stores its null as.
};

/// The heap hierarchies, one row per AbstractHeapType in enumerator order: func with the concrete
/// function types beneath it and nofunc at the bottom; extern over noextern; exn over noexn; any over eq,
/// eq over i31, struct and array, the concrete struct and array types beneath those two, and none at the
/// bottom; and bot beneath them all, which belongs to none and is its own row's top and bottom.
///
/// A heap is a subtype of another of its own hierarchy when it is the bottom, or when the other lies on
/// the walk up from it through `above` to the top. A concrete type belongs to the hierarchy its
/// composite kind names and walks up from that kind's heap (CompositeTopTable); two concrete types are
/// subtypes when one is the other or declared below it (ITypeContext). A bottom's `above` is its top,
/// never walked, as a bottom is decided by its rank. Concrete's bottom is its composite kind's:
/// the bottom column of the row of the heap CompositeTopTable names for that kind, which is where
/// runtime::bottomOf() reads it; Concrete's own bottom cell names a function type's only to fill the column.
inline constexpr auto HeapTable = std::to_array<HeapRow>({
    { .kind = binary::AbstractHeapType::Func,
      .top = binary::AbstractHeapType::Func,
      .rank = HeapRank::Top,
      .above = binary::AbstractHeapType::Func,
      .bottom = binary::AbstractHeapType::NoFunc },
    { .kind = binary::AbstractHeapType::Extern,
      .top = binary::AbstractHeapType::Extern,
      .rank = HeapRank::Top,
      .above = binary::AbstractHeapType::Extern,
      .bottom = binary::AbstractHeapType::NoExtern },
    { .kind = binary::AbstractHeapType::Exn,
      .top = binary::AbstractHeapType::Exn,
      .rank = HeapRank::Top,
      .above = binary::AbstractHeapType::Exn,
      .bottom = binary::AbstractHeapType::NoExn },
    { .kind = binary::AbstractHeapType::NoFunc,
      .top = binary::AbstractHeapType::Func,
      .rank = HeapRank::Bottom,
      .above = binary::AbstractHeapType::Func,
      .bottom = binary::AbstractHeapType::NoFunc },
    { .kind = binary::AbstractHeapType::NoExtern,
      .top = binary::AbstractHeapType::Extern,
      .rank = HeapRank::Bottom,
      .above = binary::AbstractHeapType::Extern,
      .bottom = binary::AbstractHeapType::NoExtern },
    { .kind = binary::AbstractHeapType::NoExn,
      .top = binary::AbstractHeapType::Exn,
      .rank = HeapRank::Bottom,
      .above = binary::AbstractHeapType::Exn,
      .bottom = binary::AbstractHeapType::NoExn },
    { .kind = binary::AbstractHeapType::Bot,
      .top = binary::AbstractHeapType::Bot,
      .rank = HeapRank::BelowAll,
      .above = binary::AbstractHeapType::Bot,
      .bottom = binary::AbstractHeapType::Bot },
    { .kind = binary::AbstractHeapType::Any,
      .top = binary::AbstractHeapType::Any,
      .rank = HeapRank::Top,
      .above = binary::AbstractHeapType::Any,
      .bottom = binary::AbstractHeapType::None },
    { .kind = binary::AbstractHeapType::Eq,
      .top = binary::AbstractHeapType::Any,
      .rank = HeapRank::Abstract,
      .above = binary::AbstractHeapType::Any,
      .bottom = binary::AbstractHeapType::None },
    { .kind = binary::AbstractHeapType::I31,
      .top = binary::AbstractHeapType::Any,
      .rank = HeapRank::Abstract,
      .above = binary::AbstractHeapType::Eq,
      .bottom = binary::AbstractHeapType::None },
    { .kind = binary::AbstractHeapType::Struct,
      .top = binary::AbstractHeapType::Any,
      .rank = HeapRank::Abstract,
      .above = binary::AbstractHeapType::Eq,
      .bottom = binary::AbstractHeapType::None },
    { .kind = binary::AbstractHeapType::Array,
      .top = binary::AbstractHeapType::Any,
      .rank = HeapRank::Abstract,
      .above = binary::AbstractHeapType::Eq,
      .bottom = binary::AbstractHeapType::None },
    { .kind = binary::AbstractHeapType::None,
      .top = binary::AbstractHeapType::Any,
      .rank = HeapRank::Bottom,
      .above = binary::AbstractHeapType::Any,
      .bottom = binary::AbstractHeapType::None },
    { .kind = binary::AbstractHeapType::Concrete,
      .top = binary::AbstractHeapType::Concrete,
      .rank = HeapRank::Defined,
      .above = binary::AbstractHeapType::Concrete,
      .bottom = binary::AbstractHeapType::NoFunc },
});

static_assert(meta::firstMisplacedRow<binary::LastAbstractHeapType>(HeapTable, &HeapRow::kind)
                  == meta::NoMisplacedRow,
              "HeapTable must hold one row per AbstractHeapType, at the index of its enumerator");

/// Whether every row of @p rows names a bottom of its own hierarchy: a heap whose top is the row's top,
/// ranked Bottom; for bot, which belongs to no hierarchy, bot itself; and for Concrete, whose hierarchy its
/// composite kind decides, some heap ranked Bottom.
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
        if (bottom.rank != HeapRank::Bottom || (row.rank != HeapRank::Defined && bottom.top != row.top))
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

static_assert(
    [] {
        for (auto const& row: HeapTable)
        {
            auto const& above = heapRow(row.above);
            auto const namesItself = row.above == row.kind;
            auto const selfNamed =
                row.rank == HeapRank::Top || row.rank == HeapRank::BelowAll || row.rank == HeapRank::Defined;
            if (namesItself != selfNamed || row.top != heapRow(row.top).top)
                return false;
            if (!namesItself && (above.top != row.top || above.rank == HeapRank::Bottom))
                return false;
        }
        return true;
    }(),
    "every HeapTable row but a top, bot and Concrete lies below a heap of its own hierarchy, never a bottom");

/// One row of CompositeTopTable: a composite kind, and where its concrete types sit among the heaps.
struct CompositeTopRow
{
    binary::CompositeKind kind;    ///< The composite kind; equal to the row's index.
    binary::AbstractHeapType heap; ///< The abstract heap directly above every concrete type of the kind.
    binary::AbstractHeapType top;  ///< The top of the hierarchy they belong to.
};

/// Where each composite kind's concrete types sit, one row per CompositeKind in enumerator order: function
/// types under func, struct types under struct (so eq and any), array types under array (so eq and any).
inline constexpr auto CompositeTopTable = std::to_array<CompositeTopRow>({
    { .kind = binary::CompositeKind::Func,
      .heap = binary::AbstractHeapType::Func,
      .top = binary::AbstractHeapType::Func },
    { .kind = binary::CompositeKind::Struct,
      .heap = binary::AbstractHeapType::Struct,
      .top = binary::AbstractHeapType::Any },
    { .kind = binary::CompositeKind::Array,
      .heap = binary::AbstractHeapType::Array,
      .top = binary::AbstractHeapType::Any },
});

static_assert(meta::firstMisplacedRow<binary::LastCompositeKind>(CompositeTopTable, &CompositeTopRow::kind)
                  == meta::NoMisplacedRow,
              "CompositeTopTable must hold one row per CompositeKind, at the index of its enumerator");

static_assert(
    [] {
        for (auto const& row: CompositeTopTable)
            if (heapRow(row.heap).top != row.top || heapRow(row.heap).rank == HeapRank::Bottom
                || heapRow(row.heap).rank == HeapRank::Defined)
                return false;
        return true;
    }(),
    "every composite kind sits below an abstract heap of the hierarchy it names");

/// The row of CompositeTopTable describing @p kind.
/// @param kind The composite kind.
/// @return Its row.
[[nodiscard]] constexpr CompositeTopRow const& compositeTopRow(binary::CompositeKind kind) noexcept
{
    return CompositeTopTable[static_cast<std::size_t>(kind)];
}

/// What subtyping needs to know of the types concrete type indices name: a module's type section
/// (ModuleTypeContext), or a store's interned types, whose indices are TypeIds.
class ITypeContext
{
  public:
    virtual ~ITypeContext(); ///< Defined in Subtyping.cpp, which anchors the vtable.

    /// The composite kind of the type @p index names.
    /// @param index A concrete type index of this context.
    /// @return Its kind.
    [[nodiscard]] virtual binary::CompositeKind compositeKind(uint32_t index) const noexcept = 0;

    /// Whether the type @p sub names is the type @p super names, or declared below it, transitively.
    /// @param sub A concrete type index of this context.
    /// @param super A concrete type index of this context.
    /// @return Whether a reference to @p sub may stand where one to @p super is required.
    [[nodiscard]] virtual bool isConcreteSubtype(uint32_t sub, uint32_t super) const noexcept = 0;

  protected:
    ITypeContext() = default;
    ITypeContext(ITypeContext const&) = default;
    ITypeContext(ITypeContext&&) = default;
    ITypeContext& operator=(ITypeContext const&) = default;
    ITypeContext& operator=(ITypeContext&&) = default;
};

/// A module's type section as subtyping sees it: two types are equal when their canonical ids are, and
/// a type lies below every type its chain of declared supertypes reaches.
///
/// The chain is walked at most maxSubtypeDepth steps, so a comparison costs O(depth) whatever the
/// module: a deeper chain makes the module invalid (checkSubtypeDeclaration()), and a comparison that
/// meets one before that check reports it answers no, which refuses only a module invalid anyway.
class ModuleTypeContext final: public ITypeContext
{
  public:
    /// Preconditions (checked): @p canonical holds one id per type; a type's supertype, where it has one,
    /// is a type before it, as checkTypeSection() makes sure before it builds one.
    /// @param types The type section.
    /// @param canonical Its canonical ids (binary::canonicalTypeIds()).
    /// @param maxSubtypeDepth The deepest supertype chain the module may declare
    ///                        (binary::DecodeLimits::maxSubtypeDepth); read clamped to
    ///                        binary::MaxSubtypeDepth, as a limit may be lowered, never raised.
    ModuleTypeContext(std::span<binary::SubType const> types,
                      std::span<uint32_t const> canonical,
                      uint32_t maxSubtypeDepth) noexcept;

    /// The type section.
    [[nodiscard]] std::span<binary::SubType const> types() const noexcept { return _types; }

    /// The deepest supertype chain the module may declare.
    [[nodiscard]] uint32_t maxSubtypeDepth() const noexcept { return _maxSubtypeDepth; }

    /// @copydoc ITypeContext::compositeKind
    [[nodiscard]] binary::CompositeKind compositeKind(uint32_t index) const noexcept override;

    /// @copydoc ITypeContext::isConcreteSubtype
    [[nodiscard]] bool isConcreteSubtype(uint32_t sub, uint32_t super) const noexcept override;

  private:
    std::span<binary::SubType const> _types;
    std::span<uint32_t const> _canonical;
    uint32_t _maxSubtypeDepth;
};

/// The top of the hierarchy @p kind belongs to: func, extern, exn or any.
///
/// Precondition (checked): @p kind is neither bot, which belongs to no hierarchy, nor Concrete, whose
/// hierarchy its composite kind decides (topOf(HeapType, ITypeContext const&)).
/// @param kind The abstract heap type.
/// @return The top of its hierarchy.
[[nodiscard]] constexpr binary::AbstractHeapType topOf(binary::AbstractHeapType kind) noexcept
{
    Require(kind != binary::AbstractHeapType::Bot && kind != binary::AbstractHeapType::Concrete);
    return heapRow(kind).top;
}

/// The top of the hierarchy @p heap belongs to, a concrete type's by its composite kind.
///
/// Precondition (checked): @p heap is not bot.
/// @param heap The heap type.
/// @param context What its concrete type index names.
/// @return func, extern, exn or any.
[[nodiscard]] binary::AbstractHeapType topOf(binary::HeapType heap, ITypeContext const& context) noexcept;

/// Whether @p sub matches @p super: numbers and vectors when equal; references when @p sub admits null
/// only if @p super does and its heap is a subtype of @p super's (HeapTable, CompositeTopTable, and
/// @p context for two concrete types).
/// @param sub The type a value has.
/// @param super The type required of it.
/// @param context What their concrete type indices name.
/// @return Whether a value of @p sub may stand where @p super is required.
[[nodiscard]] bool isSubtype(binary::ValueType sub,
                             binary::ValueType super,
                             ITypeContext const& context) noexcept;

/// Whether @p first and @p second are equivalent, each a subtype of the other: of one kind, and references
/// of one nullability and one heap, two concrete heaps each a subtype of the other in @p context.
/// @param first One type.
/// @param second The other.
/// @param context What their concrete type indices name.
/// @return Whether the two are equivalent.
[[nodiscard]] bool isEquivalent(binary::ValueType first,
                                binary::ValueType second,
                                ITypeContext const& context) noexcept;

/// Whether a field or element stored as @p sub may stand where one stored as @p super is read, as
/// valid.ml's match_storagetype decides: two packed types when equal, two value types by subtyping, and a
/// packed type never with a value type.
/// @param sub The storage type a field or element has.
/// @param super The storage type required of it.
/// @param context What their concrete type indices name.
/// @return Whether @p sub matches @p super.
[[nodiscard]] bool isStorageSubtype(binary::StorageType const& sub,
                                    binary::StorageType const& super,
                                    ITypeContext const& context) noexcept;

/// As isSubtype() for two types that name no concrete type, which need no context.
///
/// Precondition (checked): neither names a concrete type.
/// @param sub The type a value has.
/// @param super The type required of it.
/// @return Whether a value of @p sub may stand where @p super is required.
[[nodiscard]] bool isAbstractSubtype(binary::ValueType sub, binary::ValueType super) noexcept;

/// Checks one declared sub type against its supertype, as valid.ml's check_subtype_sub and wasm-tools'
/// check_subtype do: the supertype is not final; the composite kinds are equal; a struct has at least the
/// supertype's fields, each matching the supertype's at its position, an array's element matches the
/// supertype's, where a field matches when the mutabilities are equal and the storage types match, both
/// ways for a mutable field (invariant), one way for an immutable one (covariant); a function type's
/// params are contravariant and its results covariant, as many of each as the supertype's; and the
/// supertype chain is at most @p context's maxSubtypeDepth deep (checkSubtypeDepth(), checked first). A
/// type without a supertype passes. The validator checks every type's depth before any declaration, as a
/// comparison meeting a too-deep chain reads it as a mismatch.
///
/// Preconditions (checked): @p typeIndex is a type of @p context; it lists at most one supertype, and
/// that one before it (MultipleSupertypes and ForwardSupertype are checked first).
/// @param typeIndex The type's index.
/// @param context The module's types.
/// @return Nothing; or FinalSupertype, SubtypeMismatch (both naming the supertype), or
///         SubtypeHierarchyTooDeep.
[[nodiscard]] std::expected<void, ValidationError> checkSubtypeDeclaration(
    uint32_t typeIndex, ModuleTypeContext const& context) noexcept;

/// Checks that the supertype chain above one type is at most @p context's maxSubtypeDepth deep: a type
/// without a supertype is at depth 0, a sub type one deeper than its supertype. O(depth): the walk stops
/// one step past the limit.
///
/// Preconditions (checked): @p typeIndex is a type of @p context; every supertype lies before its sub type.
/// @param typeIndex The type's index.
/// @param context The module's types.
/// @return Nothing, or SubtypeHierarchyTooDeep.
[[nodiscard]] std::expected<void, ValidationError> checkSubtypeDepth(
    uint32_t typeIndex, ModuleTypeContext const& context) noexcept;

/// Whether limits @p actual fit @p required, their current size aside, which may grow before
/// instantiation: the same address type, and no maximum beyond a required one (limits match by
/// subtyping).
/// @param actual The limits of the entity offered.
/// @param required The limits the import requires.
/// @return Whether they fit, the minimum left to the entity's current size.
[[nodiscard]] constexpr bool limitsFitButSize(binary::Limits const& actual,
                                              binary::Limits const& required) noexcept
{
    if (actual.addressType != required.addressType)
        return false;
    return !required.max || (actual.max && *actual.max <= *required.max);
}

/// Whether a memory of type @p actual fits an import requiring @p required, its current size aside: its
/// page size and its sharing exactly (a shared memory never stands for an unshared one, nor the reverse),
/// and its limits.
/// @param actual The type of the memory offered.
/// @param required The type the import requires.
/// @return Whether it fits, the minimum left to the memory's current size.
[[nodiscard]] constexpr bool memoryTypeFitsButSize(binary::MemoryType const& actual,
                                                   binary::MemoryType const& required) noexcept
{
    return actual.pageSizeLog2 == required.pageSizeLog2 && actual.sharing == required.sharing
           && limitsFitButSize(actual.limits, required.limits);
}

} // namespace isoline::validate
