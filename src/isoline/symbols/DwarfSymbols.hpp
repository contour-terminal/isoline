// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Limits.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/detail/FunctionUnits.hpp>
#include <isoline/symbols/detail/InlinedCalls.hpp>
#include <isoline/symbols/detail/LineIndex.hpp>
#include <isoline/symbols/detail/LinePlaces.hpp>
#include <isoline/symbols/detail/RecentlyUsed.hpp>
#include <isoline/symbols/detail/SourceFiles.hpp>

namespace isoline::symbols
{

namespace detail
{
    class FunctionView;
    struct Room;
    class VariableSource;
} // namespace detail

/// How DwarfSymbols reads, fixed at its construction.
struct SymbolOptions
{
    /// Directories the client has under another name than the debug information.
    std::vector<PathPrefix> prefixes {};
    /// What to refuse in damaged or hostile debug information.
    dwarf::Limits limits {};
    /// How many bytes the source may keep beside the sections. What was decoded goes first; if the names of
    /// the files alone, or the abbreviations, take more, questions are answered by TooLarge.
    uint64_t memoryBudget = uint64_t { 64 } << 20U;
    /// How much one question may read: bytes of line tables, bytes for entries, and instructions, this many
    /// of each. Where it does not suffice for the tables or the instructions, the answer is TooLarge. Without
    /// the entries the inlined copies of a line cannot be told apart: it has more places than it needs, and
    /// none in a copy where no row begins a statement.
    uint64_t readBudget = uint64_t { 256 } << 20U;
    /// How many bytes may be decoded, once, to find functions by name: about three times those of the
    /// entries. Of a larger program the functions behind them are not found, and the answers say so.
    uint64_t nameBudget = uint64_t { 1 } << 30U;
};

/// The source behind a module, read from its DWARF of version 4 or 5.
///
/// Opening it reads the headers of the units alone. The first question about a file reads which files the
/// line tables name. A question about a line reads the rows of the tables that name its file, and entries of
/// a function only where it has more rows of the line than the one that begins it. A stack and a step read
/// the units of the functions they are in, and the first question for a function's name reads all entries.
///
/// Functions whose rows do not fit their body have no lines, as LineIndex says.
///
/// The debug information may be damaged or hostile: what cannot be read is left out, nothing else is.
class DwarfSymbols final: public ISymbolSource
{
  public:
    /// Opens the debug information in a module's own custom sections.
    /// @param map The module's code, which the source keeps alive.
    /// @param options How to read.
    /// @return The source; NoDebugInformation, ExternalDebugInformation with the name of the file that has it
    ///         (createFrom()), Damaged, or TooLarge.
    [[nodiscard]] static std::expected<std::unique_ptr<DwarfSymbols>, SymbolError> create(
        debug::CodeMap map, SymbolOptions options = {});

    /// Opens debug information from elsewhere, such as the file an ExternalDebugInformation names.
    /// @param map The code of the module that is debugged.
    /// @param sections The sections, whose bytes must outlive the source.
    /// @param options How to read.
    /// @return The source; NoDebugInformation without .debug_info, Damaged, or TooLarge.
    [[nodiscard]] static std::expected<std::unique_ptr<DwarfSymbols>, SymbolError> createFrom(
        debug::CodeMap map, dwarf::Sections const& sections, SymbolOptions options = {});

    DwarfSymbols(DwarfSymbols const&) = delete;
    DwarfSymbols& operator=(DwarfSymbols const&) = delete;
    DwarfSymbols(DwarfSymbols&&) = delete;
    DwarfSymbols& operator=(DwarfSymbols&&) = delete;
    ~DwarfSymbols() override;

