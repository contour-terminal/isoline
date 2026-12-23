// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/testing/SourceClient.hpp>

#include <algorithm>
#include <cstddef>
#include <format>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/dwarf/testing/DebugGuest.hpp>
#include <isoline/symbols/PausedGuestTarget.hpp>
#include <isoline/symbols/SymbolSource.hpp>

namespace isoline::symbols::testing
{

using debug::ResumeKind;

std::optional<debug::Resume> SourceClient::stopped(debug::PausedGuest& guest,
                                                   std::span<SourcePosition const> breakpoints)
{
    auto physical = PausedGuestStack { guest, _module };
    _where = physical.locationOf(0);
    auto const isStep = guest.reason() == debug::StopReason::Step;
    if (isStep && _where.has_value())
        if (auto plan = _symbols->finishStep(*_where, _kind); plan.has_value() && ++_turns < MostTurns)
            return plan;
    // A step in goes on through a function of a module without source.
    if (isStep && !_where.has_value() && _kind == ResumeKind::StepIn && ++_turns < MostTurns)
    {
        auto const& frame = guest.frames().front();
        auto const code = debug::CodeMap::of(*guest.moduleOf(frame)).value();
        return debug::Resume { .kind = _kind, .within = { code.bodyOf(frame.location.function).value() } };
    }

    auto const before = std::vector<LogicalFrame>(shown().begin(), shown().end());
    _frames = _symbols->stack(physical);
    _hidden = static_cast<std::size_t>(std::ranges::find(_frames, FrameEntry::Inside, &LogicalFrame::entry)
                                       - _frames.begin());
    // At a breakpoint down to the innermost frame on its line.
    if (guest.reason() == debug::StopReason::Breakpoint)
    {
        auto const asked = std::ranges::find_if(_frames, [breakpoints](LogicalFrame const& frame) {
            return frame.position.has_value()
                   && std::ranges::any_of(breakpoints, [&frame](SourcePosition const& each) {
                          return each.path == frame.position->path && each.line == frame.position->line;
                      });
        });
        _hidden = std::min(_hidden, static_cast<std::size_t>(asked - _frames.begin()));
    }
    // A step in that came back to its line in its frame is to go into the call that is about to begin.
    auto const isWhereItWas = [&] {
        return isSameFrame(shown(), before) && shown().front().position.has_value()
               && before.front().position.has_value()
               && shown().front().position->line == before.front().position->line;
    };
    if (isStep && _kind == ResumeKind::StepIn && _hidden > 0 && isWhereItWas())
        return showOneMore();
    return std::nullopt;
}

std::optional<debug::Resume> SourceClient::step(ResumeKind kind)
{
    _turns = 0;
    if (shown().empty() || !shown().front().position.has_value())
    {
        // Without source it is of one instruction, or out, and done where it stops.
        _kind = ResumeKind::Continue;
        return _where.has_value() ? _symbols->stepPlan(shown().front(), *_where, kind)
                                  : debug::Resume { .kind = kind };
    }
    _kind = kind;
    if (kind == ResumeKind::StepIn && _hidden > 0)
        return showOneMore();
    return _symbols->stepPlan(shown().front(), _where.value(), kind);
}

std::optional<debug::Resume> SourceClient::showOneMore()
{
    --_hidden;
    if (shown().front().position.has_value())
        return std::nullopt;
    return _symbols->stepPlan(shown().front(), _where.value(), _kind);
}

std::string simpleName(std::string_view function)
{
    auto name = std::string {};
    auto depth = 0;
    for (auto const letter: function)
    {
        depth -= letter == '>' ? 1 : 0;
        if (depth == 0 && letter != '<' && letter != '>')
            name += letter;
        depth += letter == '<' ? 1 : 0;
    }
    auto const separator = name.rfind("::");
    return separator == std::string::npos ? name : name.substr(separator + 2);
}

std::string lineOf(LogicalFrame const& frame)
{
    if (!frame.position.has_value())
        return "?";
    constexpr auto Guests = std::string_view { "/guest/" };
    auto const& path = frame.position->path;
    if (!path.starts_with(Guests))
        return path.substr(path.rfind('/') + 1);
    auto const source = dwarf::testing::readGuestFile(std::string_view { path }.substr(Guests.size()));
    auto line = std::string {};
    for (auto const each:
         source | std::views::split('\n') | std::views::drop(frame.position->line - 1) | std::views::take(1))
        line = std::string { std::string_view { each } };
    auto const text = std::string_view { line }.substr(std::min(line.find_first_not_of(' '), line.size()));
    auto const code = text.substr(0, text.find("//"));
    return std::string { code.substr(0, code.find_last_not_of(' ') + 1) };
}

} // namespace isoline::symbols::testing
