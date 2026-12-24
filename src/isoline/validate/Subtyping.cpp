// SPDX-License-Identifier: Apache-2.0
#include <isoline/validate/Subtyping.hpp>

#include <core/Assert.hpp>

#include <algorithm>
#include <cstdint>
#include <expected>
#include <optional>
#include <ranges>
#include <span>
#include <variant>

#include <isoline/binary/DecodeLimits.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/validate/ValidationError.hpp>

namespace isoline::validate
{

namespace
{
    using binary::AbstractHeapType;
    using binary::CompositeKind;
    using binary::HeapType;
    using binary::ValueKind;
    using binary::ValueType;

    /// Whether the walk up from @p from through HeapTable's `above` reaches @p target, @p from included.
    /// @param from An abstract heap that is no bottom.
    /// @param target The heap looked for.
    /// @return Whether @p target lies on the way from @p from to its top.
    [[nodiscard]] bool reachesUpward(AbstractHeapType from, AbstractHeapType target) noexcept
    {
        auto current = from;
        while (current != target)
        {
            auto const& row = heapRow(current);
            if (row.above == current)
                return false;
            current = row.above;
        }
        return true;
    }

    /// The type context a concrete heap is read through: @p context, which a caller naming a concrete heap
    /// names.
    /// @return The context @p context points to.
    [[nodiscard]] ITypeContext const& typeContextOf(ITypeContext const* context) noexcept
    {
        ISOLINE_PRECONDITION(context != nullptr);
        return *context;
    }

    /// Whether heap @p sub is a subtype of heap @p super, which belong to the same hierarchy.
    [[nodiscard]] bool isHeapSubtype(HeapType const& sub,
                                     HeapType const& super,
                                     ITypeContext const* context) noexcept
    {
        auto const& subRow = heapRow(sub.kind);
        if (subRow.rank == HeapRank::BelowAll)
            return true;
        // Every concrete heap is read through typeContextOf(): a caller without a context names none.
        auto const types = [context]() noexcept -> ITypeContext const& {
            return typeContextOf(context);
        };
        auto const topOfHeap = [&types](HeapType const& heap) noexcept {
            if (heap.kind != AbstractHeapType::Concrete)
                return topOf(heap.kind);
            return compositeTopRow(types().compositeKind(heap.typeIndex)).top;
        };
        if (heapRow(super.kind).rank == HeapRank::BelowAll || topOfHeap(sub) != topOfHeap(super))
            return false;
        if (subRow.rank == HeapRank::Bottom)
            return true;
        if (sub.kind != AbstractHeapType::Concrete)
            return reachesUpward(sub.kind, super.kind);
        if (super.kind == AbstractHeapType::Concrete)
            return types().isConcreteSubtype(sub.typeIndex, super.typeIndex);
        return reachesUpward(compositeTopRow(types().compositeKind(sub.typeIndex)).heap, super.kind);
    }

    /// Whether @p sub matches @p super, a concrete type index read through @p context (never null when one
    /// is named).
    [[nodiscard]] bool isValueSubtype(ValueType const& sub,
                                      ValueType const& super,
                                      ITypeContext const* context) noexcept
    {
        if (sub.kind != ValueKind::Ref || super.kind != ValueKind::Ref)
            return sub.kind == super.kind;
        if (sub.nullable == binary::Nullable::Yes && super.nullable == binary::Nullable::No)
            return false;
        return isHeapSubtype(sub.heap, super.heap, context);
    }

    /// Whether field @p sub matches field @p super: equal mutabilities, the storage types matching one
    /// way for an immutable field and both ways for a mutable one, which may be written through either.
    [[nodiscard]] bool fieldMatches(binary::FieldType const& sub,
                                    binary::FieldType const& super,
                                    ITypeContext const& context) noexcept
    {
        if (sub.mutability != super.mutability || !isStorageSubtype(sub.storage, super.storage, context))
            return false;
        return sub.mutability == binary::Mutability::Const
               || isStorageSubtype(super.storage, sub.storage, context);
    }