    [[nodiscard]] std::vector<std::string> files() override;
    [[nodiscard]] std::vector<std::expected<BreakpointPlaces, SymbolError>> placesOf(
        std::string_view path, std::span<uint32_t const> lines) override;
    [[nodiscard]] std::expected<BreakpointPlaces, SymbolError> placesOfFunction(
        std::string_view name) override;
    [[nodiscard]] std::expected<std::vector<SourcePosition>, SymbolError> linesWithCode(
        std::string_view path, uint32_t firstLine, uint32_t lastLine) override;
    [[nodiscard]] std::optional<SourcePosition> positionOf(debug::CodeLocation const& where) override;
    [[nodiscard]] std::vector<LogicalFrame> stack(IStack& physical) override;
    [[nodiscard]] std::optional<debug::OffsetRange> prologueAt(debug::CodeLocation const& where) override;
    [[nodiscard]] StepPlan stepPlan(LogicalFrame const& frame,
                                    debug::CodeLocation const& where,
                                    debug::ResumeKind kind) override;
    [[nodiscard]] std::optional<StepPlan> finishStep(debug::CodeLocation const& where,
                                                     debug::ResumeKind kind) override;
    [[nodiscard]] std::vector<Scope> scopes(LogicalFrame const& frame) override;
    [[nodiscard]] Children variables(LogicalFrame const& frame,
                                     Scope const& scope,
                                     IGuest& guest,
                                     uint64_t first,
                                     uint32_t count) override;

    /// How much was read so far: what laziness is measured by.
    /// @return The counts, which go on rising.
    [[nodiscard]] dwarf::ReadCounters const& counters() const noexcept { return _info.counters(); }

    /// How much memory the source keeps on the heap beside the sections, which SymbolOptions::memoryBudget
    /// bounds. It is added up anew by each call, over all units.
    /// @return The bytes, about.
    [[nodiscard]] uint64_t keptBytes() const noexcept;

  private:
    DwarfSymbols(debug::CodeMap map, dwarf::DebugInfo info, SymbolOptions options);

    /// The line tables, whose files are read by the first call.
    /// @return The index; NoCode if there are no line tables, or TooLarge.
    [[nodiscard]] std::expected<std::reference_wrapper<LineIndex>, SymbolError> lines();

    /// A file that was found, and the line tables that name it.
    struct FileInTables
    {
        std::reference_wrapper<LineIndex> lines;                ///< The tables.
        std::string path;                                       ///< Its path, in the client's form.
        std::vector<std::span<SourceFiles::Use const>> uses {}; ///< For each table what it calls the file.
    };

    /// What one question of the client may still do, and what it did not learn.
    struct Question
    {
        uint64_t tableBytes; ///< How many bytes of .debug_line may be decoded.
        uint64_t entryBytes; ///< How many bytes may be decoded for entries.
        uint64_t steps;      ///< How many instructions may be looked at.
        std::string lost;    ///< What could not be read first: BreakpointPlaces::detail.
        /// The table whose unit callsOf() read whole last, and its calls: they may be too large to be kept
        /// for the next question.
        std::optional<uint32_t> callsTable {};
        std::shared_ptr<InlinedCalls const> calls {};
        /// The table in whose unit functions were searched for last, and how many.
        std::optional<uint32_t> searchedTable {};
        uint64_t searches = 0;

        /// A question that may do @p budget of each.
        Question(uint64_t budget, std::string lostBefore):
            tableBytes { budget }, entryBytes { budget }, steps { budget }, lost { std::move(lostBefore) }
        {
        }

        /// Notes what could not be read, unless something was noted before.
        void lose(std::string what)
        {
            if (lost.empty())
                lost = std::move(what);
        }
    };

    /// Finds the file a client means.
    /// @return It; an error that says why not.
    [[nodiscard]] std::expected<FileInTables, SymbolError> fileOf(std::string_view path);

    /// Gives the rows of every function that the tables of a file describe, table by table, together with
    /// what the file is called there.
    /// @param file The file.
    /// @param question What may be read, which notes tables that cannot be.
    /// @param visitor Is called with the file's uses in the table and the rows.
    /// @return Nothing; TooLarge if the question may not read as much.
    [[nodiscard]] std::expected<void, SymbolError> visitFile(
        FileInTables const& file,
        Question& question,
        std::function<void(std::span<SourceFiles::Use const>, FunctionLines const&)> const& visitor);

