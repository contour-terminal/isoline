// SPDX-License-Identifier: Apache-2.0
#include <isoline/validate/TypeMatching.hpp>

#include <core/Assert.hpp>

#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include <isoline/binary/Module.hpp>
#include <isoline/binary/TypeCanon.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::validate
{

CoreExternType externTypeOf(binary::Import const& import)
{
    return CoreExternType { .kind = import.kind,
                            .typeIndex = import.typeIndex,
                            .table = import.table,
                            .memory = import.memory,
                            .global = import.global };
}

bool limitsMatch(binary::Limits const& sub, binary::Limits const& super) noexcept
{
    if (sub.addressType != super.addressType || sub.min < super.min)
        return false;
    return !super.max || (sub.max && *sub.max <= *super.max);
}

bool memoryTypeMatches(binary::MemoryType const& sub, binary::MemoryType const& super) noexcept
{
    return sub.pageSizeLog2 == super.pageSizeLog2 && sub.sharing == super.sharing
           && limitsMatch(sub.limits, super.limits);
}

bool tableTypeMatches(binary::TableType const& sub,
                      binary::TableType const& super,
                      ITypeContext const& context) noexcept
{
    return isEquivalent(sub.element, super.element, context) && limitsMatch(sub.limits, super.limits);
}

bool globalTypeMatches(binary::GlobalType const& sub,
                       binary::GlobalType const& super,
                       ITypeContext const& context) noexcept
{
    if (sub.mutability != super.mutability)
        return false;
    if (super.mutability == binary::Mutability::Var)
        return isEquivalent(sub.type, super.type, context);
    return isSubtype(sub.type, super.type, context);
}

TypeMatcher::TypeMatcher(binary::TypeSection sub, binary::TypeSection super):
    _subCount { sub.types.size() },
    _ids { binary::jointCanonicalTypeIds(std::array { sub, super }) },
    _supertypes {},
    _kinds {}
{
    _supertypes.reserve(_ids.size());
    _kinds.reserve(_ids.size());
    for (auto const& section: { sub, super })
    {
        auto const sectionStart = static_cast<uint32_t>(_supertypes.size());
        for (auto const& type: section.types)
        {
            auto const index = static_cast<uint32_t>(_supertypes.size()) - sectionStart;
            Require(!type.supertype || *type.supertype < index); // a validated module's supertype precedes
            _supertypes.push_back(type.supertype ? sectionStart + *type.supertype : NoSupertype);
            _kinds.push_back(binary::compositeKindOf(type.composite));
        }
    }
}

bool TypeMatcher::matches(uint32_t sub, uint32_t super) const
{
    Require(sub < _subCount);
    return isConcreteSubtype(sub, superIndex(super));
}

uint32_t TypeMatcher::superIndex(uint32_t index) const
{
    Require(index < _ids.size() - _subCount);
    return static_cast<uint32_t>(_subCount + index);
}

binary::ValueType TypeMatcher::superSide(binary::ValueType type) const
{
    if (binary::isConcreteRef(type))
        type.heap.typeIndex = superIndex(type.heap.typeIndex);
    return type;
}

binary::CompositeKind TypeMatcher::compositeKind(uint32_t index) const noexcept
{
    ISOLINE_PRECONDITION(index < _kinds.size());
    return _kinds[index];
}

bool TypeMatcher::isConcreteSubtype(uint32_t sub, uint32_t super) const noexcept
{
    ISOLINE_PRECONDITION(sub < _ids.size() && super < _ids.size());
    auto const target = _ids[super];
    // The type itself, then its supertypes; each lies before the one naming it, so the walk ends.
    for (auto current = sub; current != NoSupertype; current = _supertypes[current])
        if (_ids[current] == target)
            return true;
    return false;
}

bool TypeMatcher::matchesExtern(CoreExternType const& sub, CoreExternType const& super) const
{
    if (sub.kind != super.kind)
        return false;
    static_assert(binary::ExternKindCount == 5, "a new extern kind needs its matching rule here");
    if (sub.kind == binary::ExternKind::Func)
        return matches(sub.typeIndex, super.typeIndex);
    if (sub.kind == binary::ExternKind::Table)
        return tableTypeMatches(
            sub.table,
            binary::TableType { .element = superSide(super.table.element), .limits = super.table.limits },
            *this);
    if (sub.kind == binary::ExternKind::Memory)
        return memoryTypeMatches(sub.memory, super.memory);
    if (sub.kind == binary::ExternKind::Global)
        return globalTypeMatches(sub.global,
                                 binary::GlobalType { .type = superSide(super.global.type),
                                                      .mutability = super.global.mutability },
                                 *this);
    // A tag's type matches only an equivalent one: an exception's payload is read by the tag's type.
    Require(sub.typeIndex < _subCount);
    auto const required = superIndex(super.typeIndex);
    return isConcreteSubtype(sub.typeIndex, required) && isConcreteSubtype(required, sub.typeIndex);
}

bool matches(binary::TypeSection a, uint32_t sub, binary::TypeSection b, uint32_t super)
{
    return TypeMatcher { a, b }.matches(sub, super);
}

bool matchesExtern(binary::TypeSection a,
                   CoreExternType const& sub,
                   binary::TypeSection b,
                   CoreExternType const& super)
{
    return TypeMatcher { a, b }.matchesExtern(sub, super);
}

} // namespace isoline::validate