    /// Whether function type @p sub matches @p super: contravariant params, covariant results.
    [[nodiscard]] bool functionMatches(binary::FuncType const& sub,
                                       binary::FuncType const& super,
                                       ITypeContext const& context) noexcept
    {
        auto const below = [&](ValueType const& lower, ValueType const& upper) {
            return isSubtype(lower, upper, context);
        };
        auto const above = [&](ValueType const& upper, ValueType const& lower) {
            return isSubtype(lower, upper, context);
        };
        return std::ranges::equal(sub.params, super.params, above)
               && std::ranges::equal(sub.results, super.results, below);
    }

    /// Whether a struct of @p subFields matches one of @p superFields: a prefix of it matches field by field.
    [[nodiscard]] bool structMatches(std::span<binary::FieldType const> subFields,
                                     std::span<binary::FieldType const> superFields,
                                     ITypeContext const& context) noexcept
    {
        auto const fieldsMatch = [&](binary::FieldType const& subField, binary::FieldType const& superField) {
            return fieldMatches(subField, superField, context);
        };
        return subFields.size() >= superFields.size()
               && std::ranges::equal(subFields.first(superFields.size()), superFields, fieldsMatch);
    }

    /// Whether composite type @p sub matches @p super, as valid.ml's match_comptype decides.
    [[nodiscard]] bool compositeMatches(binary::CompositeType const& sub,
                                        binary::CompositeType const& super,
                                        ITypeContext const& context) noexcept
    {
        if (binary::compositeKindOf(sub) != binary::compositeKindOf(super))
            return false;
        switch (binary::compositeKindOf(sub))
        {
            case CompositeKind::Func:
                return functionMatches(
                    std::get<binary::FuncType>(sub), std::get<binary::FuncType>(super), context);
            case CompositeKind::Struct:
                return structMatches(std::get<binary::StructType>(sub).fields,
                                     std::get<binary::StructType>(super).fields,
                                     context);
            case CompositeKind::Array: break; // below the switch, so that every kind is a case
        }
        return fieldMatches(
            std::get<binary::ArrayType>(sub).element, std::get<binary::ArrayType>(super).element, context);
    }

    /// A module-level error of the type section.
    [[nodiscard]] std::unexpected<ValidationError> typeError(ValidationErrorCode code,
                                                             std::optional<uint32_t> subject) noexcept
    {
        return std::unexpected { ValidationError { code, NoFunction, NoInstruction, subject } };
    }

