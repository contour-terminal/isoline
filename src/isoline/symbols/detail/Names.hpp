// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Unit.hpp>
#include <isoline/symbols/detail/RecentlyUsed.hpp>
#include <isoline/symbols/detail/UnitIndex.hpp>

namespace isoline::symbols::detail
{

/// A name with template arguments, taken apart: views into the name.
struct TemplateName
{
    std::string_view base {};                   ///< What stands before the arguments, `std::vector`.
    std::vector<std::string_view> arguments {}; ///< The arguments, without blanks around them.
};

/// Takes the template arguments at the end of a name apart. It knows what else has angle brackets, commas and
/// quotes in it: arguments with arguments of their own, function types, characters (`'<'`), operators
/// (`operator<`) and the places clang names lambdas by.
/// @param name The name, `std::map<int, std::pair<int, char>>`.
/// @return Its parts; nothing for a name that does not end in template arguments.
[[nodiscard]] std::optional<TemplateName> splitTemplate(std::string_view name);

/// Writes a name the way Names does, whoever wrote it: without inline namespaces and the suffixes of numbers
/// (`3UL`), `>>` without a blank between, and none before `*` and `&`.
/// @param name The name, as a compiler or a person wrote it.
/// @param inlineNamespaces What to leave out: UnitIndex::inlineNamespaces().
/// @return The name.
[[nodiscard]] std::string plainName(std::string_view name, std::span<std::string const> inlineNamespaces);

/// Whether template arguments that equal the default ones are in a name.
enum class DefaultArguments : uint8_t
{
    Hidden, ///< Not those of the named thing and of what it is in; those within arguments are.
    Shown,  ///< All.
};

/// Whether the inline namespaces a function is in are part of its name.
enum class InlineNamespaces : uint8_t
{
    LeftOut, ///< Not: `std::sort`.
    Written, ///< They are: `std::__2::sort`.
};

/// What Names may read and keep.
struct NameLimits
{
    uint64_t unitBytes =
        uint64_t { 256 } << 20U; ///< Of a larger unit there is no index: its names are short.
    uint64_t keptBytes =
        uint64_t { 16 } << 20U; ///< For indexes, names and look-ups together. A larger index is not made.
};

/// The names of types and functions, as C++ writes them.
///
/// It keeps the index of the units and the names used last. What it cannot tell, it leaves out: a name of a
/// unit without an index stands without what it is in.
class Names
{
  public:
    /// @param limits What it may read and keep.
    explicit Names(NameLimits const& limits = {}) noexcept: _limits { limits }, _room { limits.keptBytes } {}

    /// The index of a unit, made by the first call.
    /// @param unit The unit, which must outlive this object.
    /// @return The index; null for a unit that is too large or cannot be read.
    [[nodiscard]] std::shared_ptr<UnitIndex const> indexOf(dwarf::Unit const& unit);

    /// The name of a type.
    /// @param type Its entry; nothing for `void`, which has none.
    /// @param defaults Whether to write default template arguments.
    /// @return The name, `int const*`, `Point (&)[3]` or `std::vector<int>`. One without a name is
    ///         `(anonymous struct)`, whatever it is in.
    [[nodiscard]] std::string typeName(std::optional<dwarf::Entry> const& type,
                                       DefaultArguments defaults = DefaultArguments::Hidden);

    /// The name of an array without its first dimensions, which is what its elements are.
    /// @param array The entry of the array type.
    /// @param dimension How many dimensions to leave out.
    /// @return The name; that of the innermost element if none is left.
    [[nodiscard]] std::string arrayName(dwarf::Entry const& array, uint32_t dimension);

    /// The name of a function with what it is in and its template arguments: `Point::length`, `twice<int>`.
    /// @param function The entry of a function, of a copy inlined somewhere, or of a declaration.
    /// @param defaults Whether to write default template arguments.
    /// @param inlineOnes Whether to write the inline namespaces it is in.
    /// @return The name; the linker's where it has no other, else empty.
    [[nodiscard]] std::string functionName(dwarf::Entry const& function,
                                           DefaultArguments defaults = DefaultArguments::Hidden,
                                           InlineNamespaces inlineOnes = InlineNamespaces::LeftOut);

    /// The name of a function alone, which costs no walk over its unit.
    /// @param function As for functionName().
    /// @return The name as the compiler wrote it, without what it is in; the linker's where it has no other,
    ///         else empty.
    [[nodiscard]] static std::string shortName(dwarf::Entry const& function);

    /// The name of a variable with what it is in: `Point::count`. A namespace without a name is left out.
    /// @param variable The entry of a variable outside of functions.
    /// @return The name; empty if it has none.
    [[nodiscard]] std::string variableName(dwarf::Entry const& variable);

    /// Finds a type by its name in one unit. The first call for a name goes through all types of the unit;
    /// what it finds, or that there is none, is kept for the next.
    /// @param unit The unit.
    /// @param name The name, with or without default arguments, inline namespaces and blanks.
    /// @return The first type of that name that is not just declared; nothing if there is none.
    [[nodiscard]] std::optional<dwarf::Entry> typeNamed(dwarf::Unit const& unit, std::string_view name);

    /// How much memory the indexes and names take that are kept.
    /// @return The bytes, about.
    [[nodiscard]] uint64_t keptBytes() const noexcept
    {
        return _indexes.keptBytes() + _names.keptBytes() + _foundBytes;
    }

    /// Lets go of what can be read again, until the rest takes no more than @p allowance, and keeps no more
    /// than that until the next call.
    /// @param allowance The bytes; NameLimits::keptBytes bounds them, too.
    void trim(uint64_t allowance)
    {
        _room = std::min(allowance, _limits.keptBytes);
        makeRoom();
    }

  private:
    class Writer;

    /// Goes through the types of a unit for typeNamed().
    [[nodiscard]] std::optional<dwarf::Entry> search(dwarf::Unit const& unit,
                                                     UnitIndex const& index,
                                                     std::string_view name);

    /// Lets go of names and look-ups, which cost less than an index, and then of indexes, until all fits.
    void makeRoom()
    {
        _indexes.trim(_room);
        _names.trim(_room - _indexes.keptBytes());
        if (keptBytes() > _room)
            forgetFound();
    }

    /// Lets go of what typeNamed() found.
    void forgetFound() noexcept
    {
        _found.clear();
        _foundBytes = 0;
    }

    /// An index, or that there is none.
    struct Slot
    {
        std::shared_ptr<UnitIndex const> index;
    };

    NameLimits _limits;
    uint64_t _room;                   ///< What all that is kept may take now.
    RecentlyUsed<Slot> _indexes;      ///< By the place of the unit.
    RecentlyUsed<std::string> _names; ///< Those of types without default arguments, by the place of the type.

    /// Where typeNamed() found each name, by the place of the unit; nothing for one that the unit has not.
    std::map<uint32_t, std::map<std::string, std::optional<uint32_t>, std::less<>>> _found;
    uint64_t _foundBytes = 0; ///< What _found takes, about.
};

} // namespace isoline::symbols::detail
