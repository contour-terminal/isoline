// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <meta>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

#include <isoline/meta/reflection/EnumReflection.hpp>

// C++26 reflection checks of the tables whose rows stand for the members of a record or the alternatives
// of a variant, which add what C++23 cannot see: which member a layout row describes, and which
// alternative a variant row is. Only compiled where reflection takes the native path, and never installed.
// Reflection only verifies: the tables stay the source.

namespace isoline::meta::reflection
{

namespace detail
{
    /// The name a layout row gives @p member: its identifier, without the leading underscore of a
    /// non-public member.
    /// @param member A non-static data member.
    /// @return Its name.
    [[nodiscard]] consteval std::string_view layoutNameOf(std::meta::info member)
    {
        auto name = std::meta::identifier_of(member);
        if (name.starts_with('_'))
            name.remove_prefix(1);
        return name;
    }

    /// @p name with its first letter capitalized: the enumerator of a member's field.
    /// @param name A member's name.
    /// @return It, capitalized.
    [[nodiscard]] consteval std::string capitalized(std::string_view name)
    {
        auto text = std::string { name };
        if (!text.empty() && text.front() >= 'a' && text.front() <= 'z')
            text.front() = static_cast<char>(text.front() - 'a' + 'A');
        return text;
    }
} // namespace detail

/// Why the rows of @p Table do not describe @p Record member by member: one row per non-static data
/// member, in declaration order, row i's field enumerator the member's name with its first letter
/// capitalized (a non-public member's leading underscore dropped), its name the member's, and its offset,
/// size and alignment the member's. The C++23 check beside the table (compiler::rowsCoverEveryMember())
/// sees that the rows tile the record; it cannot see which member a row stands for, so two same-size
/// members whose rows and enumerators are swapped together pass it, and fail here.
/// A row is a ContextLayoutRow: members field, name, offset, size and alignment.
/// @param countedMembers How many members the C++23 check counts (compiler::memberCount()), which this
///        cross-checks; std::nullopt for a record that is no aggregate, which it cannot count.
/// @return The first problem, naming the member and its row; empty when there is none.
template <typename Record, auto const& Table>
[[nodiscard]] consteval std::string layoutProblem(std::optional<std::size_t> countedMembers)
{
    using Field = std::remove_cvref_t<decltype(Table[0].field)>;
    auto const recordName = std::string { std::meta::identifier_of(^^Record) };
    auto const members =
        std::meta::nonstatic_data_members_of(^^Record, std::meta::access_context::unchecked());
    if (members.size() != Table.size())
        return recordName + " has " + detail::decimal(members.size()) + " members, and the table "
               + detail::decimal(Table.size()) + " rows";
    if (countedMembers && *countedMembers != members.size())
        return recordName + " has " + detail::decimal(members.size())
               + " members, but its aggregate count is " + detail::decimal(*countedMembers);
    for (auto const& [index, member]: core::views::enumerate(members))
    {
        auto const& row = Table[static_cast<std::size_t>(index)];
        auto const name = detail::layoutNameOf(member);
        auto const where =
            "row " + detail::decimal(static_cast<std::size_t>(index)) + " ("
            + detail::enumeratorNamed<Field>(static_cast<std::size_t>(std::to_underlying(row.field))) + ")";
        auto const memberName = recordName + "::" + std::string { std::meta::identifier_of(member) };
        auto const enumerator = std::string { std::meta::identifier_of(std::meta::dealias(^^Field)) }
                                + "::" + detail::capitalized(name);
        if (detail::enumeratorNamed<Field>(static_cast<std::size_t>(std::to_underlying(row.field)))
            != enumerator)
            return where + " stands where " + memberName + " is declared, whose field is " + enumerator;
        if (row.name != name)
            return where + " is named \"" + std::string { row.name } + "\", but its member is " + memberName;
        if (row.offset != static_cast<std::size_t>(std::meta::offset_of(member).bytes))
            return where + ": its offset " + detail::decimal(row.offset) + " is not " + memberName + "'s, "
                   + detail::decimal(static_cast<std::size_t>(std::meta::offset_of(member).bytes));
        if (row.size != std::meta::size_of(member))
            return where + ": its size " + detail::decimal(row.size) + " is not " + memberName + "'s, "
                   + detail::decimal(std::meta::size_of(member));
        if (row.alignment != std::meta::alignment_of(member))
            return where + ": its alignment " + detail::decimal(row.alignment) + " is not " + memberName
                   + "'s, " + detail::decimal(std::meta::alignment_of(member));
    }
    return {};
}

/// Why the rows of @p Table do not stand for the alternatives of @p Variant, a std::variant, from
/// @p FirstAlternative on: one row per alternative, in order, each naming its alternative in the member
/// @p Alternative, as the alternative's type is shown, or as its tail after a `::`. The C++23 check beside
/// the table sees only that the counts agree; two rows swapped, names and all, pass it, and fail here.
/// @return The first problem, naming the row and the alternative; empty when there is none.
template <typename Variant, auto const& Table, auto Alternative, std::size_t FirstAlternative>
[[nodiscard]] consteval std::string variantTableProblem()
{
    auto const alternatives = std::meta::template_arguments_of(std::meta::dealias(^^Variant));
    if (FirstAlternative + Table.size() != alternatives.size())
        return "it has " + detail::decimal(Table.size()) + " rows for the "
               + detail::decimal(alternatives.size() - FirstAlternative) + " alternatives from "
               + detail::decimal(FirstAlternative) + " on";
    for (auto const index: std::views::iota(std::size_t { 0 }, Table.size()))
    {
        auto const named = std::string { Table[index].*Alternative };
        auto const shown = std::string { std::meta::display_string_of(
            std::meta::dealias(alternatives[FirstAlternative + index])) };
        if (named.empty() || (shown != named && !shown.ends_with("::" + named)))
            return "row " + detail::decimal(index) + " names " + (named.empty() ? "no alternative" : named)
                   + ", where alternative " + detail::decimal(FirstAlternative + index) + " is " + shown;
    }
    return {};
}

} // namespace isoline::meta::reflection
