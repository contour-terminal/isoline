// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

#include <isoline/dwarf/Attribute.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Error.hpp>

// What several readers of variables and types ask an entry. An answer that cannot be read is none.

namespace isoline::symbols::detail
{

/// The longest name that is read or written, in bytes.
inline constexpr auto LongestName = uint64_t { 16 } << 10U;

/// An attribute of an entry, or else of the entry it completes: a definition leaves out what the declaration
/// it names (DW_AT_specification) says, and a copy of an inlined function what its origin does
/// (DW_AT_abstract_origin).
/// @param entry The entry.
/// @param name The attribute.
/// @return The first one on the way; nothing where none has it, where one cannot be read, and beyond
///         Limits::referenceChain.
[[nodiscard]] std::optional<dwarf::Attribute> attributeOf(dwarf::Entry const& entry, dwarf::At name);

/// The declaration that an entry completes, directly or through others.
/// @param entry The entry.
/// @return The last one on the way: the entry itself where it completes none.
[[nodiscard]] dwarf::Entry declarationOf(dwarf::Entry const& entry);

/// Whether an entry has a flag, by itself.
/// @param entry The entry.
/// @param name The attribute.
/// @return true where it is there and set.
[[nodiscard]] bool hasFlag(dwarf::Entry const& entry, dwarf::At name);

/// A number an entry gives itself.
/// @param entry The entry.
/// @param name The attribute.
/// @return The number; nothing for none, a negative one, and one that only an expression tells.
[[nodiscard]] std::optional<uint64_t> numberOf(dwarf::Entry const& entry, dwarf::At name);

/// The name an entry gives itself.
/// @param entry The entry.
/// @param name The attribute: a name of another kind, such as the linker's.
/// @return A view into its section; empty for none, and for one longer than LongestName.
[[nodiscard]] std::string_view nameOf(dwarf::Entry const& entry, dwarf::At name = dwarf::At::Name);

/// Whether the name of a type is made of something that has none: a namespace, a type or a lambda.
/// @param name The name.
/// @return true if so. Such a name may be that of another type in another unit.
[[nodiscard]] bool isOfNameless(std::string_view name) noexcept;

/// The type of a variable, member or parameter, or what a type leads to.
/// @param entry The entry; what it completes counts, as for attributeOf().
/// @return The entry of the type; nothing for `void`, which has none. Or why it cannot be read.
[[nodiscard]] dwarf::Expected<std::optional<dwarf::Entry>> typeOf(dwarf::Entry const& entry);

/// How many elements a dimension of an array has.
/// @param subrange Its entry, DW_TAG_subrange_type.
/// @return Their count; nothing for one without a bound, or with a bound that the program computes.
[[nodiscard]] std::optional<uint64_t> elementCountOf(dwarf::Entry const& subrange);

} // namespace isoline::symbols::detail
