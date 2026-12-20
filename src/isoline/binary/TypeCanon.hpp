// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Assert.hpp>

#include <algorithm>
#include <cstdint>
#include <span>
#include <vector>

#include <isoline/binary/Types.hpp>

namespace isoline::binary
{

/// The mark a reference into its own recursion group carries in group form, above its position in the
/// group. No type section and no store holds 2^31 types, so neither a type index nor a TypeId has it.
inline constexpr auto IntraGroupReferenceMark = uint32_t { 1 } << 31;

/// A reference into its own recursion group, in group form.
///
/// Precondition (checked): @p position is below IntraGroupReferenceMark.
/// @param position The referenced type's position in the group.
/// @return The marked position.
[[nodiscard]] constexpr uint32_t intraGroupReference(uint32_t position) noexcept
{
    Require(position < IntraGroupReferenceMark);
    return IntraGroupReferenceMark | position;
}

/// Orders recursion groups in group form lexicographically, type by type, counting every two types it
/// compares: the measure the O(log n) group lookups of canonicalTypeIds() and the store are stated in.
/// Transparent, so a group is looked up from a span without copying it.
struct GroupOrder
{
    using is_transparent = void; // NOLINT(readability-identifier-naming): std::map looks it up so.

    uint64_t* comparisons; ///< Incremented for every two types compared; never null.

    /// Whether @p left orders before @p right.
    /// @param left A group, in group form.
    /// @param right Another.
    /// @return Whether @p left is lexicographically less.
    [[nodiscard]] bool operator()(std::span<SubType const> left, std::span<SubType const> right) const
    {
        return std::ranges::lexicographical_compare(left, right, [this](SubType const& a, SubType const& b) {
            ++*comparisons;
            return a < b;
        });
    }
};

/// The types of recursion group @p group of @p types in group form: every reference into the group
/// rewritten to intraGroupReference() of its position, every reference before it to @p outside of it.
/// Two groups are equal iso-recursively exactly when their group forms are, provided @p outside maps
/// every type to its canonical identity.
///
/// Preconditions (checked): @p group lies within @p types, and no type of it names a type past its end,
/// as validation checks.
/// @param types The type section.
/// @param group One of its recursion groups.
/// @param outside Maps a type index before the group to the id that stands for it.
/// @return The group's types, in order, rewritten.
template <typename Map>
[[nodiscard]] std::vector<SubType> groupForm(std::span<SubType const> types,
                                             RecursionGroup const& group,
                                             Map const& outside)
{
    Require(group.first <= types.size() && group.count <= types.size() - group.first);
    auto const end = group.first + group.count;
    auto const rewrite = [&](uint32_t referenced) -> uint32_t {
        Require(referenced < end);
        return referenced < group.first ? outside(referenced) : intraGroupReference(referenced - group.first);
    };
    auto form = std::vector<SubType> {};
    form.reserve(group.count);
    for (auto const& type: types.subspan(group.first, group.count))
        form.push_back(mapTypeIndices(type, rewrite));
    return form;
}

/// The types of a recursion group in group form (groupForm()) with every reference into the group
/// resolved to @p first plus its position: the group as it stands at ids @p first onwards.
///
/// Precondition (checked): every reference into the group is to a position within it.
/// @param form The group, in group form.
/// @param first The id of the group's first type.
/// @return The group's types, in order, every reference an id.
[[nodiscard]] std::vector<SubType> resolveGroupForm(std::span<SubType const> form, uint32_t first);

/// The canonical id of every type of a type section, iso-recursively: the index of the type at the same
/// position of the first recursion group equal to its own, groups compared type by type in group form
/// (groupForm()), references into a type's own group by their position in it, references before it by
/// the canonical ids of the types they name. So finality, the supertype and a type's position in its
/// group all distinguish, as the spec's type equivalence requires.
///
/// A type may name only its own group and the groups before it, so equivalence is structural over an
/// acyclic graph of groups, and the ids are found group by group in one pass. The lookup of whole groups
/// is an ordered map, so the cost is O(n log n) comparisons of types whatever the guest declares, never
/// a hash table's adversarial worst case; nothing recurses on the input.
///
/// Preconditions (checked): @p groups partition @p types (partitionsTypes), fewer than 2^31 of them, and
/// every concrete type index in a type is below its group's end, as validation checks.
/// @param types The type section.
/// @param groups Its recursion groups, in order.
/// @return One id per type, in type order; ids[i] <= i.
[[nodiscard]] std::vector<uint32_t> canonicalTypeIds(std::span<SubType const> types,
                                                     std::span<RecursionGroup const> groups);

/// As canonicalTypeIds(types, groups), counting every comparison of two types its lookups make: the
/// measure its O(n log n) bound is stated in.
/// @param types The type section.
/// @param groups Its recursion groups, in order.
/// @param comparisons Incremented once for every two types compared.
/// @return One id per type, in type order.
[[nodiscard]] std::vector<uint32_t> canonicalTypeIds(std::span<SubType const> types,
                                                     std::span<RecursionGroup const> groups,
                                                     uint64_t& comparisons);

/// The canonical ids of the types of several type sections in one space, as canonicalTypeIds() finds
/// them for one: the sections are read as one section of their types and groups in order, each concrete
/// type index of a section shifted by the number of types before that section. Types of two modules are
/// thus equivalent exactly when their ids are equal, which is how core import matching compares types
/// across modules (validate::TypeMatcher). It costs what canonicalTypeIds() costs for the sections' types
/// together, O(n log n) comparisons and memory linear in them, and copies no section.
///
/// Preconditions (checked): each section's groups partition its types, fewer than 2^31 types in all, and
/// every concrete type index in a type is below its group's end.
/// @param sections The type sections, in the order their ids are counted.
/// @return One id per type, the sections' types in order; an id is the position of the type at the same
///         position of the first group, counted across the sections, that is equal to its own.
[[nodiscard]] std::vector<uint32_t> jointCanonicalTypeIds(std::span<TypeSection const> sections);

/// As jointCanonicalTypeIds(sections), counting every comparison of two types its lookups make.
/// @param sections The type sections, in the order their ids are counted.
/// @param comparisons Incremented once for every two types compared.
/// @return One id per type, the sections' types in order.
[[nodiscard]] std::vector<uint32_t> jointCanonicalTypeIds(std::span<TypeSection const> sections,
                                                          uint64_t& comparisons);

} // namespace isoline::binary
