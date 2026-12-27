// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/dap/Address.hpp>
#include <isoline/dap/Limits.hpp>
#include <isoline/dap/Protocol.hpp>
#include <isoline/dap/detail/ClientFiles.hpp>
#include <isoline/dap/detail/HitCondition.hpp>
#include <isoline/dap/detail/HitFrame.hpp>
#include <isoline/dap/detail/LogMessage.hpp>
#include <isoline/dap/detail/ModuleView.hpp>
#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/symbols/Expression.hpp>
#include <isoline/symbols/SymbolSource.hpp>

namespace isoline::dap::detail
{

/// What a breakpoint is set for.
enum class BreakpointKind : uint8_t
{
    Line,
    Function,
    Instruction,
};

/// The breakpoints that one request replaces.
struct BreakpointGroup
{
    BreakpointKind kind = BreakpointKind::Line; ///< Their kind.
    /// For lines, the client's file. Its spellings are of one group, and another file of the client's is of
    /// another.
    std::string file {};

    /// Equal when both are.
    [[nodiscard]] bool operator==(BreakpointGroup const&) const = default;
};

/// A breakpoint as a client asks for it. One that is asked for again, equal in everything, is the same one.
struct AskedBreakpoint
{
    int64_t line = 0;                      ///< For BreakpointKind::Line, the line, from 1.
    int64_t column = 0;                    ///< Likewise the column; it tells breakpoints apart, no more.
    std::string name {};                   ///< For BreakpointKind::Function, the function.
    std::optional<CodeAddress> address {}; ///< For BreakpointKind::Instruction; nothing where it is none.
    std::string condition {};              ///< An expression; empty for none.
    std::string hitCondition {};           ///< HitCondition's text; empty for none.
    std::string logMessage {};             ///< What to write in place of a stop; empty for a stop.

    /// Equal when all are.
    [[nodiscard]] bool operator==(AskedBreakpoint const&) const = default;
};

/// What became of a breakpoint that was asked for.
struct BreakpointState
{
    /// Whether the guest stops for it.
    enum class Set : uint8_t
    {
        No,
        Yes,
    };

    Set set = Set::No;            ///< Whether it does. Where not, `message` says why.
    std::optional<int64_t> id {}; ///< Its id; nothing for one beyond the limits, which is not kept.
    std::string message {};       ///< What a person should know: why it is not set, or what is lost.
    symbols::SourcePosition
        position {}; ///< The line really used, 0 where there is none; and of lines the client's file.
    std::optional<CodeAddress> address {}; ///< Its first instruction.
};

/// What a note on a breakpoint is.
enum class NoteKind : uint8_t
{
    Notice, ///< Of the breakpoint itself: what is not known of it.
    Log,    ///< A log message, which one thread wrote.
};

/// What a person is told of a breakpoint.
struct BreakpointNote
{
    NoteKind kind = NoteKind::Notice;    ///< What it is.
    std::string text {};                 ///< It.
    symbols::SourcePosition position {}; ///< For a log message, its line, if that is known.
};

/// What the breakpoints at an instruction say of a stop there.
struct BreakpointHit
{
    std::vector<int64_t> ids {};                   ///< Those for which it stops; none: the guest goes on.
    BreakpointKind kind = BreakpointKind::Line;    ///< The first one's.
    std::vector<symbols::SourcePosition> lines {}; ///< Theirs, as symbols::shownFrames() wants them.
    std::string description {}; ///< Why it stops where that is not plain; empty for breakpoints that hold.
    /// What a person should be told of it: log messages, and once for each breakpoint what is not known.
    std::vector<BreakpointNote> notes {};
};

/// The breakpoints of a session. The debugger's own are set one for each instruction, however many of a
/// client's are there: so it reports an instruction once, and all of them are asked at that stop.
///
/// A breakpoint that cannot be set says so: it is never dropped silently.
///
/// One that is set at the instruction before which the guest is parked for that very change is for the next
/// time the guest comes there: this time it was there already.
///
/// The hits of one are counted over all threads together, as gdb and LLDB do: `== 3` is the third hit of any
/// thread. Nothing of a hit is kept but that count, so a condition and a log message are of the thread that
/// came there, whichever stopped before.
///
/// Used while the debugger may be (debug::Debugger).
class Breakpoints
{
  public:
    /// @param debugger Where they are set; must outlive it.
    /// @param modules The program's modules, in the order of CodeAddress::module; must outlive it, and stay.
    /// @param files Which files paths mean; must outlive it.
    /// @param limits How many there may be.
    Breakpoints(debug::Debugger& debugger,
                std::span<ModuleView const> modules,
                ClientFiles& files,
                Limits const& limits);

    /// Sets the breakpoints of a group, in place of those it had. One that it had already keeps its id and
    /// the count of its hits.
    /// @param group The group.
    /// @param asked Its breakpoints from now on.
    /// @return What became of each, in the order of @p asked.
    [[nodiscard]] std::vector<BreakpointState> replace(BreakpointGroup const& group,
                                                       std::span<AskedBreakpoint const> asked);

