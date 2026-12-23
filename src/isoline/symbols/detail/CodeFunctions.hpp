// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Ranges.hpp>
#include <isoline/dwarf/Unit.hpp>
#include <isoline/symbols/detail/LineIndex.hpp>
#include <isoline/symbols/detail/Names.hpp>
#include <isoline/symbols/detail/ReadMeter.hpp>
#include <isoline/symbols/detail/RecentlyUsed.hpp>

namespace isoline::symbols::detail
{

/// The module's code at a range of addresses.
/// @param range The addresses, as DWARF counts them.
/// @param map The module's code.
/// @return Its module offsets; nothing where that is not within the body of one function.
[[nodiscard]] std::optional<debug::OffsetRange> codeAt(dwarf::AddressRange const& range,
                                                       debug::CodeMap const& map) noexcept;

/// Brings ranges in order and makes those that touch or overlap one.
/// @param ranges The ranges, in any order.
/// @return Them, by offset, none touching another.
[[nodiscard]] std::vector<debug::OffsetRange> merged(std::vector<debug::OffsetRange> ranges);

/// The code of an entry that lies in the module, by offset, touching ranges made one.
/// @param entry The entry of a function or an inlined call.
/// @param map The module's code.
/// @return Its ranges; none for code that was dropped. Or why they cannot be read.
[[nodiscard]] dwarf::Expected<std::vector<debug::OffsetRange>> codeOf(dwarf::Entry const& entry,
                                                                      debug::CodeMap const& map);

/// A line of a file, as the line table of a unit numbers its files.
struct FileLine
{
    uint32_t file = 0; ///< The file's number.
    uint32_t line = 0; ///< The line, from 1; 0 if there is none.

    /// Equal when both are.
    [[nodiscard]] bool operator==(FileLine const&) const noexcept = default;
};

/// A copy of an inlined function.
struct InlinedCopy
{
    /// Stands for a copy that has no first instruction, as its code is dead.
    static constexpr auto NoStart = std::numeric_limits<uint32_t>::max();

    uint32_t entry = 0;  ///< The place of its entry (DW_TAG_inlined_subroutine).
    uint32_t parent = 0; ///< The copy it is inlined in, by its number, or FunctionCode::Itself.
    uint16_t depth = 0;  ///< How many copies deep it is: 1 for one in the function itself.
    /// Its first instruction that the debugger can stop at, or that behind the function's prologue if it
    /// begins in that; NoStart if there is none.
    uint32_t start = NoStart;
    FileLine call {};                          ///< The line of the call.
    uint32_t callColumn = 0;                   ///< Its column; 0 if it is not known.
    std::vector<debug::OffsetRange> ranges {}; ///< Its code with that of the copies in it, by offset.
};

/// What the debug information says about one function of the module.
struct FunctionCode
{
    /// Stands for the function itself where the number of a copy is asked for.
    static constexpr auto Itself = std::numeric_limits<uint32_t>::max();

    uint32_t function = 0;              ///< The function, the imported ones first.
    debug::OffsetRange body {};         ///< Its body.
    std::string name {};                ///< Its name with what it is in; empty if it is not known.
    std::optional<uint32_t> table {};   ///< The line table of its rows; nothing if no table counts.
    std::vector<SourceRow> rows {};     ///< Its rows (LineIndex); none without a table.
    std::optional<dwarf::Entry> entry;  ///< Its entry; nothing where none describes just this code.
    std::vector<InlinedCopy> copies {}; ///< The copies inlined in it, each behind the one it is in.

    /// Code whose innermost copy is one and the same, up to where the next begins.
    struct Owner
    {
        uint32_t begin = 0;     ///< The module offset where it begins.
        uint32_t copy = Itself; ///< The copy's number, or Itself.
    };
    std::vector<Owner> owners {}; ///< Whose the code is, by offset; none if nothing is inlined.

    /// The rows as LineIndex gives them.
    [[nodiscard]] FunctionLines lines() const noexcept
    {
        return { .function = function, .body = body, .rows = rows };
    }

    /// Whether any of its code has a line. What the compiler makes by itself, such as a function that adjusts
    /// `this` for a virtual one, has rows of line 0 alone.
    [[nodiscard]] bool hasLines() const noexcept;

    /// The row whose code an instruction is in.
    /// @param offset The module offset.
    /// @return The row; null before the first one, and without rows.
    [[nodiscard]] SourceRow const* rowAt(uint32_t offset) const noexcept;

    /// The innermost copy an instruction is in.
    /// @param offset The module offset.
    /// @return Its number, or Itself.
    [[nodiscard]] uint32_t copyAt(uint32_t offset) const noexcept;

