// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/LineTable.hpp>
#include <isoline/dwarf/Unit.hpp>
#include <isoline/symbols/DwarfSymbols.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/detail/RecentlyUsed.hpp>
#include <isoline/symbols/detail/SourceFiles.hpp>

namespace isoline::symbols::detail
{

/// A row of a line table, at a place in the module: the code from its offset up to that of the next row comes
/// from this place of the source.
struct SourceRow
{
    uint32_t offset = 0;                             ///< The module offset where the code begins.
    uint32_t file = 0;                               ///< The number of the file in its table.
    uint32_t line = 0;                               ///< The line, from 1; 0 for code of no line.
    uint32_t column = 0;                             ///< The column, from 1; 0 if it is not known.
    dwarf::LineFlags flags = dwarf::LineFlags::None; ///< What else is said.

    /// Equal when all are.
    [[nodiscard]] bool operator==(SourceRow const&) const noexcept = default;
};

/// The rows of one function, by rising offset, no two at one. The last one's code ends with the body.
struct FunctionLines
{
    uint32_t function = 0;           ///< The function, the imported ones first.
    debug::OffsetRange body {};      ///< Its body (debug::CodeMap::bodyOf()).
    std::span<SourceRow const> rows; ///< The rows, at least one.
};

/// The part of a function that sets its variables up: up to its first row with LineFlags::PrologueEnd, or
/// without one up to its second row. Before its end the frame base is not set, and no variable can be read.
/// @param lines The function's rows.
/// @return The range from the start of the body on; nothing where a function without such a row has but one.
[[nodiscard]] std::optional<debug::OffsetRange> prologueOf(FunctionLines const& lines) noexcept;

/// The line tables of a program: its files, and for each table the rows of the functions it describes.
///
/// Building it reads of each unit the root entry and of each line table the header, and no row. Rows are
/// decoded when they are asked for, and those of a few tables are kept. Units that name one table share it.
///
/// **What counts.** Rows of code that is not in the module are left out: a sequence of rows counts only if it
/// begins in the body of a function, its addresses never fall, and it ends where that body ends. So what a
/// linker or another tool dropped is out, whatever address it was given, and so is what describes another
/// compilation of an inline function than the one the linker kept. A tool that rewrites a module (Binaryen's
/// wasm-opt) may end the rows of a function before its body: such a function has no lines.
class LineIndex
{
  public:
    /// Reads which files the line tables name.
    /// @param info The debug information, which must outlive the index.
    /// @param map The module's code, which must outlive the index.
    /// @param prefixes The directories the client has under another name.
    /// @param memoryBudget What the index and @p info may keep together, in bytes.
    /// @return The index; TooLarge if the files alone take more. What cannot be read is left out:
    ///         firstFailure().
    [[nodiscard]] static std::expected<LineIndex, SymbolError> of(dwarf::DebugInfo const& info,
                                                                  debug::CodeMap const& map,
                                                                  std::span<PathPrefix const> prefixes,
                                                                  uint64_t memoryBudget);

    /// The files, whose uses name the tables by their number here.
    /// @return The files, as long as the index lives.
    [[nodiscard]] SourceFiles const& files() const noexcept { return _files; }

    /// The number of a unit's line table.
    /// @param unit The unit.
    /// @return The number; nothing if it has none that can be read.
    [[nodiscard]] std::optional<uint32_t> tableOf(dwarf::Unit const& unit) const;

    /// The unit that has a line table.
    /// @param table The table's number.
    /// @return The unit; null if several share the table.
    [[nodiscard]] dwarf::Unit const* unitOf(uint32_t table) const noexcept
    {
        return _tables[table].use == TableUse::Shared ? nullptr : _tables[table].unit;
    }

    /// The path of a file, as files() has it.
    /// @param table The number of a line table.
    /// @param number The file's number in it: SourceRow::file.
    /// @return The path; nothing if it is not known.
    [[nodiscard]] std::optional<std::string> pathOf(uint32_t table, uint32_t number) const;