    /// The guest came to an instruction with a breakpoint: asks each that is there. One whose condition
    /// holds, or that has none, counts the hit.
    /// @param where The instruction.
    /// @param frame What the conditions and log messages are evaluated in.
    /// @return Whether to stop.
    [[nodiscard]] BreakpointHit hit(CodeAddress const& where, IHitFrame& frame);

  private:
    /// Of a breakpoint whose reasons are ever new, the console tells no more than these. The stop has each.
    static constexpr auto MostReasons = std::size_t { 16 };

    /// An instruction by module and offset, in the order of the code.
    using Key = std::pair<uint32_t, uint32_t>;

    /// Where a breakpoint is to be set.
    struct Place
    {
        std::size_t module = 0;              ///< The module, counted from 0.
        debug::CodeLocation location {};     ///< The instruction.
        symbols::SourcePosition position {}; ///< symbols::BreakpointPlace::position.
    };

    /// What was found of a breakpoint's places.
    struct Found
    {
        std::vector<Place> places {};
        symbols::SourcePosition position {}; ///< BreakpointState::position.
        std::vector<std::string> notes {};   ///< Why there are no places, or why some may be missing.
    };

    /// A breakpoint that is kept.
    struct Row
    {
        BreakpointGroup group;
        AskedBreakpoint asked;
        std::optional<symbols::Expression> condition {}; ///< Read once, and evaluated at every hit.
        std::optional<HitCondition> hitCondition {};
        std::optional<LogMessage> logMessage {};
        std::string refusal {}; ///< What is wrong with one of these; it is not set then.
        BreakpointState state {};
        std::vector<Place> places {};  ///< Those that are set.
        uint64_t hits = 0;             ///< How often any thread came to one of them, and the condition held.
        std::set<std::string> told {}; ///< The reasons that a person was told; MostReasons at most.
    };

    /// An instruction with a breakpoint of the debugger.
    struct Stop
    {
        debug::BreakpointId breakpoint {}; ///< The debugger's.
        std::vector<int64_t> rows {};      ///< Whose it is, by their ids, which rise.
    };

    /// Whether a breakpoint stops the guest, or that it is not known.
    enum class Holds : uint8_t
    {
        No,
        Yes,
        NotKnown, ///< The guest stops, unless there is a log message, and the person is told why.
    };

    /// What a breakpoint says of a hit.
    struct Judgement
    {
        Holds holds = Holds::Yes;
        std::string reason {};             ///< For Holds::NotKnown, why.
        std::optional<std::string> log {}; ///< What to write; Holds::No then.
    };

    /// Whether a breakpoint that the guest came to stops it. The one place that knows of conditions, counts
    /// and log messages.
    [[nodiscard]] Judgement judge(Row& row, symbols::SourcePosition const& line, IHitFrame& frame) const;

    /// A new row, whose texts are read.
    [[nodiscard]] static Row rowOf(int64_t id, BreakpointGroup const& group, AskedBreakpoint const& asked);

    /// The places of breakpoints on lines of a file, one answer for each.
    [[nodiscard]] std::vector<Found> placesOfLines(FileChoice const& file,
                                                   std::span<AskedBreakpoint const* const> asked) const;
    /// Adds those that one module has for a file.
    /// @param file The file.
    /// @param module The module.
    /// @param lines The lines, each with whom it is for.
    void addPlacesOfLines(std::string const& file,
                          std::size_t module,
                          std::span<uint32_t const> lines,
                          std::span<Found> found) const;
    [[nodiscard]] Found placesOfFunction(std::string_view name) const;
    [[nodiscard]] Found placeOfInstruction(std::optional<CodeAddress> const& address) const;

    /// Adds the function of a module that has no source for it, by the name that the module itself gives it.
    void addNamedFunction(std::size_t module, std::string_view name, Found& found) const;

    /// Sets a row's breakpoints.
    void set(int64_t id, Row& row, Found found);

    /// Sets the debugger's breakpoint for a place of a row, unless there is one.
    /// @return The place, which is the next one where the guest cannot stop at @p place.
    [[nodiscard]] std::expected<Place, debug::BreakpointError> take(int64_t id, Place place);

    /// Clears what a row has.
    void clear(int64_t id, Row const& row);

    [[nodiscard]] static Key keyOf(Place const& place) noexcept
    {
        return { static_cast<uint32_t>(place.module), place.location.offset };
    }

    debug::Debugger* _debugger;
    std::span<ModuleView const> _modules;
    ClientFiles* _files;
    std::size_t _most;               ///< The most rows.
    std::size_t _mostOfRequest;      ///< The most of one replace().
    std::size_t _mostLogged;         ///< The most bytes of a log message.
    std::map<int64_t, Row> _rows {}; ///< By id, which is the order they were asked for in.
    std::map<Key, Stop> _stops {};
    int64_t _lastId = 0; ///< Ids are never used again.
};

} // namespace isoline::dap::detail
