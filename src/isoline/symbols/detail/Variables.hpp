// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include <isoline/dwarf/Attribute.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Expression.hpp>
#include <isoline/dwarf/Ranges.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/dwarf/Unit.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/detail/DwarfValue.hpp>
#include <isoline/symbols/detail/Formatter.hpp>
#include <isoline/symbols/detail/LocalWrites.hpp>

namespace isoline::symbols::detail
{

/// The text of a variable whose declaration the function has not reached.
inline constexpr auto NotYetDeclaredText = std::string_view { "not yet declared" };

/// Finds locations in lists, up to a number of bytes read for it: many variables may name one long list.
class LocationLists
{
  public:
    /// @param counters What counts the bytes read: DebugInfo::counters(), which must outlive this object.
    /// @param budget How many may be read for location lists.
    explicit LocationLists(dwarf::ReadCounters const& counters, uint64_t budget) noexcept:
        _counters { &counters }, _budget { budget }
    {
    }

    /// dwarf::locationAt().
    /// @param location The attribute.
    /// @param pc The address.
    /// @return What holds there, or nothing; LimitReached once the budget is spent.
    [[nodiscard]] dwarf::Expected<std::optional<dwarf::LocationAt>> at(dwarf::Attribute const& location,
                                                                       uint64_t pc);

    /// From where on the debug information says without a break that a piece of a variable is where it is.
    struct Claim
    {
        dwarf::ExpressionPiece piece {}; ///< The piece, as the entry around the address has it.
        uint64_t begin = 0;              ///< Where the first entry begins that says so.
    };

    /// What a list says at an address.
    struct Claims
    {
        std::vector<Claim> pieces {}; ///< In their order; none if no entry of the list is around the address.
        /// Where the entries begin that adjoin each other up to the one around the address, in their order.
        std::vector<uint64_t> entries {};
        uint64_t end = 0; ///< Where the last of them ends.
    };

    /// Follows the pieces of a variable back through its list. A compiler begins a new entry wherever one of
    /// them moves, and repeats the others in it: these have been where they are since an entry before, also
    /// where that has the variable in one piece or cuts it otherwise. What ends at a gap, or is somewhere
    /// else in between, begins anew.
    /// @param location The attribute.
    /// @param pc The address.
    /// @return What it says. LimitReached once the budget is spent.
    [[nodiscard]] dwarf::Expected<Claims> claimsAt(dwarf::Attribute const& location, uint64_t pc);

  private:
    [[nodiscard]] uint64_t bytesRead() const noexcept;

    dwarf::ReadCounters const* _counters;
    uint64_t _budget; ///< What is left.
};

/// Whether the frame base of a function can be read.
enum class FrameBase : uint8_t
{
    NotSet, ///< Within its prologue, which sets it.
    Set,
};

/// Where a logical frame stands, as its variables need it.
struct FrameView
{
    dwarf::Entry scope;    ///< The function, or the copy of an inlined one.
    dwarf::Entry function; ///< The function whose code it is: `scope`, or what that is inlined in.
    uint64_t pc = 0;       ///< The address of the instruction, as DWARF counts.
    FrameBase frameBase = FrameBase::Set; ///< Whether the frame base can be read there.
    uint32_t line = 0;                    ///< The line it stands on; 0 if that is not known.
    std::vector<uint64_t> files {};       ///< The numbers of that line's file in the unit's line table.
    /// Finds where `function` writes its locals, once a variable is in one; null if it cannot, and then each
    /// is taken for unchanged.
    std::function<std::shared_ptr<LocalWrites const>()> writes {};
    /// Whether the local with the frame base of `function` still has it at `pc` (frameBaseLocalAt()); null if
    /// nobody can tell, and then it is taken for unchanged.
    std::function<LocalState(uint32_t local)> frameBaseLocal {};
};

/// The entries of a function's variables where a frame stands.
struct FrameVariables
{
    std::vector<dwarf::Entry> arguments {}; ///< In their order.
    /// Those of the innermost block first, so that the first of a name is the one the program means. Behind
    /// them come those that an inlined copy says nothing about: if one of them has the name of another, it
    /// may be the one that is meant, though it is the later.
    std::vector<dwarf::Entry> locals {};
};

/// Finds the variables of a frame. Those of blocks it does not stand in are left out, and so are those the
/// compiler made for itself. One of an inlined function that the copy says nothing about is there too,
/// whichever block of the function it is in: it was optimised out.
/// @param frame The frame.
/// @return Them; those found so far if one cannot be read.
[[nodiscard]] FrameVariables variablesOf(FrameView const& frame);

/// Makes values of variables.
class VariableReader
{
  public:
    /// @param context What the values read.
    /// @param lists What finds locations, which must outlive this object.
    /// @param frame The frame; nothing for variables outside of functions, which need none.
    /// @param formats The rules to show the values by; null to show them as the language has them.
    VariableReader(std::shared_ptr<ValueContext const> context,
                   LocationLists& lists,
                   std::optional<FrameView> frame = {},
                   std::shared_ptr<FormatContext> formats = nullptr);

    /// The value of a variable.
    /// @param variable Its entry.
    /// @return The value, named without what it is in for a frame's, and with it for one outside of
    ///         functions. One declared behind the line the frame stands on says so.
    [[nodiscard]] Value valueOf(dwarf::Entry const& variable);

    /// Values of some variables.
    /// @param variables Their entries.
    /// @param first The first one, from 0.
    /// @param count How many at most.
    /// @return Them, no more than PageSize.
    [[nodiscard]] Children page(std::span<dwarf::Entry const> variables, uint64_t first, uint32_t count);

    /// Values of some variables of a unit.
    /// @param unit The unit.
    /// @param places The places of their entries, UnitIndex::statics().
    /// @param first The first one, from 0.
    /// @param count How many at most.
    /// @return Them, no more than PageSize.
    [[nodiscard]] Children page(dwarf::Unit const& unit,
                                std::span<uint32_t const> places,
                                uint64_t first,
                                uint32_t count);

  private:
    /// Whether a variable is declared on a later line than the frame stands on.
    [[nodiscard]] bool isDeclaredLater(dwarf::Entry const& variable) const;

    /// Where a variable is.
    [[nodiscard]] Place placeOf(dwarf::Entry const& variable, Type const& type);

    /// The code that a variable of the frame belongs to: that of the innermost block it is in.
    [[nodiscard]] dwarf::AddressRange codeOf(dwarf::Entry const& variable);

    /// Whether the local that a piece of a variable is in still has it.
    /// @param variable The variable.
    /// @param claims Its claims, which the first question finds.
    /// @param local The local.
    /// @param bit Where the piece begins.
    [[nodiscard]] LocalState stateOf(dwarf::Entry const& variable,
                                     std::optional<LocationLists::Claims>& claims,
                                     uint32_t local,
                                     uint64_t bit);

    /// Where the frame base of the frame's function leads; nothing if it cannot be read.
    [[nodiscard]] std::optional<dwarf::Location> const& frameBase();

    std::shared_ptr<ValueContext const> _context;
    LocationLists* _lists;
    std::optional<FrameView> _frame;
    std::shared_ptr<FormatContext> _formats;                  ///< Null without rules.
    std::optional<std::optional<dwarf::Location>> _frameBase; ///< Nothing before the first use.
    std::optional<std::optional<LocalStates>> _locals;        ///< As _frameBase.
    /// The code of the block each variable is in, by the places of their entries; nothing before the first
    /// use.
    std::optional<std::map<uint64_t, dwarf::AddressRange>> _blocks;
};

} // namespace isoline::symbols::detail
