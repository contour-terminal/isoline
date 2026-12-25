// SPDX-License-Identifier: Apache-2.0
#pragma once

// The scope of the C API's enum-table check (EnumTablesCheck.cpp, built as isoline_c_enum_tables_check,
// where the C API is built): isoline_c_static's headers, its private C++ ones included, discovered from
// isoline::c down, against c/EnumTables.def. A translation unit of its own, as the component model's is
// (ComponentEnumTablesScope.hpp), so that the core libraries' check reads no C header.

#include <array>
#include <meta>

/// The registry the check compares discovery with.
#define ISOLINE_ENUM_TABLES_REGISTRY <isoline/c/EnumTables.def>

namespace isoline::meta::reflection
{

/// Where discovery starts.
inline constexpr auto DiscoveryRoot = ^^isoline::c;

/// Every namespace under isoline::c that discovery walks, at any depth, by name, but those
/// ImplicitNamespaces names (anonymous, detail and testing ones). A namespace added there is a row here, or
/// the unclassified check names it.
inline constexpr auto DiscoveredNamespaces = std::to_array<std::meta::info>({
    ^^isoline::c,
});

/// The row templates of the tables that describe a record member by member: the C API has none.
inline constexpr auto LayoutRowTemplates = std::array<std::meta::info, 0> {};

} // namespace isoline::meta::reflection
