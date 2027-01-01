// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Unit.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/detail/ReadMeter.hpp>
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

/// Whether something was searched to its end. What does not say so was not.
enum class SearchExtent : uint8_t
{
    Partly,
    Whole,
};

/// The places of entries of one name.
struct NamedPlaces
{
    std::vector<uint32_t> places {};            ///< Theirs.
    SearchExtent extent = SearchExtent::Partly; ///< Whether these are all.
};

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

    /// The most units whose indexes are kept together, if they fit into the memory.
    static constexpr auto MostIndexes = std::size_t { 16 };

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

    /// The language that a unit was written in.
    /// @param unit The unit.
    /// @return It; Unknown if the unit does not say.
    [[nodiscard]] static SourceLanguage languageIn(dwarf::Unit const& unit);

    /// Finds a type by its name in one unit. The first call for a name goes through all types of the unit;
    /// what it finds, or that there is none, is kept for the next.
    /// @param unit The unit.
    /// @param name The name, with or without default arguments, inline namespaces and blanks.
    /// @param user A type of the unit that is made with the wanted one, as a container is with its nodes. One
    ///             of its template arguments that has the name is the wanted one, also where the unit has no
    ///             name for it, as for an array; then no other type is looked for. Names are not unique: a
    ///             type within a function is a template's argument by its bare name. So the template
    ///             arguments of both, and what the wanted one has as members, must be the same types, and not
    ///             just types of one name. And a type within a function is the wanted one only for a user
    ///             that is in the function, too, or is made with something in it. What is found for a user is
    ///             kept, too.
    /// @return The type of that name, which is just declared only if it is such an argument; nothing if there
    ///         is none, or if it cannot be told which of several is meant.
    [[nodiscard]] std::optional<dwarf::Entry> typeNamed(dwarf::Unit const& unit,
                                                        std::string_view name,
                                                        std::optional<dwarf::Entry> const& user = {});

    /// The types of a unit that are instances of a template, also those that are just declared.
    /// @param unit The unit.
    /// @param templateName The template's name, `std::vector`.
    /// @return Their names with all template arguments.
    [[nodiscard]] std::vector<std::string> instancesOf(dwarf::Unit const& unit,
                                                       std::string_view templateName);

    /// The most entries of one name that are looked at.
    static constexpr auto MostOfAName = std::size_t { 128 };

    /// The variables outside of functions, and the enumerators, that have a name.
    /// @param unit The unit they are in.
    /// @param name The name, without what they are in.
    /// @param meter What the search may read, null for all: one that ends early has some places of the unit.
    /// @return For each two places: its own, and for an enumerator that of its enumeration, else 0. No more
    ///         than MostOfAName pairs.
    [[nodiscard]] NamedPlaces valuesNamed(dwarf::Unit const& unit,
                                          std::string_view name,
                                          ReadMeter const* meter = nullptr);

    /// The types of a name, also those that are just declared.
    /// @param unit The unit they are in.
    /// @param name The name, without what they are in, with or without template arguments.
    /// @param meter As for valuesNamed().
    /// @return Their places, no more than MostOfAName.
    [[nodiscard]] NamedPlaces typesNamed(dwarf::Unit const& unit,
                                         std::string_view name,
                                         ReadMeter const* meter = nullptr);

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

    /// The types with a name that the template arguments of a type are made of, theirs and so on.
    /// @param type An instance of a template.
    /// @param meter What may be read for it.
    /// @return The places of their entries in the type's unit; nothing if they cannot be read, are too many,
    ///         or if the meter is spent.
    [[nodiscard]] std::optional<std::vector<uint64_t>> typesInArguments(dwarf::Entry const& type,
                                                                        ReadMeter const& meter);

  private:
    class Writer;

    /// The types that the template arguments of a type are made of, by their names.
    using ArgumentTypes = std::map<std::string, std::set<uint64_t>, std::less<>>;

    /// What of a type argumentTypesOf() begins with.
    enum class Beginning : uint8_t
    {
        Arguments,           ///< Its template arguments.
        ArgumentsAndMembers, ///< Its members, too: a compiler may leave out the arguments' own arguments.
    };

    /// Goes through the template arguments of a type, theirs and so on.
    /// @param meter What the walk may read, null for all that its own bound lets it.
    /// @return The types; nothing if there are too many.
    [[nodiscard]] std::optional<ArgumentTypes> argumentTypesOf(dwarf::Entry const& type,
                                                               Beginning beginning,
                                                               ReadMeter const* meter = nullptr);

    /// Finds places by a key, or looks for them and keeps them, unless @p meter, if any, ended the search.
    [[nodiscard]] std::vector<uint32_t> foundBy(
        dwarf::Unit const& unit,
        std::string const& key,
        std::function<std::vector<uint32_t>(UnitIndex const&)> const& search,
        ReadMeter const* meter = nullptr);

    /// Why a type has no template argument of a name.
    enum class NoArgument : uint8_t
    {
        OfThatName, ///< None is written so.
        ThatIsTold, ///< One is, but its entry does not say which type it is, or several are not the same.
    };

    /// Finds a template argument of a type by how it is written in the name of the type.
    /// @return The argument's type, which may be just declared; or why there is none.
    [[nodiscard]] std::expected<dwarf::Entry, NoArgument> argumentNamed(dwarf::Entry const& user,
                                                                        std::string_view name);

    /// Looks for what typeNamed() gives.
    [[nodiscard]] std::optional<dwarf::Entry> lookForType(dwarf::Unit const& unit,
                                                          std::string_view name,
                                                          std::optional<dwarf::Entry> const& user);

    /// The functions that a type is within.
    /// @param type The entry of the type.
    /// @return The places of their declarations; empty for a type outside of all, or of a unit without an
    ///         index.
    [[nodiscard]] std::set<uint64_t> functionsAround(dwarf::Entry const& type);

    /// Goes through the types of a unit for typeNamed().
    [[nodiscard]] std::vector<uint32_t> search(dwarf::Unit const& unit,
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

    /// Counts a look-up that is to be kept, and lets go of the others if there is no room for it beside them.
    /// @return Whether there is room.
    [[nodiscard]] bool makeRoomFor(uint64_t bytes);

    /// Lets go of what foundBy() and typeNamed() keep.
    void forgetFound() noexcept
    {
        _found.clear();
        _usedTypes.clear();
        _foundBytes = 0;
    }

    /// An index, or that there is none.
    struct Slot
    {
        std::shared_ptr<UnitIndex const> index;
    };

    NameLimits _limits;
    uint64_t _room;                           ///< What all that is kept may take now.
    RecentlyUsed<Slot, MostIndexes> _indexes; ///< By the place of the unit.
    RecentlyUsed<std::string> _names; ///< Those of types without default arguments, by the place of the type.

    /// What foundBy() keeps, by the place of the unit and the key: the places of types.
    std::map<uint32_t, std::map<std::string, std::vector<uint32_t>, std::less<>>> _found;
    /// What typeNamed() keeps, by the place of the user and the name.
    std::map<uint64_t, std::map<std::string, std::optional<dwarf::Entry>, std::less<>>> _usedTypes;
    uint64_t _foundBytes = 0; ///< What _found and _usedTypes take, about.
};