    /// A sub type declaration's error, naming the sub type and the supertype it declares.
    [[nodiscard]] std::unexpected<ValidationError> declarationError(ValidationErrorCode code,
                                                                    uint32_t subtype,
                                                                    uint32_t supertype) noexcept
    {
        return std::unexpected { ValidationError {
            code, NoFunction, NoInstruction, subtype, std::nullopt, std::nullopt, supertype } };
    }
} // namespace

ITypeContext::~ITypeContext() = default;

ModuleTypeContext::ModuleTypeContext(std::span<binary::SubType const> types,
                                     std::span<uint32_t const> canonical,
                                     uint32_t maxSubtypeDepth) noexcept:
    _types { types },
    _canonical { canonical },
    _maxSubtypeDepth { std::min(maxSubtypeDepth, binary::MaxSubtypeDepth) }
{
    ISOLINE_PRECONDITION(canonical.size() == types.size());
}

binary::CompositeKind ModuleTypeContext::compositeKind(uint32_t index) const noexcept
{
    ISOLINE_PRECONDITION(index < _types.size());
    return binary::compositeKindOf(_types[index].composite);
}

bool ModuleTypeContext::isConcreteSubtype(uint32_t sub, uint32_t super) const noexcept
{
    ISOLINE_PRECONDITION(sub < _types.size() && super < _types.size());
    auto const target = _canonical[super];
    auto current = sub;
    // The type itself, then at most maxSubtypeDepth supertypes; each lies before the one naming it.
    for ([[maybe_unused]] auto const step:
         std::views::iota(uint64_t { 0 }, uint64_t { _maxSubtypeDepth } + 1))
    {
        if (_canonical[current] == target)
            return true;
        auto const& supertype = _types[current].supertype;
        if (!supertype)
            return false;
        ISOLINE_INVARIANT(*supertype < current);
        current = *supertype;
    }
    return false;
}

binary::AbstractHeapType topOf(binary::HeapType heap, ITypeContext const& context) noexcept
{
    if (heap.kind == AbstractHeapType::Concrete)
        return compositeTopRow(context.compositeKind(heap.typeIndex)).top;
    return topOf(heap.kind);
}

bool isSubtype(ValueType sub, ValueType super, ITypeContext const& context) noexcept
{
    return isValueSubtype(sub, super, &context);
}

bool isEquivalent(ValueType first, ValueType second, ITypeContext const& context) noexcept
{
    if (first.kind != second.kind)
        return false;
    if (first.kind != ValueKind::Ref)
        return true;
    if (first.nullable != second.nullable || first.heap.kind != second.heap.kind)
        return false;
    return first.heap.kind != AbstractHeapType::Concrete
           || (context.isConcreteSubtype(first.heap.typeIndex, second.heap.typeIndex)
               && context.isConcreteSubtype(second.heap.typeIndex, first.heap.typeIndex));
}

bool isStorageSubtype(binary::StorageType const& sub,
                      binary::StorageType const& super,
                      ITypeContext const& context) noexcept
{
    if (sub.packed != binary::PackedType::None || super.packed != binary::PackedType::None)
        return sub.packed == super.packed;
    return isSubtype(sub.value, super.value, context);
}

bool isAbstractSubtype(ValueType sub, ValueType super) noexcept
{
    ISOLINE_PRECONDITION(!binary::isConcreteRef(sub) && !binary::isConcreteRef(super));
    return isValueSubtype(sub, super, nullptr);
}

std::expected<void, ValidationError> checkSubtypeDepth(uint32_t typeIndex,
                                                       ModuleTypeContext const& context) noexcept
{
    auto const types = context.types();
    ISOLINE_PRECONDITION(typeIndex < types.size());
    // Walk the chain above it, at most one step past the limit.
    auto depth = uint64_t { 0 };
    auto current = typeIndex;
    while (types[current].supertype && depth <= context.maxSubtypeDepth())
    {
        ISOLINE_INVARIANT(*types[current].supertype < current);
        current = *types[current].supertype;
        ++depth;
    }
    if (depth > context.maxSubtypeDepth())
        return typeError(ValidationErrorCode::SubtypeHierarchyTooDeep, std::nullopt);
    return {};
}

std::expected<void, ValidationError> checkSubtypeDeclaration(uint32_t typeIndex,
                                                             ModuleTypeContext const& context) noexcept
{
    auto const types = context.types();
    ISOLINE_PRECONDITION(typeIndex < types.size());
    auto const& type = types[typeIndex];
    ISOLINE_PRECONDITION(type.furtherSupertypes.empty());
    if (!type.supertype)
        return {};
    auto const supertypeIndex = *type.supertype;
    ISOLINE_PRECONDITION(supertypeIndex < typeIndex);
    if (auto const depth = checkSubtypeDepth(typeIndex, context); !depth)
        return depth;
    auto const& supertype = types[supertypeIndex];
    if (supertype.finality == binary::Finality::Final)
        return declarationError(ValidationErrorCode::FinalSupertype, typeIndex, supertypeIndex);
    if (!compositeMatches(type.composite, supertype.composite, context))
        return declarationError(ValidationErrorCode::SubtypeMismatch, typeIndex, supertypeIndex);
    return {};
}

} // namespace isoline::validate
