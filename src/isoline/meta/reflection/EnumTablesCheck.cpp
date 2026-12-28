// SPDX-License-Identifier: Apache-2.0
//
// The exhaustive checks of Isoline's enum tables, where reflection takes the native path: every row of a
// registry holds what it claims, every enum-first table discovery finds is a row there, and every namespace
// under the discovery root is one discovery walks. Compile-only: the translation unit defines nothing, and
// nothing links it. It is built once per scope (ISOLINE_ENUM_TABLES_SCOPE, a header naming the root, its
// namespaces and the registry: src/isoline/CMakeLists.txt's isolineEnumTablesChecks), each against an
// umbrella CMake generates of that scope's libraries' header sets and private headers
// (isoline_add_reflection_check), so that no one translation unit reflects over every layer.

#include <array>
#include <cstddef>
#include <cstdint>
#include <meta>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include <isoline/meta/EnumRows.hpp>
#include <isoline/meta/reflection/EnumReflection.hpp>
#include <isoline/meta/reflection/EnumTablesUmbrella.hpp>
#include <isoline/meta/reflection/RowReflection.hpp>
#include ISOLINE_ENUM_TABLES_SCOPE

namespace isoline::meta::reflection
{

namespace
{
    /// What a registry row claims, as discovery compares it.
    enum class RowKind : uint8_t
    {
        Indexed,      ///< ISOLINE_ENUM_TABLE.
        Sized,        ///< ISOLINE_SIZED_TABLE.
        Prefix,       ///< ISOLINE_PREFIX_TABLE.
        Keyed,        ///< ISOLINE_KEYED_TABLE.
        LastConstant, ///< ISOLINE_LAST_ENUMERATOR.
    };

    /// One registry row, as discovery compares it; a reflection a row kind has none of is null.
    struct RegistryRow
    {
        RowKind kind;          ///< What the row claims.
        std::meta::info table; ///< The table.
        std::meta::info key;   ///< The member an indexed table is keyed by.
        std::meta::info last;  ///< The Last the row checks.
    };

#define ISOLINE_ENUM_TABLE(Table, Last, member) { RowKind::Indexed, ^^Table, ^^member, ^^Last },
#define ISOLINE_SIZED_TABLE(Table, Last) \
    { RowKind::Sized,                    \
      ^^Table,                           \
      {                                  \
      },                                 \
      ^^Last },
#define ISOLINE_PREFIX_TABLE(Table, Last, reason) \
    { RowKind::Prefix,                            \
      ^^Table,                                    \
      {                                           \
      },                                          \
      ^^Last },
#define ISOLINE_KEYED_TABLE(Table, reason) \
    { RowKind::Keyed,                      \
      ^^Table,                             \
      {                                    \
      },                                   \
      {} },
#define ISOLINE_LAST_ENUMERATOR(Last, reason) { RowKind::LastConstant, {}, {}, ^^Last },
#define ISOLINE_SOURCE_LOCAL_TABLE(file, Table, reason)
#define ISOLINE_LAYOUT_TABLE(Record, Table)
#define ISOLINE_VARIANT_TABLE(Table, Variant, alternative, firstAlternative)
    /// The registry's rows, but those of the tables reflection cannot reach.
    constexpr auto RegistryRows = std::to_array<RegistryRow>({
#include ISOLINE_ENUM_TABLES_REGISTRY
    });
#undef ISOLINE_ENUM_TABLE
#undef ISOLINE_SIZED_TABLE
#undef ISOLINE_PREFIX_TABLE
#undef ISOLINE_KEYED_TABLE
#undef ISOLINE_LAST_ENUMERATOR
#undef ISOLINE_SOURCE_LOCAL_TABLE
#undef ISOLINE_LAYOUT_TABLE
#undef ISOLINE_VARIANT_TABLE

    /// The reflections @p field holds in the rows @p select accepts.
    consteval std::vector<std::meta::info> fieldOf(std::meta::info RegistryRow::* field,
                                                   bool (*select)(RegistryRow const&))
    {
        auto values = std::vector<std::meta::info> {};
        for (auto const& row: RegistryRows)
            if (select(row))
                values.push_back(row.*field);
        return values;
    }

