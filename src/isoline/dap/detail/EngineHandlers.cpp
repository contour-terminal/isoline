// SPDX-License-Identifier: Apache-2.0
#include <isoline/dap/detail/EngineHandlers.hpp>

#include <core/Utils.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <limits>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/dap/Address.hpp>
#include <isoline/dap/detail/BreakpointRequests.hpp>
#include <isoline/dap/detail/Breakpoints.hpp>
#include <isoline/dap/detail/ClientPositions.hpp>
#include <isoline/dap/detail/ModuleView.hpp>
#include <isoline/dap/detail/Output.hpp>
#include <isoline/dap/detail/StoppedException.hpp>
#include <isoline/symbols/DwarfSymbols.hpp>
#include <isoline/symbols/PausedProgram.hpp>
#include <isoline/symbols/StepDriver.hpp>
#include <isoline/symbols/SymbolSource.hpp>

namespace isoline::dap::detail
{

namespace
{
    /// How a stop of the engine is shown, but one at a breakpoint.
    struct StopRow
    {
        debug::StopReason reason; ///< The engine's reason.
        StopKind kind;            ///< The protocol's.
    };

    constexpr auto StopRows = std::to_array<StopRow>({
        { .reason = debug::StopReason::Step, .kind = StopKind::Step },
        { .reason = debug::StopReason::Pause, .kind = StopKind::Pause },
        { .reason = debug::StopReason::Entry, .kind = StopKind::Entry },
        { .reason = debug::StopReason::Trap, .kind = StopKind::Exception },
        { .reason = debug::StopReason::Throw, .kind = StopKind::Exception },
    });

    /// How a stop at a breakpoint is shown.
    struct BreakpointStop
    {
        BreakpointKind breakpoint; ///< What the first breakpoint that holds was set for.
        StopKind stop;             ///< The protocol's.
    };

    constexpr auto BreakpointStops = std::to_array<BreakpointStop>({
        { .breakpoint = BreakpointKind::Line, .stop = StopKind::Breakpoint },
        { .breakpoint = BreakpointKind::Function, .stop = StopKind::FunctionBreakpoint },
        { .breakpoint = BreakpointKind::Instruction, .stop = StopKind::InstructionBreakpoint },
    });

    /// How far a step goes.
    enum class StepUnit : uint8_t
    {
        Line,
        Instruction,
    };

    /// A step's `granularity`.
    struct GranularityRow
    {
        std::string_view name; ///< Its name.
        StepUnit unit;         ///< What it is here.
    };

    // The debug information tells lines, not statements.
    constexpr auto Granularities = std::to_array<GranularityRow>({
        { .name = "statement", .unit = StepUnit::Line },
        { .name = "line", .unit = StepUnit::Line },
        { .name = "instruction", .unit = StepUnit::Instruction },
    });

    /// The program as the step driver sees it. A pause that a person asked for never comes to a step's own
    /// stop (SessionLogic), so whatever pause such a stop answers was the session's, to change breakpoints
    /// say, and the step goes on.
    class SteppedProgram final: public symbols::IPausedProgram
    {
      public:
        SteppedProgram(debug::PausedGuest& guest, std::span<symbols::ModuleSymbols const> modules):
            _program { guest, modules }
        {
        }

        [[nodiscard]] symbols::InnermostCode innermost() override { return _program.innermost(); }
        [[nodiscard]] bool answersPauseRequest() override { return false; }
        [[nodiscard]] debug::OffsetRange innermostBody() override { return _program.innermostBody(); }
        [[nodiscard]] std::vector<symbols::LogicalFrame> frames() override { return _program.frames(); }

      private:
        symbols::PausedProgram _program;
    };

    /// The answer to a request whose arguments ask for what is not there.
    Answer refused(std::string detail)
    {
        return { .body = std::unexpected {
                     RequestError { .code = RequestErrorCode::BadValue, .detail = std::move(detail) } } };
    }

    constexpr bool isControl(char character) noexcept
    {
        return static_cast<unsigned char>(character) < 0x20 || character == 0x7F;
    }

