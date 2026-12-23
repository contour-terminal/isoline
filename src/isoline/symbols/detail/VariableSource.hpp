// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <isoline/dwarf/AddressIndex.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/symbols/FormatterRules.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/Target.hpp>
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

/// The variables of frames, for DwarfSymbols: finds the entries a frame's token names, and keeps what reading
/// them takes from one question to the next.
class VariableSource
{
  public:
    /// @param info The debug information, which must outlive this object.
    /// @param limits What to read of a unit for its index, and to keep of names.
    /// @param formatters The rules to show values by, beside the built-in ones.
    VariableSource(dwarf::DebugInfo const& info, NameLimits const& limits, Formatters formatters = {});

    /// The groups of variables a frame has, without empty ones.
    /// @param frame The frame.
    /// @return Its arguments, its locals and the statics of its unit.
    [[nodiscard]] std::vector<Scope> scopes(LogicalFrame const& frame);

    /// Some of the variables of a scope.
    /// @param frame The frame.
    /// @param files The numbers its position's file has in its unit's line table.
    /// @param frameBase Whether it stands behind its function's prologue.
    /// @param scope One of its scopes().
    /// @param guest What to read them through; the values keep it.
    /// @param first The first one, from 0.
    /// @param count How many at most.
    /// @return The values, which are good as long as this object, too.
    [[nodiscard]] Children variables(LogicalFrame const& frame,
                                     std::vector<uint64_t> files,
                                     FrameBase frameBase,
                                     Scope const& scope,
                                     IGuest& guest,
                                     uint64_t first,
                                     uint32_t count);

    /// The name of the function whose code is at an address.
    /// @param address The address, as DWARF counts.
    /// @return The name; nothing if no function is described there.
    [[nodiscard]] std::optional<std::string> functionNameAt(uint64_t address);

    /// Starts to count anew what is read for location lists: the guest has stopped again.
    void beginStop() noexcept { _lists = LocationLists { _info->counters() }; }

    /// How much memory this object keeps on the heap.
    /// @return The bytes, about.
    [[nodiscard]] uint64_t keptBytes() const noexcept;

    /// Lets go of what can be read again, until the rest takes no more than @p allowance.
    /// @param allowance The bytes.
    void trim(uint64_t allowance);

    /// What names types and functions.
    /// @return It, as long as this object.
    [[nodiscard]] Names& names() noexcept { return _names; }

  private:
    /// Where a frame stands; nothing for one without source.
    [[nodiscard]] std::optional<FrameView> viewOf(LogicalFrame const& frame) const;

    dwarf::DebugInfo const* _info; ///< Never null.
    Formatters _formatters;
    Names _names;
    LocationLists _lists;
    std::optional<dwarf::Expected<dwarf::AddressIndex>> _addresses; ///< Nothing before the first use.
};

} // namespace isoline::symbols::detail