/// The units whose indexes one question has asked for.
///
/// Making an index does not count, for as many units as Names can keep the indexes of: else the first
/// question would find less than the next one. That of a further unit may be made again by each question, and
/// counts.
class IndexedUnits
{
  public:
    IndexedUnits() = default;

    /// @param first A unit whose index the question has made already.
    explicit IndexedUnits(dwarf::Unit const& first): _units { &first } {}

    /// The index of a unit.
    /// @param names What makes the indexes, and keeps them.
    /// @param unit The unit.
    /// @param meter What the question may read.
    /// @return As Names::indexOf().
    [[nodiscard]] std::shared_ptr<UnitIndex const> indexOf(Names& names,
                                                           dwarf::Unit const& unit,
                                                           ReadMeter& meter)
    {
        if (_units.size() == Names::MostIndexes || !_units.insert(&unit).second)
        {
            auto const before = meter.left();
            auto index = names.indexOf(unit);
            if (meter.left() < before)
                ++_counted;
            return index;
        }
        return meter.uncounted([&] { return names.indexOf(unit); });
    }

    /// How many indexes were made that counted. A later question may find them there, and read less.
    /// @return Their number, which clear() leaves as it is.
    [[nodiscard]] uint64_t counted() const noexcept { return _counted; }

    /// Begins another question.
    void clear() noexcept { _units.clear(); }

  private:
    std::set<dwarf::Unit const*> _units {};
    uint64_t _counted = 0;
};

} // namespace isoline::symbols::detail