    /// A count or position the client gave, of which a negative one is 0.
    std::size_t countIn(json::Value const& value, std::size_t absent)
    {
        auto const number = value.asInteger();
        return number.has_value() ? static_cast<std::size_t>(std::max(*number, int64_t { 0 })) : absent;
    }
} // namespace

std::string shownName(std::string_view name, std::size_t most)
{
    auto shown = std::string { name.substr(0, endOfCharacters(name.substr(0, most))) };
    std::ranges::replace_if(shown, isControl, '?');
    if (shown.size() < name.size())
        shown += "...";
    return shown;
}

EngineHandlers::EngineHandlers(IDebuggee& program,
                               debug::Debugger& debugger,
                               IGuestAccess& guest,
                               Limits const& limits,
                               ClientFeatures const& client,
                               SourceSettings const& settings,
                               std::vector<symbols::FormatterRules> const& embedderRules):
    _program { &program },
    _guest { &guest },
    _limits { limits },
    _positions { client },
    _modules { openedModules(optionsOf(settings, embedderRules)) },
    _breakpoints { debugger, _modules, limits },
    _driver { symbols::StepLimits { .turns = limits.stepTurns } },
    _variables { *this, limits, client }
{
    for (auto const& each: _modules)
        if (each.symbols != nullptr)
            _sources.push_back({ .module = each.module, .source = *each.symbols });
}

void EngineHandlers::tell(std::string_view about, std::string_view what)
{
    _introduction.push_back(outputEvent(OutputCategory::Console, std::format("{}: {}\n", about, what)));
}

symbols::SymbolOptions EngineHandlers::optionsOf(SourceSettings const& settings,
                                                 std::vector<symbols::FormatterRules> const& embedderRules)
{
    auto options = symbols::SymbolOptions { .prefixes = settings.sourceMap,
                                            .formatters = { .embedder = embedderRules,
                                                            .builtIn = settings.builtInRules } };
    for (auto const& file: settings.ruleFiles)
    {
        auto rules = symbols::FormatterRules::read(file.text);
        if (rules.has_value())
            options.formatters.user.push_back(*std::move(rules));
        else
            tell(std::format("{}:{}:{}", file.path, rules.error().line, rules.error().column),
                 std::format("{}. No rule of this file is used", rules.error().message));
    }
    return options;
}

std::vector<ModuleView> EngineHandlers::openedModules(symbols::SymbolOptions const& options)
{
    auto views = std::vector<ModuleView> {};
    for (auto const& [index, module]: core::views::enumerate(_program->modules()))
    {
        views.push_back(opened(module, options));
        _introduction.push_back(event(
            "module",
            json::Object {
                { "reason", "new" },
                { "module",
                  json::Object { { "id", static_cast<int64_t>(index) + 1 }, { "name", module.name } } } }));
    }
    return views;
}

ModuleView EngineHandlers::opened(ModuleEntry const& module, symbols::SymbolOptions const& options)
{
    auto map = debug::CodeMap::of(module.module);
    if (!map.has_value())
    {
        tell(module.name, "made without debug code, so nothing in it stops");
        return { .name = module.name, .module = module.module };
    }
    auto const isExternal =
        std::ranges::any_of(module.externalSections.bytes, [](auto const& bytes) { return !bytes.empty(); });
    auto symbols = isExternal ? symbols::DwarfSymbols::createFrom(*map, module.externalSections, options)
                              : symbols::DwarfSymbols::create(*map, options);
    if (symbols.has_value())
        return { .name = module.name,
                 .module = module.module,
                 .map = *std::move(map),
                 .symbols = *std::move(symbols) };
    // What a component's glue lacks is no news.
    if (module.role != ModuleRole::Glue)
        tell(module.name,
             std::format("{}, so its code is shown without its source",
                         shownName(symbols::describe(symbols.error()), _limits.nameBytes)));
    return { .name = module.name, .module = module.module, .map = *std::move(map) };
}

std::span<EngineHandlers::Row const> EngineHandlers::rows() noexcept
{
    static constexpr auto Rows = std::to_array<Row>({
        { .command = Command::SetBreakpoints, .answer = &EngineHandlers::setBreakpoints },
        { .command = Command::SetFunctionBreakpoints, .answer = &EngineHandlers::setFunctionBreakpoints },
        { .command = Command::SetInstructionBreakpoints,
          .answer = &EngineHandlers::setInstructionBreakpoints },
        { .command = Command::BreakpointLocations, .answer = &EngineHandlers::breakpointLocations },
        { .command = Command::ExceptionInfo, .answer = &EngineHandlers::exceptionInfo },
        { .command = Command::StackTrace, .answer = &EngineHandlers::stackTrace },
        { .command = Command::Scopes, .answer = &EngineHandlers::scopes },
        { .command = Command::Variables, .answer = &EngineHandlers::variables },
        { .command = Command::SetVariable, .answer = &EngineHandlers::setVariable },
        { .command = Command::Next, .answer = &EngineHandlers::next },
        { .command = Command::StepIn, .answer = &EngineHandlers::stepIn },
        { .command = Command::StepOut, .answer = &EngineHandlers::stepOut },
    });
    return Rows;
}

Answer EngineHandlers::answer(Command command, Request const& request)
{
    auto const all = rows();
    auto const row = std::ranges::find(all, command, &Row::command);
    if (row != all.end())
        return (this->*row->answer)(request);
    return { .body = std::unexpected {
                 RequestError { .code = RequestErrorCode::Unsupported, .detail = request.command } } };
}

std::vector<ThreadEntry> EngineHandlers::threads()
{
    auto threads = _program->threads();
    // A program between its last thread's end and its own has none.
    if (threads.empty())
        threads.push_back({ .id = 1, .name = "main", .state = ThreadState::Ready });
    return threads;
}

Decision EngineHandlers::decide(debug::StopReason reason)
{
    if (reason == debug::StopReason::Breakpoint)
        return decideBreakpoint();
    // The person continued a guest that waited for the host in the middle of a step, which the engine keeps.
    if (reason == debug::StopReason::Step && _stepping == Stepping::No)
        return { .verdict = debug::Resume { .kind = debug::ResumeKind::Continue } };
    if (auto plan = look(reason); plan.has_value())
        return { .verdict = *std::move(plan) };
    auto stop = shownStop(std::ranges::find(StopRows, reason, &StopRow::reason)->kind);
    if (auto exception = describeException(*_guest->pausedGuest(), *_program, _limits.nameBytes);
        exception.has_value())
        stop.text = std::move(exception->description);
    return { .verdict = std::move(stop) };
}

Decision EngineHandlers::decideBreakpoint()
{
    auto const& frame = _guest->pausedGuest()->frames().front();
    auto const module = placeOf(*_guest->pausedGuest()->moduleOf(frame));
    auto hit = module.has_value() ? _breakpoints.hit({ .module = static_cast<uint32_t>(*module) + 1,
                                                       .offset = frame.location.offset })
                                  : BreakpointHit {};
    auto events = std::vector<json::Object> {};
    for (auto const& note: hit.notes)
        events.push_back(outputEvent(OutputCategory::Console, note + "\n"));
    // The driver is not asked: a step in progress goes on, and what else is true of the instruction comes
    // next.
    if (hit.ids.empty())
        return { .verdict = debug::Resume { .kind = debug::ResumeKind::Proceed },
                 .events = std::move(events) };
    // A stop that is not a step's is shown whatever the driver has in progress.
    static_cast<void>(look(debug::StopReason::Breakpoint, hit.lines));
    auto stop = shownStop(std::ranges::find(BreakpointStops, hit.kind, &BreakpointStop::breakpoint)->stop);
    stop.hitBreakpoints = std::move(hit.ids);
    return { .verdict = std::move(stop), .events = std::move(events) };
}

Answer EngineHandlers::replaceBreakpoints(Request const& request, BreakpointKind kind)
{
    auto const read = readBreakpointRequest(kind, request.arguments, _positions);
    if (!read.has_value())
        return { .body = std::unexpected { read.error() } };
    return { .body = breakpointAnswer(_breakpoints.replace(read->group, read->asked), _positions) };
}

Answer EngineHandlers::breakpointLocations(Request const& request)
{
    auto const path = request.arguments["source"]["path"].asString();
    if (!path.has_value())
        return refused("the source has no `path`, and files are known by that alone");
    constexpr auto MostLine = int64_t { std::numeric_limits<uint32_t>::max() };
    auto const asked = request.arguments["line"].asInteger().value_or(0);
    auto const first = std::max(_positions.lineFrom(asked), int64_t { 1 });
    auto const last =
        std::min(_positions.lineFrom(request.arguments["endLine"].asInteger().value_or(asked)), MostLine);
    auto lines = std::set<uint32_t> {};
    if (first <= last)
        for (auto const& each: _sources)
        {
            auto const found = each.source.get().linesWithCode(
                *path, static_cast<uint32_t>(first), static_cast<uint32_t>(last));
            // A module that does not know the file has no line of it.
            if (found.has_value())
                for (auto const& position: *found)
                    lines.insert(position.line);
            else if (found.error().code != symbols::SymbolErrorCode::NoSuchFile
                     && found.error().code != symbols::SymbolErrorCode::NoCode)
                return refused(symbols::describe(found.error()));
        }
    auto locations = json::Array {};
    for (auto const line: lines)
        locations.emplace_back(json::Object { { "line", _positions.lineTo(line) } });
    return { .body = json::Object { { "breakpoints", std::move(locations) } } };
}

Answer EngineHandlers::exceptionInfo(Request const& request)
{
    if (request.arguments["threadId"].asInteger() != _stoppedThread)
        return refused(
            std::format("only the thread that stopped can have an exception, which is {}", _stoppedThread));
    auto exception = describeException(*_guest->pausedGuest(), *_program, _limits.nameBytes);
    if (!exception.has_value())
        return refused("the program did not stop for an exception");
    return { .body = json::Object { { "exceptionId", std::move(exception->id) },
                                    { "description", std::move(exception->description) },
                                    { "breakMode", "always" } } };
}

ShownStop EngineHandlers::shownPause()
{
    // At a pause the driver ends any step, and gives nothing.
    static_cast<void>(look(debug::StopReason::Pause));
    return shownStop(StopKind::Pause);
}

void EngineHandlers::continued()
{
    _stepping = Stepping::No;
}

std::optional<symbols::StepPlan> EngineHandlers::look(debug::StopReason reason,
                                                      std::span<symbols::SourcePosition const> lines)
{
    auto program = SteppedProgram { *_guest->pausedGuest(), _sources };
    return _driver.stopped(program, reason, lines);
}

ShownStop EngineHandlers::shownStop(StopKind kind)
{
    auto const threads = this->threads();
    auto const running = std::ranges::find(threads, ThreadState::Runs, &ThreadEntry::state);
    _stoppedThread = running != threads.end() ? running->id : threads.front().id;
    _stepping = Stepping::No;
    return { .kind = kind,
             .threadId = _stoppedThread,
             .description = _driver.hasGivenUp() ? std::string { "The step came to no line of the source" }
                                                 : std::string {} };
}

Answer EngineHandlers::step(Request const& request, debug::ResumeKind kind)
{
    if (request.arguments["threadId"].asInteger() != _stoppedThread)
        return refused(std::format("only the thread that stopped can step, which is {}", _stoppedThread));
    auto const name = request.arguments["granularity"].asString().value_or(Granularities.front().name);
    auto const granularity = std::ranges::find(Granularities, name, &GranularityRow::name);
    if (granularity == Granularities.end())
        return refused(std::format("there is no granularity `{}`", name));

    // The driver steps by lines. Of an instruction the engine knows all there is.
    auto plan = granularity->unit == StepUnit::Instruction ? std::optional { debug::Resume { .kind = kind } }
                                                           : _driver.step(kind);
    // The step may have gone into an inlined call that is about to begin, which has no instruction to run.
    if (!plan.has_value())
        return { .body = json::Value {}, .next = shownStop(StopKind::Step) };
    _stepping = Stepping::Yes;
    return { .body = json::Value {}, .next = *std::move(plan) };
}

void EngineHandlers::resumed()
{
    _firstFrame += static_cast<int64_t>(std::exchange(_framesGiven, 0));
    // The values first: they read the guest through the other.
    _variables.resumed();
    _paused.reset();
}

std::optional<FrameView> EngineHandlers::frame(std::size_t place)
{
    auto const frames = _driver.shown();
    if (place >= frames.size())
        return std::nullopt;
    if (!_paused.has_value())
        _paused.emplace(*_guest->pausedGuest(), _sources);
    auto const physical = frames[place].physicalFrame;
    auto* const source = _paused->sourceOf(physical);
    if (source == nullptr)
        return std::nullopt;
    return FrameView { .source = source, .frame = &frames[place], .guest = &_paused->guest(physical) };
}

Answer EngineHandlers::scopes(Request const& request)
{
    auto const id = *request.arguments["frameId"].asInteger();
    if (id >= 1 && id < _firstFrame)
        return { .body = std::unexpected { RequestError { .code = RequestErrorCode::StaleReference } } };
    if (id < 1 || std::cmp_greater_equal(id - _firstFrame, _framesGiven))
        return refused(std::format("there is no frame {}", id));
    return _variables.scopes(static_cast<std::size_t>(id - _firstFrame));
}

Answer EngineHandlers::stackTrace(Request const& request)
{
    // The driver has the frames of the thread that stopped alone.
    if (request.arguments["threadId"].asInteger() != _stoppedThread)
        return refused(
            std::format("only the frames of the thread that stopped are known, which is {}", _stoppedThread));
    auto& guest = *_guest->pausedGuest();
    auto const frames = _driver.shown();
    auto const start = std::min(countIn(request.arguments["startFrame"], 0), frames.size());
    // No count, and 0, are all frames.
    auto const asked = countIn(request.arguments["levels"], 0);
    auto const count =
        std::min({ frames.size() - start, asked == 0 ? frames.size() : asked, _limits.framesOfAnswer });
    _framesGiven = frames.size();
    auto shown = json::Array {};
    shown.reserve(count);
    for (auto const index: std::views::iota(start, start + count))
        shown.emplace_back(frameOf(_firstFrame + static_cast<int64_t>(index), guest, frames[index]));
    return { .body = json::Object { { "stackFrames", std::move(shown) }, { "totalFrames", frames.size() } } };
}

json::Object EngineHandlers::frameOf(int64_t id,
                                     debug::PausedGuest& guest,
                                     symbols::LogicalFrame const& frame) const
{
    auto shown = json::Object { { "id", id }, { "name", "[host]" }, { "line", 0 }, { "column", 0 } };
    auto const& physical = guest.frames()[frame.physicalFrame];
    auto const* const module = guest.moduleOf(physical);
    if (module == nullptr)
    {
        shown.set("presentationHint", "label");
        return shown;
    }
    if (frame.position.has_value())
    {
        shown.set("source", ClientPositions::sourceOf(frame.position->path));
        shown.set("line", _positions.lineTo(frame.position->line));
        shown.set("column", _positions.columnTo(frame.position->column));
    }
    else
        // An editor shows it greyed.
        shown.set("presentationHint", "subtle");
    auto const place = placeOf(*module);
    if (!place.has_value())
    {
        shown.set("name", std::format("func[{}]", physical.location.function));
        return shown;
    }
    shown.set("name",
              frame.function.empty() ? nameOf(*place, physical.location.function)
                                     : shownName(frame.function, _limits.nameBytes));
    shown.set("moduleId", static_cast<int64_t>(*place) + 1);
    if (auto address =
            referenceTo({ .module = static_cast<uint32_t>(*place) + 1, .offset = physical.location.offset }))
        shown.set("instructionPointerReference", *std::move(address));
    return shown;
}

std::optional<std::size_t> EngineHandlers::placeOf(api::Module const& module) const
{
    // Copies of a module share their code.
    auto const modules = _program->modules();
    auto const found = std::ranges::find_if(
        modules, [&](ModuleEntry const& entry) { return entry.module.code() == module.code(); });
    if (found == modules.end())
        return std::nullopt;
    return static_cast<std::size_t>(found - modules.begin());
}

std::string EngineHandlers::nameOf(std::size_t module, uint32_t function) const
{
    auto const& map = _modules[module].map;
    auto const name = map.has_value() ? map->functionName(function) : std::nullopt;
    return name.has_value() && !name->empty() ? shownName(*name, _limits.nameBytes)
                                              : std::format("func[{}]", function);
}

} // namespace isoline::dap::detail
