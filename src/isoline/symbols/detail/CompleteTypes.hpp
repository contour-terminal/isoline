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
#include <isoline/symbols/detail/Names.hpp>

namespace isoline::symbols::detail
{

/// Why the members of a type are not known.
enum class WhyIncomplete : uint8_t
{
    NotDescribed, ///< Nothing describes it that is surely the same type, or it is an array without a bound.
    NotAlike,     ///< Several units describe a type of its name, each another one.
    NotAllRead,   ///< Not all units were looked through, so there may be others of its name.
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
    }
    return {};
}

/// Asks an index over all units for the types that are described and have a name.
///
/// Gets the names of what the type is in, the outermost first, and its own as the last, all as they are
/// written in the debug information. Gives those that may have it, without what is in a function or in a
/// namespace without a name.
using AskForTypes = std::function<NamedPlaces(std::span<std::string_view const>)>;

/// Finds what describes a type that a unit only declares.
///
/// Compilers describe a class once if they can: clang where its first virtual function is that is not inline,
/// or where a constructor is. One name is one type in a C++ program, but not in one that breaks this rule,
/// and not in C. So all descriptions of the name are compared, and of types that differ none is taken.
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
    CompleteTypes(dwarf::DebugInfo const& info, Names& names, AskForTypes allTypes);

    /// Finds the description of a type. What it finds is kept.
    /// @param declaration The entry of a type that is only declared.
    /// @return The description, or why there is none.
    [[nodiscard]] Answer of(dwarf::Entry const& declaration);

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

    [[nodiscard]] Known find(dwarf::Entry const& declaration);

    /// Whether the template arguments of a type, and of what it is in, are the same types in all units.
    [[nodiscard]] bool hasSharedArguments(dwarf::Entry const& type, dwarf::Unit const& user);

    dwarf::DebugInfo const* _info;    ///< Never null.
    Names* _names;                    ///< Never null.
    AskForTypes _allTypes;            ///< May be empty.
    std::map<uint32_t, Known> _known; ///< By the place of the declaration.
    uint64_t _room = MostKnown * BytesOfARow;
};

} // namespace isoline::symbols::detail
