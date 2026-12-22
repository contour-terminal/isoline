// SPDX-License-Identifier: Apache-2.0
#pragma once

// The scope of the WASI host's enum-table check (EnumTablesCheck.cpp, built as
// isoline_wasi_enum_tables_check): its libraries' headers, discovered from isoline::wasi down, against
// wasi/EnumTables.def. A translation unit of its own, as the component model's is
// (ComponentEnumTablesScope.hpp).

#include <array>
#include <meta>

/// The registry the check compares discovery with.
#define ISOLINE_ENUM_TABLES_REGISTRY <isoline/wasi/EnumTables.def>

namespace isoline::meta::reflection
{

/// Where discovery starts.
inline constexpr auto DiscoveryRoot = ^^isoline::wasi;

/// Every namespace under isoline::wasi that discovery walks, at any depth, by name, but those
/// ImplicitNamespaces names (anonymous, detail and testing ones, and the generated bindings). A namespace
/// added there is a row here, or the unclassified check names it.
inline constexpr auto DiscoveredNamespaces = std::to_array<std::meta::info>({
    ^^isoline::wasi,
    ^^isoline::wasi::cli,
    ^^isoline::wasi::clocks,
    ^^isoline::wasi::compat,
    ^^isoline::wasi::filesystem,
    ^^isoline::wasi::http,
    ^^isoline::wasi::policy,
    ^^isoline::wasi::random,
    ^^isoline::wasi::sockets,
});

/// The row templates of the tables that describe a record member by member: there are none here.
inline constexpr auto LayoutRowTemplates = std::array<std::meta::info, 0> {};

} // namespace isoline::meta::reflection
