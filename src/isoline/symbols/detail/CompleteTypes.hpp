// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string_view>

#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/symbols/detail/Names.hpp>
#include <isoline/symbols/detail/ReadMeter.hpp>

namespace isoline::symbols::detail
{

/// Why the members of a type are not known.
enum class WhyIncomplete : uint8_t
{
    NotDescribed, ///< Nothing describes it that is surely the same type, or it is an array without a bound.
    NotAlike,     ///< Several units describe a type of its name, each another one.
    NotAllRead,   ///< Not all units were looked through, so there may be others of its name.
    OfOneFile,    ///< It is made of a type by a template argument that may be one of a unit alone.
    TooMuch,      ///< What the question may read is spent. The next one may find it.
    TooLarge, ///< It takes more than one type may read, though no index had to be made for it that counts.
};

/// @param why Why the members of a type are not known.
/// @return The words for it; empty where there is nothing to say.
[[nodiscard]] constexpr std::string_view reasonOf(WhyIncomplete why) noexcept
{
    switch (why)
    {
        case WhyIncomplete::NotDescribed: break;
        case WhyIncomplete::NotAlike: return "source files describe different types of this name";
        case WhyIncomplete::NotAllRead: return "not all types of the program were read";
        case WhyIncomplete::OfOneFile: return "a template argument may be a type of one source file alone";
        case WhyIncomplete::TooMuch: return "there is too much debug information to look for it now";
        case WhyIncomplete::TooLarge: return "it takes too much debug information to find it";
    }
    return {};
}

/// Asks an index over all units for the types that are described and have a name.
///
/// Gets the names of what the type is in, the outermost first, and its own as the last, all as they are
/// written in the debug information. Gives those that may have it, without what is in a function or in a
/// namespace without a name.
using AskForTypes = std::function<NamedPlaces(std::span<std::string_view const>)>;

/// Asks the same index what a type or a typedef is in. Gets its name, as its entry has it, and its place.
/// Gives a number that is the same for scopes of the same names; nothing if the index does not know.
using AskForScope = std::function<std::optional<uint32_t>(std::string_view, uint64_t)>;

/// Finds what describes a type that a unit only declares.
///
/// Compilers describe a class once if they can: clang where its first virtual function is that is not inline,
/// or where a constructor is. One name is one type in a C++ program, but not in one that breaks this rule,
/// and not in C. So all descriptions of the name are compared, with those of the types that they are made of,
/// and of types that differ none is taken. Two types of one name in a C program, of which only the other one
/// is described, cannot be told apart.
///
/// What the values of a type lead to is compared by its whole name alone, else a type would have to be
/// compared with half of the program. So whatever is reached through a type of another unit must be asked for
/// here in its turn, though its own unit describes it: Types does so.
class CompleteTypes
{
  public:
    /// What of() found.
    struct Answer
    {
        std::optional<dwarf::Entry> entry {};            ///< What describes the type, maybe in another unit.
        WhyIncomplete why = WhyIncomplete::NotDescribed; ///< Without an entry, why there is none.
    };

    /// @param info The debug information, which must outlive this object.
    /// @param names What knows what an entry is in; it must outlive this object.
    /// @param allTypes Asks all units. Without it nothing is found.
    /// @param scopeOfType Tells what a type is in. Where it does not know, or without it, the index of the
    ///                    type's unit does, whose making may count.
    CompleteTypes(dwarf::DebugInfo const& info,
                  Names& names,
                  AskForTypes allTypes,
                  AskForScope scopeOfType = nullptr);

    /// What one question may read for one type, in bytes. A type that needs more is never found, so that the
    /// other types of a page get their turn.
    static constexpr auto BytesOfOne = uint64_t { 4 } << 20U;

    /// The most types that a comparison of two descriptions goes through, pointers and the like included.
    static constexpr auto MostCompared = std::size_t { 16'384 };

    /// Finds the description of a type. What it finds is kept, unless the search was cut short by the meter,
    /// or by BytesOfOne with an index of a unit among them, which the next question may find there.
    /// @param type The entry of a type that is only declared; or of one that is described, and was reached
    ///             through a type of another unit. Then its own description is the answer, if all are alike.
    /// @param meter What the question may read. The index over all units, which is made once, does not count.
    /// @param indexed The units whose indexes the question has asked for.
    /// @return The description, or why there is none.
    [[nodiscard]] Answer of(dwarf::Entry const& type, ReadMeter& meter, IndexedUnits& indexed);

    /// Why two entries of one name may be of two types. That of an instance of a template does not tell:
    /// `Box<Local>` may be made of a type of one function.
    /// @param described A type, which has its template arguments. If it lacks them, nothing is sure.
    /// @param other One with the same names around it, in any unit; it may be only declared.
    /// @param user The unit that must mean the same by the arguments of @p described: that of @p other; or
    /// the
    ///             own one of @p described, if something else tells that the arguments are the same.
    /// @param meter As above.
    /// @param indexed As above.
    /// @return Nothing if neither is of its unit alone, and @p user means the same arguments.
    [[nodiscard]] std::optional<WhyIncomplete> doubtOfOneType(dwarf::Entry const& described,
                                                              dwarf::Entry const& other,
                                                              dwarf::Unit const& user,
                                                              ReadMeter& meter,
                                                              IndexedUnits& indexed);

    /// What counts the bytes that are read, for a meter.
    /// @return The counters of the debug information.
    [[nodiscard]] dwarf::ReadCounters const& counters() const noexcept { return _info->counters(); }

    /// How much memory the answers take that are kept.
    /// @return The bytes, about.
    [[nodiscard]] uint64_t keptBytes() const noexcept { return _known.size() * BytesOfARow; }

    /// Lets go of the answers if they take more than @p allowance, and keeps no more than that.
    /// @param allowance The bytes.
    void trim(uint64_t allowance)
    {
        _room = allowance;
        if (keptBytes() > allowance)
            _known.clear();
    }

  private:
    /// An answer, by places.
    struct Known
    {
        std::optional<uint32_t> place {};
        WhyIncomplete why = WhyIncomplete::NotDescribed;
    };

    /// What a row of a map takes with what holds it, about.
    static constexpr auto BytesOfARow = uint64_t { 64 };
    /// The most answers that are kept.
    static constexpr auto MostKnown = std::size_t { 1024 };

    class Search;

    dwarf::DebugInfo const* _info;    ///< Never null.
    Names* _names;                    ///< Never null.
    AskForTypes _allTypes;            ///< May be empty.
    AskForScope _scopeOfType;         ///< May be empty.
    std::map<uint32_t, Known> _known; ///< By the place of the type that was asked for.
    uint64_t _room = MostKnown * BytesOfARow;
};

} // namespace isoline::symbols::detail
