// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/symbols/LineIndex.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/Target.hpp>
#include <isoline/symbols/detail/CodeFunctions.hpp>
#include <isoline/symbols/detail/FunctionIndex.hpp>
#include <isoline/symbols/detail/QualifiedName.hpp>
#include <isoline/symbols/detail/ReadMeter.hpp>

namespace isoline::symbols::detail
{

/// What FunctionView may use, fixed at its construction.
struct FunctionLimits
{
    uint64_t readBudget = 0;  ///< The bytes of the sections one question may read.
    uint64_t nameBudget = 0;  ///< The bytes that reading all names, once, may take of them.
    uint64_t nameBytes = 0;   ///< The memory that what names functions may keep.
    uint64_t answerBytes = 0; ///< The memory one stack may take, about.
};

/// Where a frame's variables are described, which is what its FrameToken says.
struct FrameEntries
{
    uint64_t scope = 0;    ///< The place of the entry of the function, or of the inlined copy.
    uint64_t function = 0; ///< The place of the entry of the function whose code it is.
    uint32_t pc = 0;       ///< The instruction the frame stands at, as DWARF counts.
};

/// Reads a frame's token.
/// @param token The token, as stack() gave it.
/// @return What it says; nothing for a frame without an entry.
[[nodiscard]] std::optional<FrameEntries> entriesOf(FrameToken const& token) noexcept;

/// The part of DwarfSymbols that knows functions: their names, the logical stack, and steps.
///
/// Its functions are those of ISymbolSource, told what they may use.
class FunctionView
{
  public:
    /// @param info The debug information, which must outlive this object.
    /// @param map The module's code, which must outlive this object.
    /// @param limits What it may use.
    FunctionView(dwarf::DebugInfo const& info, debug::CodeMap const& map, FunctionLimits const& limits);

    /// Reads the names of all functions, once, for placesOfFunction().
    /// @param allowance How much memory they may take, in bytes.
    void readNames(uint64_t allowance);

    /// ISymbolSource::placesOfFunction(), among the names read by readNames().
    [[nodiscard]] std::expected<BreakpointPlaces, SymbolError> placesOfFunction(std::string_view name,
                                                                                Room const& room);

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
                                                     Room const& room);

    /// ISymbolSource::scopes().
    [[nodiscard]] static std::vector<Scope> scopes(LogicalFrame const& frame);

    /// Lets go of decoded things until each kind (CodeFunctions::Kinds) takes no more than @p allowance.
    /// @param allowance The bytes.
    void trim(uint64_t allowance) { _functions.trim(allowance); }

    /// How much memory is kept for good, which grows with the first questions alone.
    /// @return The bytes.
    [[nodiscard]] uint64_t fixedBytes() const noexcept
    {
        return _functions.fixedBytes() + (_index.has_value() ? _index->keptBytes() : 0);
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
    [[nodiscard]] bool isMeant(QualifiedName const& wanted, dwarf::Entry const& function);

    dwarf::DebugInfo const* _info;
    debug::CodeMap const* _map;
    FunctionLimits _limits;
    CodeFunctions _functions;
    std::optional<FunctionIndex> _index; ///< Nothing before readNames().
};

} // namespace isoline::symbols::detail
