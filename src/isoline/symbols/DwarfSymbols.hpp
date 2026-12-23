// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Limits.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/symbols/FormatterRules.hpp>
#include <isoline/symbols/InlinedCalls.hpp>
#include <isoline/symbols/LineIndex.hpp>
#include <isoline/symbols/SourceFiles.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/detail/RecentlyUsed.hpp>

namespace isoline::symbols
{

namespace detail
{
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
    /// How many bytes of the entries one question about a line may decode, to tell the inlined copies of the
    /// line apart. Beyond it each run of the line's code counts as a copy of its own.
    uint64_t readBudget = uint64_t { 256 } << 20U;
    /// How to show values of library types. The C++ library is covered without any.
    Formatters formatters {};
};

/// The source behind a module, read from its DWARF of version 4 or 5.
///
/// Opening it reads the headers of the units alone. The first question about a file reads which files the
/// line tables name. A question about a line reads the rows of the tables that name its file, and entries of
/// a unit only where a function has the line more than once, as with a loop or an inlined function.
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
    [[nodiscard]] std::vector<Scope> scopes(LogicalFrame const& frame) override;
    [[nodiscard]] Children variables(LogicalFrame const& frame,
                                     Scope const& scope,
                                     IGuest& guest,
                                     uint64_t first,
                                     uint32_t count) override;

    ~DwarfSymbols() override;
    DwarfSymbols(DwarfSymbols const&) = delete;
    DwarfSymbols& operator=(DwarfSymbols const&) = delete;
    DwarfSymbols(DwarfSymbols&&) = delete;
    DwarfSymbols& operator=(DwarfSymbols&&) = delete;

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

    /// The places of one line, as placesOf() gives them.
    [[nodiscard]] std::expected<BreakpointPlaces, SymbolError> placesOfLine(std::string_view path,
                                                                            uint32_t line);

    /// Gives the rows of every function that a table with the file describes, table by table, together with
    /// what the file is called there.
    /// @param file The file.
    /// @param visitor Is called with the table, the file's uses in it and the rows.
    /// @return The first thing that could not be read, in these tables or in the index; nothing if there is
    ///         none.
    [[nodiscard]] std::optional<dwarf::Error> visitFile(
        LineIndex& lines,
        SourceFiles::File const& file,
        std::function<void(uint32_t, std::span<SourceFiles::Use const>, FunctionLines const&)> const&
            visitor);

    /// The inlined calls of the unit that has a line table.
    /// @param table The table.
    /// @param readBudget What may be decoded for it; afterwards what is left.
    /// @return The calls; null if they cannot be told.
    [[nodiscard]] std::shared_ptr<InlinedCalls const> callsOf(LineIndex const& lines,
                                                              uint32_t table,
                                                              uint64_t& readBudget);

    /// What each of the kinds of decoded things may take: rows, inlined calls, and what variables need.
    [[nodiscard]] uint64_t allowance() const noexcept;

    debug::CodeMap _map;
    SymbolOptions _options;
    dwarf::DebugInfo _info;
    std::optional<std::expected<LineIndex, SymbolError>> _lines; ///< Nothing before the first question.
    detail::RecentlyUsed<InlinedCalls> _calls;                   ///< By the number of the line table.
    std::unique_ptr<detail::VariableSource> _variables;          ///< Never null.
};

} // namespace isoline::symbols
