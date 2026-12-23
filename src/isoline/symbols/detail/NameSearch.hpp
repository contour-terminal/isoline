// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <vector>

#include <isoline/dwarf/Entry.hpp>
#include <isoline/symbols/detail/Names.hpp>
#include <isoline/symbols/detail/QualifiedName.hpp>

namespace isoline::symbols::detail
{

/// A variable outside of functions, or an enumerator, that a name may mean.
struct NamedEntry
{
    dwarf::Entry entry;                      ///< It.
    std::optional<dwarf::Entry> enumeration; ///< What an enumerator is in; nothing for a variable.

    /// @param found It.
    /// @param within What it is in, for an enumerator.
    explicit NamedEntry(dwarf::Entry const& found, std::optional<dwarf::Entry> const& within = {}):
        entry { found }, enumeration { within }
    {
    }
};

/// What a name means that no variable of a function has.
struct NamedEntries
{
    /// How near to a function something is.
    enum class Reach : uint8_t
    {
        Elsewhere, ///< In a namespace around which the function is not, as `using namespace` brings it.
        Around,    ///< In a namespace or a type that the function is in, too.
        Inside,    ///< In the function itself: an enumerator of one of its types.
    };

    /// The nearest ones. More than one if nothing tells which is meant.
    std::vector<NamedEntry> entries {};
    Reach reach = Reach::Elsewhere; ///< How near they are.
};

/// Finds what a name means as C++ does, in the function, then in what that is in, from the inside out: a
/// variable that is outside of functions, or an enumerator. Namespaces without a name and inline ones, and
/// enumerations that are not `enum class`, may be left out of the name.
///
/// What is in none of these is found if it is in no type but those the name says: a program that uses it by
/// this name says `using`, which the debug information need not tell.
/// @param names What finds names.
/// @param function The function, or a copy of an inlined one. Its unit alone is searched.
/// @param name The name.
/// @return What it means; none if there is nothing of that name.
[[nodiscard]] NamedEntries findNamed(Names& names, dwarf::Entry const& function, QualifiedName const& name);

} // namespace isoline::symbols::detail
