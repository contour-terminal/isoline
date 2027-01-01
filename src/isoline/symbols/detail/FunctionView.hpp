// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/Target.hpp>
#include <isoline/symbols/detail/CodeFunctions.hpp>
#include <isoline/symbols/detail/FunctionIndex.hpp>
#include <isoline/symbols/detail/LineIndex.hpp>
#include <isoline/symbols/detail/NameSearch.hpp>
#include <isoline/symbols/detail/Names.hpp>
#include <isoline/symbols/detail/QualifiedName.hpp>
#include <isoline/symbols/detail/ReadMeter.hpp>

namespace isoline::symbols::detail
{

/// What FunctionView may use, fixed at its construction.
struct FunctionLimits
{
    uint64_t readBudget = 0;  ///< The bytes of the sections one question may read.
    uint64_t nameBudget = 0;  ///< The bytes that reading all names, once, may take of them.
    uint64_t answerBytes = 0; ///< The memory one stack may take, about.
};

/// The part of DwarfSymbols that knows functions: their names, the logical stack, and steps.
///
/// Its functions are those of ISymbolSource, told what they may use.
class FunctionView
{
  public:
    /// @param info The debug information, which must outlive this object.
    /// @param map The module's code, which must outlive this object.
    /// @param names What names functions, which must outlive this object.
    /// @param limits What it may use.
    FunctionView(dwarf::DebugInfo const& info,
                 debug::CodeMap const& map,
                 Names& names,
                 FunctionLimits const& limits);

    /// Reads the names of all functions, once, for placesOfFunction().
    /// @param allowance How much memory they may take, in bytes.
    void readNames(uint64_t allowance);

    /// ISymbolSource::placesOfFunction(), among the names read by readNames().
    [[nodiscard]] std::expected<BreakpointPlaces, SymbolError> placesOfFunction(std::string_view name,
                                                                                Room const& room);

    /// The name of the function at an address, for a pointer to one.
    /// @param address The address, as DWARF counts.
    /// @param room What may be used.
    /// @return The name; nothing if there is no function or it has none.
    [[nodiscard]] std::optional<std::string> nameAt(uint64_t address, Room const& room);

    /// ISymbolSource::stack().
    [[nodiscard]] std::vector<LogicalFrame> stack(IStack const& physical, Room const& room);

    /// ISymbolSource::prologueAt().
    [[nodiscard]] std::optional<debug::OffsetRange> prologueAt(debug::CodeLocation const& where,
                                                               Room const& room);

    /// ISymbolSource::stepPlan().
    [[nodiscard]] StepPlan stepPlan(LogicalFrame const& frame,
                                    debug::CodeLocation const& where,
                                    debug::ResumeKind kind,
                                    Room const& room);

    /// ISymbolSource::finishStep().
    [[nodiscard]] std::optional<StepPlan> finishStep(debug::CodeLocation const& where,
                                                     debug::ResumeKind kind,
                                                     SteppedFrame begunIn,
                                                     Room const& room);

    /// What all units have of a name; readNames() goes before.
    /// @param name The name, with what it is in.
    /// @return The places of the entries that may be meant.
    [[nodiscard]] NamesInUnits named(QualifiedName const& name) const;

    /// The types of a name that some unit describes; readNames() goes before.
    /// @param path The names of what the type is in, the outermost first, and its own.
    /// @return As AskForTypes gives them.
    [[nodiscard]] NamedPlaces typesNamed(std::span<std::string_view const> path) const;

    /// The number of what a type is in, as FunctionIndex::scopeOfType().
    /// @param name The name of the type.
    /// @param place Its entry.
    /// @return The number; nothing if it is not known, or before readNames().
    [[nodiscard]] std::optional<uint32_t> scopeOfType(std::string_view name, uint64_t place) const;

    /// Lets go of decoded things until each kind (CodeFunctions::Kinds) takes no more than @p allowance.
    /// @param allowance The bytes.
    void trim(uint64_t allowance) { _functions.trim(allowance); }

    /// How much memory is kept for good, which grows with the first questions alone.
    /// @return The bytes.
    [[nodiscard]] uint64_t fixedBytes() const noexcept
    {
        return _index.has_value() ? _index->keptBytes() : 0;
    }

    /// How much memory the decoded things take.
    /// @return The bytes, about.
    [[nodiscard]] uint64_t decodedBytes() const noexcept { return _functions.decodedBytes(); }

  private:
    class PathsOfFiles;

    /// The frames at a place, the innermost first.
    [[nodiscard]] std::vector<LogicalFrame> framesAt(FunctionCode const& code,
                                                     uint32_t offset,
                                                     PathsOfFiles& paths,
                                                     ReadMeter const& meter);

    /// Whether a person who asked for a name means a function.
    [[nodiscard]] bool isMeant(std::string_view typed, dwarf::Entry const& function);

    dwarf::DebugInfo const* _info;
    debug::CodeMap const* _map;
    FunctionLimits _limits;
    CodeFunctions _functions;
    std::optional<FunctionIndex> _index; ///< Nothing before readNames().
};

} // namespace isoline::symbols::detail