    /// The first line with code from each of @p lines on, over all functions.
    /// @param file The file, afterwards with those tables alone that have code of these lines.
    /// @return The lines, rising, each once; TooLarge.
    [[nodiscard]] std::expected<std::vector<uint32_t>, SymbolError> nearestLines(
        FileInTables& file, std::span<uint32_t const> lines, Question& question);

    /// The places of lines with code.
    /// @param lines The lines, rising.
    /// @return For each line its places; TooLarge.
    [[nodiscard]] std::expected<std::map<uint32_t, std::vector<debug::CodeLocation>>, SymbolError>
    placesByLine(FileInTables const& file, std::span<uint32_t const> lines, Question& question);

    /// The code in a function where lines begin, with its copies told apart only if a line would have none
    /// otherwise.
    /// @param table The function's line table.
    /// @param function The function.
    /// @param code The code of the lines.
    /// @return The code that counts: copiesIn().
    [[nodiscard]] std::vector<CopyCode> beginningsIn(LineIndex const& lines,
                                                     uint32_t table,
                                                     FunctionLines const& function,
                                                     std::span<LineCode const> code,
                                                     Question& question);

    /// The inlined calls in a function. Its own entries are read, if they can be found, and not those of its
    /// unit; but once several functions of a unit were asked for, reading it whole is cheaper.
    /// @param table The line table of the function's rows.
    /// @param function The function.
    /// @return The calls, good for its code; null if they cannot be told, which @p question notes.
    [[nodiscard]] std::shared_ptr<InlinedCalls const> callsOf(LineIndex const& lines,
                                                              uint32_t table,
                                                              FunctionLines const& function,
                                                              Question& question);

    /// The inlined calls in the function alone.
    /// @return The calls; nothing if its entry is not found, or not to be searched for.
    [[nodiscard]] std::optional<dwarf::Expected<InlinedCalls>> searchCalls(dwarf::Unit const& unit,
                                                                           uint32_t table,
                                                                           FunctionLines const& function,
                                                                           Question& question);

    /// Reads the ranges of the units, once.
    void readUnits();

    /// Lets go of decoded things until each kind takes no more than its share of the memory.
    void shareOut();

    /// The units that may describe a function, whose ranges are read by the first call.
    /// @param function The function, which the module defines.
    /// @return The units, in their order.
    [[nodiscard]] std::vector<dwarf::Unit const*> unitsOf(uint32_t function);

    /// Gives the rows of a function: those of the first unit whose rows count (LineIndex), so the same that
    /// places are taken from.
    /// @param function The function.
    /// @param visitor Is called with the rows, once, if there are some. They are good until it returns.
    /// @return The number of their line table; nothing for a function without rows.
    std::optional<uint32_t> visitFunction(uint32_t function,
                                          std::function<void(FunctionLines const&)> const& visitor);

    /// What a question about functions may use.
    [[nodiscard]] detail::Room room();

    /// What is kept that never goes.
    [[nodiscard]] uint64_t fixedBytes() const noexcept;

    /// What each of the kinds of decoded things may take: rows, inlined calls, and what variables need.
    [[nodiscard]] uint64_t allowance() const noexcept;

    debug::CodeMap _map;
    SymbolOptions _options;
    dwarf::DebugInfo _info;
    std::optional<std::expected<LineIndex, SymbolError>> _lines; ///< Nothing before the first question.
    std::optional<FunctionUnits> _units;                         ///< As _lines.
    detail::RecentlyUsed<InlinedCalls> _calls;                   ///< By the number of the line table.
    std::unique_ptr<detail::VariableSource> _variables;          ///< Never null.
    std::unique_ptr<detail::FunctionView> _functions; ///< Functions, the stack and steps; never null.
};

} // namespace isoline::symbols
