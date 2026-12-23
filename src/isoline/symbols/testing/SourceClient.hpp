// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/api/Module.hpp>
#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/symbols/SymbolSource.hpp>

namespace isoline::symbols::testing
{

/// What a debugger's client does to show a guest as its source and to step through it: nothing but what
/// ISymbolSource::stepPlan(), LogicalFrame::entry and PausedGuestStack say.
class SourceClient
{
  public:
    /// @param symbols The source of the module, which must outlive this.
    /// @param module The module.
    SourceClient(ISymbolSource& symbols, api::Module const& module): _symbols { &symbols }, _module { module }
    {
    }

    /// The guest stopped.
    /// @param guest The guest.
    /// @param breakpoints The lines that breakpoints were set for at this place.
    /// @return How it goes on, where there is nothing to show yet; else nothing, and shown() is what a
    ///         person sees.
    [[nodiscard]] std::optional<debug::Resume> stopped(debug::PausedGuest& guest,
                                                       std::span<SourcePosition const> breakpoints);

    /// The person at the client asks for a step, at a stop that is shown.
    /// @param kind StepIn, StepOver or StepOut.
    /// @return How the guest goes on; nothing where the step runs nothing, and shown() is another frame.
    [[nodiscard]] std::optional<debug::Resume> step(debug::ResumeKind kind);

    /// The stack without the frames that are only about to begin, the innermost first.
    [[nodiscard]] std::span<LogicalFrame const> shown() const
    {
        return std::span { _frames }.subspan(_hidden);
    }

    /// Whether a step was given up, as it came to no line for too long.
    [[nodiscard]] bool hasGivenUp() const noexcept { return _turns >= MostTurns; }

  private:
    static constexpr auto MostTurns = std::size_t { 1000 };

    /// Shows one more of the hidden frames.
    /// @return How the guest goes on where that has nothing to show yet.
    [[nodiscard]] std::optional<debug::Resume> showOneMore();

    ISymbolSource* _symbols;
    api::Module _module;
    std::vector<LogicalFrame> _frames; ///< At the last stop shown.
    std::size_t _hidden = 0;           ///< How many of them are not shown.
    /// Where the guest stands; nothing in another module, of which the source knows nothing.
    std::optional<debug::CodeLocation> _where {};
    debug::ResumeKind _kind = debug::ResumeKind::Continue; ///< The step in progress.
    std::size_t _turns = 0;                                ///< How often it went on by itself.
};

/// The part of a function's name that a source writes where it calls it: without what it is in and without
/// the arguments of a template.
[[nodiscard]] std::string simpleName(std::string_view function);

/// The text of a line of a source of the guests, without the blanks around it and without a comment behind
/// it; `<file>` for a line of another source, and `?` for a frame without a position.
[[nodiscard]] std::string lineOf(LogicalFrame const& frame);

} // namespace isoline::symbols::testing
