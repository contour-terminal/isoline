// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/dwarf/Limits.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/symbols/FormatterRules.hpp>
#include <isoline/symbols/SymbolSource.hpp>

namespace isoline::symbols
{

/// Two names of one directory: a program is often compiled elsewhere than its source is read.
struct PathPrefix
{
    std::string debugInformation; ///< As the debug information has it, such as `/guest`.
    std::string client;           ///< As the client has it, such as `C:\work\guest`.
};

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
    /// How many bytes of location lists the variables of one stop may read, all questions together: many
    /// variables may name one long list. Behind that those with such a list are not available, until
    /// ISymbolSource::stack() begins the next stop.
    uint64_t locationBudget = uint64_t { 64 } << 20U;
    /// How many bytes may be decoded to find what one name means, such as one in a condition or a variable of
    /// a scope that is shown: a fraction of a second. Where it does not suffice, the answer is uncertain.
    /// The indexes of names are made once and do not count: that of all units is held to nameBudget, that of
    /// each unit to readBudget. A name in more units than indexes are kept of (16) counts those of the rest.
    uint64_t lookupBudget = uint64_t { 8 } << 20U;
    /// How to show values of library types. The C++ library is covered without any.
    Formatters formatters {};
};

/// The source behind a module, read from its DWARF of version 4 or 5.
///
/// Opening it reads the headers of the units alone. The first question about a file reads which files the
/// line tables name. A question about a line reads the rows of the tables that name its file, and entries of
/// a function only where it has more rows of the line than the one that begins it. A stack and a step read
/// the units of the functions they are in, and the first question for a function's name reads all entries.
///
/// Functions whose rows do not fit their body have no lines. Such rows are those of code that the linker
/// dropped, or of code that another tool rewrote behind the compiler.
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
    [[nodiscard]] std::expected<FileFit, SymbolError> fitOf(std::string_view path) override;
    [[nodiscard]] std::vector<std::expected<BreakpointPlaces, SymbolError>> placesOf(
        std::string_view path, std::span<uint32_t const> lines) override;
    [[nodiscard]] std::expected<BreakpointPlaces, SymbolError> placesOfFunction(
        std::string_view name) override;
    [[nodiscard]] std::expected<std::vector<SourcePosition>, SymbolError> linesWithCode(
        std::string_view path, uint32_t firstLine, uint32_t lastLine) override;
    [[nodiscard]] std::optional<SourcePosition> positionOf(debug::CodeLocation const& where) override;
    [[nodiscard]] std::vector<std::optional<SourcePosition>> positionsOf(
        std::span<debug::CodeLocation const> where) override;
    [[nodiscard]] std::vector<LogicalFrame> stack(IStack& physical) override;
    [[nodiscard]] std::optional<debug::OffsetRange> prologueAt(debug::CodeLocation const& where) override;
    [[nodiscard]] StepPlan stepPlan(LogicalFrame const& frame,
                                    debug::CodeLocation const& where,
                                    debug::ResumeKind kind) override;
    [[nodiscard]] std::optional<StepPlan> finishStep(debug::CodeLocation const& where,
                                                     debug::ResumeKind kind,
                                                     SteppedFrame begunIn) override;
    [[nodiscard]] std::vector<Scope> scopes(LogicalFrame const& frame) override;
    [[nodiscard]] Children variables(LogicalFrame const& frame,
                                     Scope const& scope,
                                     IGuest& guest,
                                     uint64_t first,
                                     uint32_t count) override;

    /// ISymbolSource::lookup(), as C++ finds names: the locals, the arguments, the members of `this`, then
    /// the variables and enumerators in what the function is in, outwards. Of the program it searches what
    /// was compiled together with the function, one source file with what that includes.
    /// @param walk It walks over no values, and takes nothing of it: SymbolOptions::lookupBudget bounds it.
    [[nodiscard]] Lookup lookup(LogicalFrame const& frame,
                                std::string_view name,
                                IGuest& guest,
                                NameWalk& walk) override;
    using ISymbolSource::lookup;

    /// ISymbolSource::languageOf(), as the unit has it in which the function was written: for an inlined
    /// one that is not always the unit of the code around it.
    [[nodiscard]] SourceLanguage languageOf(LogicalFrame const& frame) override;
    /// ISymbolSource::addressBits(), as the units have it.
    [[nodiscard]] uint32_t addressBits() const noexcept override;

    /// How much was read so far: what laziness is measured by.
    /// @return The counts, which go on rising.
    [[nodiscard]] dwarf::ReadCounters const& counters() const noexcept;

    /// How much memory the source keeps on the heap beside the sections, which SymbolOptions::memoryBudget
    /// bounds. It is added up anew by each call, over all units.
    /// @return The bytes, about.
    [[nodiscard]] uint64_t keptBytes() const noexcept;

  private:
    /// What it knows of the debug information, and how it finds it.
    class Reader;

    explicit DwarfSymbols(std::unique_ptr<Reader> reader) noexcept;

    std::unique_ptr<Reader> _reader; ///< Never null.
};

} // namespace isoline::symbols
