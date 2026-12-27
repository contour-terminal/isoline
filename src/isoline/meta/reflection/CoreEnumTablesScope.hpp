// SPDX-License-Identifier: Apache-2.0
#pragma once

// The scope of the core libraries' enum-table check (EnumTablesCheck.cpp, built as
// isoline_enum_tables_check): isoline_core's, isoline_text's, isoline_dwarf's, isoline_json's,
// isoline_symbols', isoline_dap's and isoline_cli's headers, discovered from isoline down, against
// meta/EnumTables.def. The component model's are another translation unit's (ComponentEnumTablesScope.hpp),
// as are the C API's (CEnumTablesScope.hpp).

#include <array>
#include <cstddef>
#include <meta>
#include <optional>
#include <type_traits>

#include <isoline/compiler/ContextLayout.hpp>

/// The registry the check compares discovery with.
#define ISOLINE_ENUM_TABLES_REGISTRY <isoline/meta/EnumTables.def>

namespace isoline::meta::reflection
{

/// Where discovery starts.
inline constexpr auto DiscoveryRoot = ^^isoline;

/// Every namespace under isoline that discovery walks, at any depth, by name, but those
/// ImplicitNamespaces names (anonymous and detail ones). A namespace added under isoline is a row here, or
/// the unclassified check names it.
inline constexpr auto DiscoveredNamespaces = std::to_array<std::meta::info>({
    ^^isoline,
    ^^isoline::api,
    ^^isoline::api::engines,
    ^^isoline::binary,
    ^^isoline::binary::detail::proposal,
    ^^isoline::cache,
    ^^isoline::cli,
    ^^isoline::compiler,
    ^^isoline::compiler::arm64,
    ^^isoline::compiler::arm64::emitters,
    ^^isoline::compiler::arm64::expansionRows,
    ^^isoline::compiler::arm64::expansionVariants,
    ^^isoline::compiler::arm64::frameRows,
    ^^isoline::compiler::arm64::requirements,
    ^^isoline::compiler::arm64::routineRows,
    ^^isoline::compiler::arm64::stepRows,
    ^^isoline::compiler::intermediate,
    ^^isoline::compiler::machine,
    ^^isoline::compiler::machine::contract,
    ^^isoline::compiler::machine::expansion,
    ^^isoline::compiler::machine::meaning,
    ^^isoline::compiler::machine::stubWords,
    ^^isoline::compiler::optimization,
    ^^isoline::compiler::registerallocation,
    ^^isoline::compiler::translation,
    ^^isoline::compiler::x86_64,
    ^^isoline::compiler::x86_64::emitters,
    ^^isoline::compiler::x86_64::evexColumns,
    ^^isoline::compiler::x86_64::evexSpelling,
    ^^isoline::compiler::x86_64::expansionRows,
    ^^isoline::compiler::x86_64::frameRows,
    ^^isoline::compiler::x86_64::requirements,
    ^^isoline::compiler::x86_64::routineRows,
    ^^isoline::compiler::x86_64::rowSteps,
    ^^isoline::compiler::x86_64::sequences,
    ^^isoline::compiler::x86_64::shuffleRequirements,
    ^^isoline::compiler::x86_64::shuffleTemplates,
    ^^isoline::compiler::x86_64::stepRows,
    ^^isoline::config,
    ^^isoline::dap,
    ^^isoline::dap::members,
    ^^isoline::debug,
    ^^isoline::dwarf,
    ^^isoline::execution,
    ^^isoline::fiber,
    ^^isoline::garbagecollection,
    ^^isoline::interpreter,
    ^^isoline::interpreter::aggregates,
    ^^isoline::interpreter::configured,
    ^^isoline::json,
    ^^isoline::numerics,
    ^^isoline::object,
    ^^isoline::platform,
    ^^isoline::reference,
    ^^isoline::runtime,
    ^^isoline::runtime::typed,
    ^^isoline::symbols,
    ^^isoline::text,
    ^^isoline::validate,
});

/// The row templates of the tables that describe a record member by member: each such table discovery finds
/// is an ISOLINE_LAYOUT_TABLE row.
inline constexpr auto LayoutRowTemplates = std::to_array<std::meta::info>({ ^^compiler::ContextLayoutRow });

/// How many members the layout tables' C++23 check counts in @p Record (compiler::memberCount()), which
/// layoutProblem() cross-checks with reflection's count.
/// @return The count; std::nullopt for a record that is no aggregate, which brace initialization cannot
/// count.
template <typename Record>
[[nodiscard]] consteval std::optional<std::size_t> countedMembers()
{
    if constexpr (std::is_aggregate_v<Record>)
        return compiler::memberCount<Record>();
    else
        return std::nullopt;
}

} // namespace isoline::meta::reflection
