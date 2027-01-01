// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/symbols/FormatterRules.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/Target.hpp>
#include <isoline/symbols/detail/CompleteTypes.hpp>
#include <isoline/symbols/detail/LocalWrites.hpp>
#include <isoline/symbols/detail/NameSearch.hpp>
#include <isoline/symbols/detail/Names.hpp>
#include <isoline/symbols/detail/Variables.hpp>

namespace isoline::symbols::detail
{

/// What a frame's token says: LogicalFrame::token of DwarfSymbols.
struct FramePlace
{
    uint32_t scope = 0;    ///< Where the entry of the function is, or of the copy of an inlined one.
    uint32_t function = 0; ///< Where that of the function is whose code it is: `scope`, or one around it.
    uint32_t pc = 0;       ///< Where it stands, as DWARF counts: IStack::locationOf() less the code section.

    /// Equal when all are.
    [[nodiscard]] bool operator==(FramePlace const&) const noexcept = default;
};

/// @param place What a frame is found again by.
/// @return Its token. That of a frame without source is an empty one.
[[nodiscard]] FrameToken tokenOf(FramePlace const& place) noexcept;

/// @param token A token.
/// @return What tokenOf() made it of; nothing for an empty one.
[[nodiscard]] std::optional<FramePlace> placeOf(FrameToken const& token) noexcept;

/// What its token does not say of a frame.
struct FrameStanding
{
    std::vector<uint64_t> files {};       ///< The numbers its position's file has in its unit's line table.
    FrameBase frameBase = FrameBase::Set; ///< Whether it stands behind its function's prologue.
    std::vector<uint64_t> sourceFiles {}; ///< The numbers of the unit's own source file there.
    std::function<std::shared_ptr<LocalWrites const>()> writes {}; ///< FrameView::writes.
    std::function<LocalState(uint32_t local)> frameBaseLocal {};   ///< FrameView::frameBaseLocal.
};

/// How many bytes the questions for variables may decode.
struct VariableBudgets
{
    uint64_t locations = 0; ///< Of location lists, for the variables of one stop.
    uint64_t lookup = 0;    ///< To find what one name means.
};

/// The variables of frames, for DwarfSymbols: finds the entries a frame's token names, and keeps what reading
/// them takes from one question to the next.
class VariableSource
{
  public:
    /// @param info The debug information, which must outlive this object.
    /// @param limits What to read of a unit for its index, and to keep of names.
    /// @param budgets How much to read.
    /// @param functionName Names the function at an address, as DWARF counts, for pointers to functions.
    /// @param formatters The rules to show values by.
    /// @param allUnits Finds names in all units. Without it those of other units than the frame's are not
    ///                 found, and lookup() says so.
    /// @param allTypes Finds types in all units. Without it one that its unit only declares has no members.
    /// @param scopeOfType Tells what types are in. Without it the indexes of their units do, at a higher
    /// price.
    VariableSource(dwarf::DebugInfo const& info,
                   NameLimits const& limits,
                   VariableBudgets const& budgets,
                   std::function<std::optional<std::string>(uint64_t)> functionName,
                   Formatters formatters = {},
                   AskAllUnits allUnits = nullptr,
                   AskForTypes allTypes = nullptr,
                   AskForScope scopeOfType = nullptr);

    /// What completes the types keeps the address of what names them.
    VariableSource(VariableSource const&) = delete;
    VariableSource(VariableSource&&) = delete;
    VariableSource& operator=(VariableSource const&) = delete;
    VariableSource& operator=(VariableSource&&) = delete;
    ~VariableSource() = default;

    /// The groups of variables a frame has, without empty ones.
    /// @param frame The frame.
    /// @return Its arguments, its locals and the statics of its unit.
    [[nodiscard]] std::vector<Scope> scopes(LogicalFrame const& frame);

    /// Some of the variables of a scope.
    /// @param frame The frame.
    /// @param standing What else is known of it.
    /// @param scope One of its scopes().
    /// @param guest What to read them through; the values keep it.
    /// @param first The first one, from 0.
    /// @param count How many at most.
    /// @return The values, which are good as long as this object, too.
    [[nodiscard]] Children variables(LogicalFrame const& frame,
                                     FrameStanding standing,
                                     Scope const& scope,
                                     IGuest& guest,
                                     uint64_t first,
                                     uint32_t count);

    /// ISymbolSource::lookup(): what findName() finds.
    /// @param frame The frame.
    /// @param standing What else is known of it.
    /// @param name The name.
    /// @param guest What to read the value through, which keeps it.
    /// @return The value, which is good as long as this object, too; or none.
    [[nodiscard]] Lookup lookup(LogicalFrame const& frame,
                                FrameStanding standing,
                                std::string_view name,
                                IGuest& guest);

    /// Starts to count anew what is read for location lists: the guest has stopped again.
    void beginStop() noexcept { _lists = LocationLists { _info->counters(), _budgets.locations }; }

    /// How much memory this object keeps on the heap.
    /// @return The bytes, about.
    [[nodiscard]] uint64_t keptBytes() const noexcept
    {
        return _names.keptBytes() + _completeTypes.keptBytes();
    }

    /// Lets go of what can be read again, until the rest takes no more than @p allowance.
    /// @param allowance The bytes.
    void trim(uint64_t allowance)
    {
        _completeTypes.trim(allowance / ShareOfTypes);
        _names.trim(allowance - _completeTypes.keptBytes());
    }

    /// What names types and functions.
    /// @return It, as long as this object.
    [[nodiscard]] Names& names() noexcept { return _names; }

  private:
    /// Which part of the room is for what is known of types in other units.
    static constexpr auto ShareOfTypes = uint64_t { 16 };

    /// Where a frame stands; nothing for one without source.
    [[nodiscard]] std::optional<FrameView> viewOf(LogicalFrame const& frame) const;

    /// The same, with what its token does not say.
    [[nodiscard]] std::optional<FrameView> viewOf(LogicalFrame const& frame, FrameStanding standing) const;

    /// What the values of a guest read.
    /// @param toComplete What a page of them may read of other units.
    [[nodiscard]] std::shared_ptr<ValueContext const> contextOf(IGuest& guest,
                                                                uint64_t toComplete = Types::BytesToComplete);

    dwarf::DebugInfo const* _info; ///< Never null.
    Formatters _formatters;
    Names _names;
    CompleteTypes _completeTypes;
    VariableBudgets _budgets;
    LocationLists _lists;
    std::function<std::optional<std::string>(uint64_t)> _functionName;
    AskAllUnits _allUnits; ///< May be empty.
};

} // namespace isoline::symbols::detail
