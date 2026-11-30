// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include <isoline/binary/Types.hpp>

namespace isoline::binary
{

/// The canonical id of every type of a type section: the index of the type at the same position of the
/// first recursion group equal to its own, groups compared type by type, references into a type's own
/// group by their position in it, references before it by the canonical ids of the types they name.
///
/// A type may name only its own group and the groups before it, so equivalence is structural over an
/// acyclic graph of groups, and the ids are found group by group in one pass: each group's references
/// are rewritten, those before it to ids already known and those into it to marked positions, and the
/// rewritten group is looked up among those seen. The lookup is an ordered map, so the cost is
/// O(n log n) comparisons of groups whatever the guest declares, never a hash table's adversarial worst
/// case; nothing recurses. (P20 Task 3 refines this into iso-recursive canonicalization in the store.)
///
/// Preconditions (checked): @p groups partition @p types (partitionsTypes), fewer than 2^31 of them, and
/// every concrete type index in a type is below its group's end, as validation checks.
/// @param types The type section.
/// @param groups Its recursion groups, in order.
/// @return One id per type, in type order; ids[i] <= i.
[[nodiscard]] std::vector<uint32_t> canonicalTypeIds(std::span<SubType const> types,
                                                     std::span<RecursionGroup const> groups);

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

} // namespace isoline::binary