    /// The header of a line table, for one who asks for many paths: reading it takes as long as it has files.
    /// @param table The table's number.
    /// @return It; or why it cannot be read.
    [[nodiscard]] dwarf::Expected<dwarf::LineTable> headerOf(uint32_t table) const;

    /// The path of a file, as files() has it.
    /// @param header What headerOf() gave for its table.
    /// @param number The file's number in it.
    /// @return The path; nothing if it is not known.
    [[nodiscard]] std::optional<std::string> pathOf(dwarf::LineTable const& header, uint32_t number) const;

    /// Gives the rows of each function that a table describes, in the table's order. A table whose rows are
    /// not kept is decoded, and kept if @p allowance has room.
    /// @param table The table's number.
    /// @param allowance What the rows kept, of all tables, may take, in bytes.
    /// @param readBudget How many bytes of .debug_line may be decoded; afterwards what is left, 0 if it did
    ///                   not suffice. Tables of a hostile module may overlap, so that each one is long.
    /// @param visitor Is called with the rows of each function, which are good until it returns.
    /// @return Nothing, or why the table could not be read to its end, after what comes before was given;
    ///         LimitReached if @p readBudget did not suffice.
    [[nodiscard]] dwarf::Expected<void> visit(uint32_t table,
                                              uint64_t allowance,
                                              uint64_t& readBudget,
                                              std::function<void(FunctionLines const&)> const& visitor);

    /// The first thing that could not be read: a unit's root, a table's header or the name of a file.
    /// @return The failure; nothing if there was none.
    [[nodiscard]] std::optional<dwarf::Error> const& firstFailure() const noexcept { return _firstFailure; }

    /// How much memory the files and the list of tables take on the heap.
    /// @return The bytes, about, which do not change.
    [[nodiscard]] uint64_t fixedBytes() const noexcept;

    /// How much memory the rows that are kept take on the heap.
    /// @return The bytes.
    [[nodiscard]] uint64_t rowBytes() const noexcept { return _decoded.keptBytes(); }

    /// Lets go of rows until the rest takes no more than @p allowance.
    /// @param allowance The bytes.
    void trim(uint64_t allowance) { _decoded.trim(allowance); }

  private:
    /// How many units name a line table.
    enum class TableUse : uint8_t
    {
        Own,    ///< One.
        Shared, ///< Several.
    };

    /// A line table.
    struct Table
    {
        dwarf::Unit const* unit = nullptr; ///< The first unit that names it.
        TableUse use = TableUse::Own;
        dwarf::LineCursor rows; ///< Before its first row.
    };

    /// The rows of a table, one function behind the other.
    struct Decoded
    {
        /// What FunctionLines says, with the end of its rows in the list instead of a view.
        struct Function
        {
            uint32_t function = 0;
            debug::OffsetRange body {};
            std::size_t rowsEnd = 0; ///< The first row begins at the end of the function before.
        };

        std::vector<Function> functions;
        std::vector<SourceRow> rows;
        dwarf::Expected<void> end {}; ///< What visit() returns.

        /// What the lists take.
        [[nodiscard]] uint64_t keptBytes() const noexcept
        {
            return sizeof(Decoded) + (functions.capacity() * sizeof(Function))
                   + (rows.capacity() * sizeof(SourceRow));
        }
    };

    LineIndex(dwarf::DebugInfo const& info, debug::CodeMap const& map, std::span<PathPrefix const> prefixes);

    /// Adds the table of @p unit with its files, unless another unit named it before.
    [[nodiscard]] dwarf::Expected<void> add(dwarf::Unit const& unit);

    dwarf::DebugInfo const* _info; ///< Never null.
    debug::CodeMap const* _map;    ///< Never null.
    SourceFiles _files;
    std::vector<Table> _tables;            ///< By number.
    std::map<uint64_t, uint32_t> _numbers; ///< The tables' numbers by their offsets.
    std::optional<dwarf::Error> _firstFailure;
    RecentlyUsed<Decoded> _decoded;
};

} // namespace isoline::symbols::detail