    /// Whether @p row registers a table.
    consteval bool registersTable(RegistryRow const& row)
    {
        return row.kind != RowKind::LastConstant;
    }

    /// Whether discovery must find @p row's table: a keyed one, or an indexed one keyed by its row's
    /// first member (an index in a later member is not what discovery looks for). A sized or prefix
    /// table has no row struct to discover.
    consteval bool isDiscoverable(RegistryRow const& row)
    {
        return row.kind == RowKind::Keyed || (row.kind == RowKind::Indexed && isFirstMember(row.key));
    }

    /// Whether @p row checks a Last.
    consteval bool checksLast(RegistryRow const& row)
    {
        return row.kind != RowKind::Keyed;
    }

    /// Whether @p table holds row bodies, not an enum table: an array of isoline::compiler::machine::Step or
    /// machine::ExpansionStep. A step's first member is its kind (StepKind, ExpansionStepKind) because a step
    /// starts with what it does, not because its kind indexes or keys anything: such an array (x86-64's
    /// rowSteps::<Name>Steps, a frame's sequences, a trap site's body) is the steps of one row, in order. The
    /// types are compared by name, so that a scope whose headers declare no machine namespace still compiles.
    /// @param table The reflection of a discovered table.
    /// @return Whether its rows are steps.
    consteval bool isRowBody(std::meta::info table)
    {
        auto const row = std::meta::dealias(
            std::meta::template_arguments_of(std::meta::remove_cvref(std::meta::type_of(table))).front());
        if (!std::meta::has_identifier(row)
            || (std::meta::identifier_of(row) != "Step" && std::meta::identifier_of(row) != "ExpansionStep"))
            return false;
        auto space = std::meta::parent_of(row);
        for (auto const name: { std::string_view { "machine" }, std::string_view { "compiler" } })
        {
            if (!std::meta::is_namespace(space) || !std::meta::has_identifier(space)
                || std::meta::identifier_of(space) != name)
                return false;
            space = std::meta::parent_of(space);
        }
        return std::meta::is_namespace(space) && std::meta::has_identifier(space)
               && std::meta::identifier_of(space) == "isoline";
    }

    /// The enum-first tables under @p root but the row bodies (isRowBody()).
    consteval std::vector<std::meta::info> enumTablesUnder(std::meta::info root)
    {
        auto tables = std::vector<std::meta::info> {};
        for (auto const table: discoveredTables(root))
            if (!isRowBody(table))
                tables.push_back(table);
        return tables;
    }

    /// The enum-first tables under the root, found once, but the row bodies.
    constexpr auto Discovered = std::define_static_array(enumTablesUnder(DiscoveryRoot));

    /// The Last constants under the root, found once.
    constexpr auto DiscoveredLasts = std::define_static_array(discoveredLastConstants(DiscoveryRoot));

    /// A registry row's problem, naming the row's table, or empty.
    /// @param table The table's name, as EnumTables.def spells it.
    /// @param problem What is wrong with it, or empty.
    /// @return The message.
    consteval std::string rowProblem(std::string_view table, std::string const& problem)
    {
        if (problem.empty())
            return {};
        return "EnumTables.def: " + std::string { table } + ": " + problem;
    }

    /// The problem of a table with one entry per enumerator 0 through @p Last.
    /// @param last The reflection of Last.
    /// @param position Whether Last must be the final enumerator.
    /// @param size The table's size.
    /// @return Why it is not so, or empty.
    template <auto Last>
    consteval std::string sizedTableProblem(std::meta::info last, LastEnumerator position, std::size_t size)
    {
        using Enum = std::remove_cvref_t<decltype(Last)>;
        if (auto problem = enumeratorsProblem<Enum>(last, position); !problem.empty())
            return problem;
        if (!sizedByEnum<Last>(size))
            return "it holds " + detail::decimal(size) + " entries, not one per enumerator 0 through "
                   + detail::enumeratorNamed<Enum>(EnumeratorCount<Last> - 1);
        return {};
    }