    /// How much memory it takes.
    /// @return The bytes, about.
    [[nodiscard]] uint64_t keptBytes() const noexcept;
};

/// What a question about functions may use beside what it reads.
struct Room
{
    LineIndex* lines = nullptr; ///< The line tables; null if there are none.
    uint64_t allowance = 0;     ///< The bytes that each of the kinds of decoded things may keep.
    /// Gives a visitor the rows of a function, those that breakpoints take their places from, and returns
    /// the number of their table; nothing for a function without rows.
    std::function<std::optional<uint32_t>(uint32_t, std::function<void(FunctionLines const&)> const&)> rowsOf;
    /// The units that may describe a function: FunctionUnits::candidates().
    std::function<std::vector<dwarf::Unit const*>(uint32_t)> unitsOf;
};

/// Finds what the debug information says about the functions of a module.
///
/// Several units may describe one function: a template or an inline function that two sources share. All that
/// is told of it comes from one of them: the one breakpoints take their places from (Room::rowsOf).
///
/// A function costs one walk over the entries of
/// its unit, which is shared with the unit's other functions, and one over its own.
class CodeFunctions
{
  public:
    /// @param info The debug information, which must outlive this object.
    /// @param map The module's code, which must outlive this object.
    /// @param names What names functions, which must outlive this object.
    CodeFunctions(dwarf::DebugInfo const& info, debug::CodeMap const& map, Names& names) noexcept:
        _info { &info }, _map { &map }, _names { &names }
    {
    }

    /// What is known about a function.
    /// @param function The function.
    /// @param room What may be used.
    /// @param meter What may be read; once it is spent, less is found, which is not kept.
    /// @return It; null for a function the module does not define.
    [[nodiscard]] std::shared_ptr<FunctionCode const> find(uint32_t function,
                                                           Room const& room,
                                                           ReadMeter const& meter);

    /// The name of a function, which costs less than find().
    /// @param function As for find(), as are the others.
    /// @return The name; empty if it is not known.
    [[nodiscard]] std::string nameOf(uint32_t function, Room const& room, ReadMeter const& meter);

    /// What names functions.
    /// @return The names.
    [[nodiscard]] Names& names() noexcept { return *_names; }

    /// How many kinds of decoded things it keeps, each of which may take Room::allowance: the functions of
    /// units, and functions.
    static constexpr auto Kinds = uint64_t { 2 };

    /// Lets go of decoded things until each kind takes no more than @p allowance.
    /// @param allowance The bytes.
    void trim(uint64_t allowance)
    {
        _entries.trim(allowance);
        _functions.trim(allowance);
    }

    /// How much memory the decoded things take.
    /// @return The bytes, about.
    [[nodiscard]] uint64_t decodedBytes() const noexcept
    {
        return _entries.keptBytes() + _functions.keptBytes();
    }

  private:
    /// How well an entry's code is that of a function in the module.
    enum class Match : uint8_t
    {
        Start, ///< It begins as the function does, but ends elsewhere: another compilation, or it was
               ///< changed.
        Whole, ///< It is the function.
    };

    /// The entry of a function of the module.
    struct FunctionEntry
    {
        uint32_t function = 0;
        uint32_t entry = 0;
        Match match = Match::Start;
    };

    /// The functions of a unit, by number, those that match whole first.
    using UnitFunctions = std::vector<FunctionEntry>;

    /// The functions of a unit; null if the meter is spent before its end.
    [[nodiscard]] std::shared_ptr<UnitFunctions const> functionsOf(dwarf::Unit const& unit,
                                                                   Room const& room,
                                                                   ReadMeter const& meter);

    /// The best entry for a function in a unit.
    [[nodiscard]] std::optional<FunctionEntry> entryIn(dwarf::Unit const& unit,
                                                       uint32_t function,
                                                       Room const& room,
                                                       ReadMeter const& meter);

    /// The best entry for a function in all units.
    /// @param table The line table its rows are in: only the units of that table count. Nothing without rows.
    [[nodiscard]] std::optional<FunctionEntry> bestEntry(uint32_t function,
                                                         std::optional<uint32_t> table,
                                                         Room const& room,
                                                         ReadMeter const& meter);

    /// The name of an entry; without what it is in once the meter is spent.
    [[nodiscard]] std::string nameOf(FunctionEntry const& entry, ReadMeter const& meter);

    dwarf::DebugInfo const* _info;
    debug::CodeMap const* _map;
    Names* _names;                         ///< Never null.
    RecentlyUsed<UnitFunctions> _entries;  ///< By the place of the unit.
    RecentlyUsed<FunctionCode> _functions; ///< By function.
};

} // namespace isoline::symbols::detail