    /// The problem of a table indexed by @p Last's enum.
    template <auto const& Table, auto Last, auto Key>
    consteval std::string indexedRowProblem(std::meta::info last)
    {
        if (auto problem =
                enumeratorsProblem<std::remove_cvref_t<decltype(Last)>>(last, LastEnumerator::Final);
            !problem.empty())
            return problem;
        return indexedTableProblem<Table, Last, Key>();
    }

// One static_assert per row: what the row claims of its table.
#define ISOLINE_ENUM_TABLE(Table, Last, member)                                                \
    static_assert(rowProblem(#Table, indexedRowProblem<Table, Last, &member>(^^Last)).empty(), \
                  rowProblem(#Table, indexedRowProblem<Table, Last, &member>(^^Last)));
#define ISOLINE_SIZED_TABLE(Table, Last)                                                                  \
    static_assert(                                                                                        \
        rowProblem(#Table, sizedTableProblem<Last>(^^Last, LastEnumerator::Final, Table.size())).empty(), \
        rowProblem(#Table, sizedTableProblem<Last>(^^Last, LastEnumerator::Final, Table.size())));
#define ISOLINE_PREFIX_TABLE(Table, Last, reason)                                                          \
    static_assert(                                                                                         \
        rowProblem(#Table, sizedTableProblem<Last>(^^Last, LastEnumerator::Prefix, Table.size())).empty(), \
        rowProblem(#Table, sizedTableProblem<Last>(^^Last, LastEnumerator::Prefix, Table.size())));
#define ISOLINE_KEYED_TABLE(Table, reason)
#define ISOLINE_LAST_ENUMERATOR(Last, reason)                                                              \
    static_assert(                                                                                         \
        rowProblem(#Last,                                                                                  \
                   enumeratorsProblem<std::remove_cvref_t<decltype(Last)>>(^^Last, LastEnumerator::Final)) \
            .empty(),                                                                                      \
        rowProblem(#Last,                                                                                  \
                   enumeratorsProblem<std::remove_cvref_t<decltype(Last)>>(^^Last, LastEnumerator::Final)));
#define ISOLINE_SOURCE_LOCAL_TABLE(file, Table, reason)
#define ISOLINE_LAYOUT_TABLE(Record, Table)                                                           \
    static_assert(rowProblem(#Table, layoutProblem<Record, Table>(countedMembers<Record>())).empty(), \
                  rowProblem(#Table, layoutProblem<Record, Table>(countedMembers<Record>())));
#define ISOLINE_VARIANT_TABLE(Table, Variant, alternative, firstAlternative)                               \
    static_assert(                                                                                         \
        rowProblem(#Table, variantTableProblem<Variant, Table, &alternative, firstAlternative>()).empty(), \
        rowProblem(#Table, variantTableProblem<Variant, Table, &alternative, firstAlternative>()));
#include ISOLINE_ENUM_TABLES_REGISTRY
#undef ISOLINE_ENUM_TABLE
#undef ISOLINE_SIZED_TABLE
#undef ISOLINE_PREFIX_TABLE
#undef ISOLINE_KEYED_TABLE
#undef ISOLINE_LAST_ENUMERATOR
#undef ISOLINE_SOURCE_LOCAL_TABLE
#undef ISOLINE_LAYOUT_TABLE
#undef ISOLINE_VARIANT_TABLE

#define ISOLINE_ENUM_TABLE(Table, Last, member)
#define ISOLINE_SIZED_TABLE(Table, Last)
#define ISOLINE_PREFIX_TABLE(Table, Last, reason)
#define ISOLINE_KEYED_TABLE(Table, reason)
#define ISOLINE_LAST_ENUMERATOR(Last, reason)
#define ISOLINE_SOURCE_LOCAL_TABLE(file, Table, reason)
#define ISOLINE_LAYOUT_TABLE(Record, Table) ^^Table,
#define ISOLINE_VARIANT_TABLE(Table, Variant, alternative, firstAlternative)
    /// The tables of the registry's LAYOUT rows.
    constexpr auto LayoutTables = std::define_static_array(std::vector<std::meta::info> {
#include ISOLINE_ENUM_TABLES_REGISTRY
    });
#undef ISOLINE_ENUM_TABLE
#undef ISOLINE_SIZED_TABLE
#undef ISOLINE_PREFIX_TABLE
#undef ISOLINE_KEYED_TABLE
#undef ISOLINE_LAST_ENUMERATOR
#undef ISOLINE_SOURCE_LOCAL_TABLE
#undef ISOLINE_LAYOUT_TABLE
#undef ISOLINE_VARIANT_TABLE

    /// Whether @p table's rows are of a template LayoutRowTemplates lists: a table of record layouts.
    consteval bool isLayoutTable(std::meta::info table)
    {
        auto const row =
            std::meta::template_arguments_of(std::meta::remove_cvref(std::meta::type_of(table))).front();
        return std::meta::has_template_arguments(row)
               && detail::isListed(std::meta::template_of(row), LayoutRowTemplates);
    }

    /// The discovered tables of record layouts.
    consteval std::vector<std::meta::info> discoveredLayoutTables()
    {
        auto tables = std::vector<std::meta::info> {};
        for (auto const table: Discovered)
            if (isLayoutTable(table))
                tables.push_back(table);
        return tables;
    }

    /// A discovery check's problem: @p what, then @p names; empty when no name is listed.
    /// @param what What the names are, and what to do about them.
    /// @param names The names, separated by ", ".
    /// @return The message.
    consteval std::string discoveryProblem(std::string_view what, std::string const& names)
    {
        if (names.empty())
            return {};
        return std::string { what } + ": " + names;
    }

    // The discovery checks, each message built once, as a static string the assertion prints as it is: a
    // message built as a std::string in the static_assert itself took GCC 16 past 12 GB (some 30 GB in CI)
    // once it named a few hundred tables, so that a failing check ran out of memory instead of failing.

    /// The enum-first tables EnumTables.def does not register.
    constexpr auto UnregisteredTables = std::string_view { std::define_static_string(
        discoveryProblem("enum-first tables EnumTables.def does not register (add a row)",
                         unlistedNames(Discovered, fieldOf(&RegistryRow::table, registersTable)))) };
    static_assert(UnregisteredTables.empty(), UnregisteredTables);

    /// The EnumTables.def rows discovery does not find.
    constexpr auto StaleRows = std::string_view { std::define_static_string(discoveryProblem(
        "EnumTables.def rows discovery does not find (a stale row, or a table that no longer "
        "starts with a scoped enum)",
        unlistedNames(fieldOf(&RegistryRow::table, isDiscoverable), Discovered))) };
    static_assert(StaleRows.empty(), StaleRows);

    /// The Last constants no row checks.
    constexpr auto UncheckedLasts = std::string_view { std::define_static_string(
        discoveryProblem("Last constants no row of EnumTables.def checks (add the row of its table, or an "
                         "ISOLINE_LAST_ENUMERATOR row where reflection reaches none)",
                         unlistedNames(DiscoveredLasts, fieldOf(&RegistryRow::last, checksLast)))) };
    static_assert(UncheckedLasts.empty(), UncheckedLasts);

    /// The tables of record layouts no LAYOUT row checks member by member.
    constexpr auto UncheckedLayouts = std::string_view { std::define_static_string(discoveryProblem(
        "tables of record layouts no ISOLINE_LAYOUT_TABLE row of EnumTables.def checks (add one)",
        unlistedNames(discoveredLayoutTables(), LayoutTables))) };
    static_assert(UncheckedLayouts.empty(), UncheckedLayouts);

    /// The namespaces under the root DiscoveredNamespaces does not list.
    constexpr auto UnclassifiedNamespaces = std::string_view { std::define_static_string(
        discoveryProblem("namespaces under the root that DiscoveredNamespaces does not list (add a row)",
                         unlistedNames(unclassifiedNamespaces(DiscoveryRoot, DiscoveredNamespaces), {}))) };
    static_assert(UnclassifiedNamespaces.empty(), UnclassifiedNamespaces);
} // namespace

} // namespace isoline::meta::reflection
