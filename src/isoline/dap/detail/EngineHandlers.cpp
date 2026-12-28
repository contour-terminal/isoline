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
#include <isoline/dap/detail/Disassembly.hpp>
#include <isoline/dap/detail/HitFrame.hpp>
#include <isoline/dap/detail/Memories.hpp>
#include <isoline/dap/detail/ModuleView.hpp>
#include <isoline/dap/detail/ShownName.hpp>
#include <isoline/dap/detail/StoppedException.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/symbols/DwarfSymbols.hpp>
#include <isoline/symbols/PausedProgram.hpp>
#include <isoline/symbols/StepDriver.hpp>
#include <isoline/symbols/SymbolSource.hpp>

namespace isoline::dap::detail
{

namespace
{
    /// How a stop of the engine is shown. Without a default, as the next: the compiler names what is new.
    constexpr StopKind kindOf(debug::StopReason reason) noexcept
    {
        switch (reason)
        {
            case debug::StopReason::Breakpoint: return StopKind::Breakpoint; // uncovered(breakpoint-kind)
            case debug::StopReason::Step: return StopKind::Step;
            case debug::StopReason::Pause: return StopKind::Pause;
            case debug::StopReason::Entry: return StopKind::Entry;
            case debug::StopReason::Trap:
            case debug::StopReason::Throw: break;
        }
        return StopKind::Exception;
    }

    /// How a stop at a breakpoint is shown, by what the first that holds was set for.
    constexpr StopKind kindOf(BreakpointKind kind) noexcept
    {
        switch (kind)
        {
            case BreakpointKind::Line: break;
            case BreakpointKind::Function: return StopKind::FunctionBreakpoint;
            case BreakpointKind::Instruction: return StopKind::InstructionBreakpoint;
        }
        return StopKind::Breakpoint;
    }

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

    /// What a person is told of a module's debug information that is read: the version, as its first unit has
    /// it.
    std::string dwarfStatus(debug::CodeMap const& map, dwarf::Sections sections)
    {
        for (auto const& custom: map.customSections())
            if (auto const section = dwarf::sectionOf(custom.name);
                section.has_value() && sections[*section].empty())
                sections[*section] = custom.bytes;
        auto const read = dwarf::DebugInfo::of(sections);
        return read.has_value() && !read->units().empty()
                   ? std::format("DWARF {}", read->units().front().version())
                   : std::string { "DWARF" };
    }

    /// The answer to a request whose arguments ask for what is not there.
    Answer refused(std::string detail)
    {
        return { .body = std::unexpected {
                     RequestError { .code = RequestErrorCode::BadValue, .detail = std::move(detail) } } };
    }

    /// A count or position the client gave, of which a negative one is 0.
    std::size_t countIn(json::Value const& value, std::size_t absent)
    {
        auto const number = value.asInteger();
        return number.has_value() ? static_cast<std::size_t>(std::max(*number, int64_t { 0 })) : absent;
    }
} // namespace

EngineHandlers::EngineHandlers(IDebuggee& program,
                               debug::Debugger& debugger,
                               IGuestAccess& guest,
                               IRequestWatch& watch,
                               Limits const& limits,
                               ClientFeatures const& client,
                               SourceSettings const& settings,
                               std::vector<symbols::FormatterRules> const& embedderRules):
    _program { &program },
    _guest { &guest },
    _debugger { &debugger },
    _limits { limits },
    _positions { client },
    _modules { openedModules(optionsOf(settings, embedderRules)) },
    _files { _modules },
    _breakpoints { debugger, _modules, _files, limits },
    _memories { limits.memoryBytesOfAnswer },
    _driver { symbols::StepLimits { .turns = limits.stepTurns } },
    _watch { &watch },
    _variables { *this, watch, limits, client }
{
    for (auto const& each: _modules)
        if (each.symbols != nullptr)
            _sources.push_back({ .module = each.module, .source = *each.symbols });
    for (auto const& [index, each]: core::views::enumerate(_modules))
        if (each.map.has_value()
            && firstWithCodeOf(_modules, static_cast<std::size_t>(index)) == static_cast<std::size_t>(index))
        {
            _machines.push_back(std::make_unique<symbols::WasmSymbols>(*each.map));
            _machineSources.push_back({ .module = each.module, .source = *_machines.back() });
        }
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
            tell(std::format("{}:{}:{}",
                             shownName(file.path, _limits.nameBytes),
                             rules.error().line,
                             rules.error().column),
                 std::format("{}. No rule of this file is used",
                             shownName(rules.error().message, _limits.nameBytes)));
    }
    return options;
}

std::vector<ModuleView> EngineHandlers::openedModules(symbols::SymbolOptions const& options)
{
    auto views = std::vector<ModuleView> {};
    for (auto const& [index, module]: core::views::enumerate(_program->modules()))
    {
        // One whose code is there already is known by the first: its symbols are read once.
        auto const again = std::ranges::find_if(
            views, [&](ModuleView const& each) { return each.module.code() == module.module.code(); });
        if (again != views.end())
        {
            auto view = ModuleView { .name = module.name,
                                     .symbolStatus = again->symbolStatus,
                                     .module = module.module,
                                     .map = again->map };
            views.push_back(std::move(view));
        }
        else
            views.push_back(opened(module, options));
        _introduction.push_back(
            event("module",
                  json::Object { { "reason", "new" },
                                 { "module", moduleOf(static_cast<std::size_t>(index), views.back()) } }));
    }
    return views;
}

ModuleView EngineHandlers::opened(ModuleEntry const& module, symbols::SymbolOptions const& options)
{
    auto map = debug::CodeMap::of(module.module);
    if (!map.has_value())
    {
        tell(module.name, "made without debug code, so nothing in it stops");
        return { .name = module.name, .symbolStatus = "made without debug code", .module = module.module };
    }
    auto const isExternal =
        std::ranges::any_of(module.externalSections.bytes, [](auto const& bytes) { return !bytes.empty(); });
    auto symbols = isExternal ? symbols::DwarfSymbols::createFrom(*map, module.externalSections, options)
                              : symbols::DwarfSymbols::create(*map, options);
    if (symbols.has_value())
        return { .name = module.name,
                 .symbolStatus = dwarfStatus(*map, module.externalSections),
                 .module = module.module,
                 .map = *std::move(map),
                 .symbols = *std::move(symbols) };
    auto why = shownName(symbols::describe(symbols.error()), _limits.nameBytes);
    // A component's glue has no source by its making, and nobody misses it.
    if (module.role == ModuleRole::Glue)
        why = "component glue";
    if (module.role != ModuleRole::Glue)
        tell(module.name, std::format("{}, so its code is shown without its source", why));
    return {
        .name = module.name, .symbolStatus = std::move(why), .module = module.module, .map = *std::move(map)
    };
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
        { .command = Command::Disassemble, .answer = &EngineHandlers::disassemble },
        { .command = Command::ReadMemory, .answer = &EngineHandlers::readMemory },
        { .command = Command::WriteMemory, .answer = &EngineHandlers::writeMemory },
        { .command = Command::Modules, .answer = &EngineHandlers::modules },
        { .command = Command::LoadedSources, .answer = &EngineHandlers::loadedSources },
        { .command = Command::StackTrace, .answer = &EngineHandlers::stackTrace },
        { .command = Command::Scopes, .answer = &EngineHandlers::scopes },
        { .command = Command::Variables, .answer = &EngineHandlers::variables },
        { .command = Command::SetVariable, .answer = &EngineHandlers::setVariable },
        { .command = Command::Evaluate, .answer = &EngineHandlers::evaluate },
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

int64_t stoppedThreadOf(std::span<ThreadEntry const> threads) noexcept
{
    ISOLINE_PRECONDITION(!threads.empty());
    auto const running = std::ranges::find(threads, ThreadState::Runs, &ThreadEntry::state);
    return running != threads.end() ? running->id : threads.front().id;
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
    auto stop = shownStop(kindOf(reason));
    if (auto exception = describeException(*_guest->pausedGuest(), *_program, _limits.nameBytes);
        exception.has_value())
        stop.text = std::move(exception->description);
    return { .verdict = std::move(stop) };
}

symbols::ISymbolSource& EngineHandlers::machineOf(std::size_t module) const noexcept
{
    auto const& code = _modules[module].module.code();
    auto const found = std::ranges::find_if(
        _machineSources, [&](symbols::ModuleSymbols const& each) { return each.module.code() == code; });
    ISOLINE_PRECONDITION(found != _machineSources.end());
    return found->source;
}

Decision EngineHandlers::decideBreakpoint()
{
    auto const& frame = _guest->pausedGuest()->frames().front();
    auto const module = placeOf(*_guest->pausedGuest()->moduleOf(frame));
    auto hit = BreakpointHit {};
    if (module.has_value())
    {
        auto hitFrame = HitFrame {
            *_guest->pausedGuest(), _modules[*module].module, symbolsOf(*module), machineOf(*module), *_watch
        };
        hit = _breakpoints.hit(
            { .module = static_cast<uint32_t>(*module) + 1, .offset = frame.location.offset }, hitFrame);
    }
    auto events = std::vector<json::Object> {};
    for (auto& note: hit.notes)
    {
        if (note.kind == NoteKind::Log)
            note.text = nameOfWriter() + note.text;
        events.push_back(noteEvent(note));
    }
    // The driver is not asked: a step in progress goes on, and what else is true of the instruction comes
    // next.
    if (hit.ids.empty())
        return { .verdict = debug::Resume { .kind = debug::ResumeKind::Proceed },
                 .events = std::move(events) };
    // A stop that is not a step's is shown whatever the driver has in progress.
    static_cast<void>(look(debug::StopReason::Breakpoint, hit.lines));
    auto stop = shownStop(kindOf(hit.kind));
    stop.hitBreakpoints = std::move(hit.ids);
    if (!hit.description.empty())
        stop.description = std::move(hit.description);
    return { .verdict = std::move(stop), .events = std::move(events) };
}

std::string EngineHandlers::nameOfWriter()
{
    auto const threads = this->threads();
    auto const running = std::ranges::find(threads, ThreadState::Runs, &ThreadEntry::state);
    if (threads.size() < 2 || running == threads.end())
        return {};
    return std::format("{}: ", shownThreadName(*running, _limits.nameBytes));
}

json::Object EngineHandlers::noteEvent(BreakpointNote const& note) const
{
    auto body = json::Object { { "category", "console" }, { "output", note.text + "\n" } };
    if (note.position.line != 0)
    {
        body.set("source", sourceOf(note.position.path));
        body.set("line", _positions.lineTo(note.position.line));
    }
    return event("output", std::move(body));
}

Answer EngineHandlers::replaceBreakpoints(Request const& request, BreakpointKind kind)
{
    auto const read = readBreakpointRequest(kind, request.arguments, _positions);
    if (!read.has_value())
        return { .body = std::unexpected { read.error() } };
    auto states = _breakpoints.replace(read->group, read->asked);
    // Those on lines have the path of the request.
    if (kind != BreakpointKind::Line)
        for (auto& state: states)
            state.position.path = _files.shown(state.position.path);
    auto answer = Answer { .body = breakpointAnswer(states, _positions) };
    for (auto& change: _files.takeChanges())
        answer.events.push_back(noteEvent({ .text = std::move(change) }));
    return answer;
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
    // What is wrong with the file is told of a breakpoint in it, not each time an editor asks where one may
    // go.
    if (first <= last)
        for (auto const& file: _files.choose(*path).files)
            for (auto const module: file.modules)
                if (auto const found = _modules[module].symbols->linesWithCode(
                        file.path, static_cast<uint32_t>(first), static_cast<uint32_t>(last));
                    found.has_value())
                    for (auto const& position: *found)
                        lines.insert(position.line);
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
    return shownStop(kindOf(debug::StopReason::Pause));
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
    // The memory of the code that stops first is known from then on, so that it can be read by its addresses
    // before a variable has named one.
    auto& guest = *_guest->pausedGuest();
    if (!guest.frames().empty())
        if (auto const& frame = guest.frames().front(); guest.memorySize(frame.instance, 0).has_value())
            static_cast<void>(_memories.referenceTo(frame.instance, 0, 0));
    _stoppedThread = stoppedThreadOf(threads());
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

Answer EngineHandlers::disassemble(Request const& request)
{
    auto const& arguments = request.arguments;
    auto const reference = arguments["memoryReference"].asString().value_or("");
    auto const base = codeAddressOf(reference, arguments["offset"].asInteger().value_or(0));
    if (!base.has_value() || base->module > _modules.size())
        return refused(std::format("`{}` is no address of the program's code", reference));
    auto const count = arguments["instructionCount"].asUnsigned();
    if (!count.has_value() || *count > _limits.instructionsOfAnswer)
        return refused(
            std::format("the `instructionCount` is to be from 0 to {}", _limits.instructionsOfAnswer));
    auto const module = std::size_t { base->module } - 1;
    if (!_modules[module].map.has_value())
        return refused("the module was made without debug code, so its instructions are not known");
    auto const skipped = arguments["instructionOffset"].asInteger().value_or(0);
    auto const listed = listingOf(module).list(base->offset, skipped, static_cast<std::size_t>(*count));
    return { .body = json::Object { { "instructions", rowsOf(module, listed) } } };
}

json::Array EngineHandlers::rowsOf(std::size_t module, std::vector<ListedInstruction> const& listed) const
{
    auto rows = json::Array {};
    rows.reserve(listed.size());
    // The lines are asked for all at once: a source may have to walk all it has for an answer.
    auto locations = std::vector<debug::CodeLocation> {};
    for (auto const& each: listed)
        if (each.location.has_value())
            locations.push_back(*each.location);
    auto* const symbols = symbolsOf(module);
    auto positions = symbols != nullptr ? symbols->positionsOf(locations)
                                        : std::vector<std::optional<symbols::SourcePosition>> {};
    // A source may be anybody's, and answer for fewer.
    positions.resize(locations.size());
    auto next = positions.begin();
    // A function and a line are told where they begin, and at the first row.
    auto function = std::optional<uint32_t> {};
    auto last = symbols::SourcePosition {};
    for (auto const& each: listed)
    {
        auto row = json::Object { { "address", std::format("0x{:x}", each.address) } };
        if (!each.location.has_value())
        {
            row.set("instruction", "no code");
            row.set("presentationHint", "invalid");
            rows.emplace_back(std::move(row));
            continue;
        }
        row.set("instruction", shownName(each.text, _limits.instructionBytes));
        if (function != each.location->function)
        {
            function = each.location->function;
            row.set("symbol", nameOf(module, *function));
        }
        auto const position = *next++;
        if (position.has_value() && (position->path != last.path || position->line != last.line))
        {
            last = *position;
            row.set("location", sourceOf(last.path));
            row.set("line", _positions.lineTo(last.line));
        }
        rows.emplace_back(std::move(row));
    }
    return rows;
}

Disassembly const& EngineHandlers::listingOf(std::size_t module)
{
    return _listings
        .try_emplace(
            module, static_cast<uint32_t>(module) + 1, *_modules[module].map, _limits.instructionBytes)
        .first->second;
}

Answer EngineHandlers::readMemory(Request const& request)
{
    return { .body = _memories.read(*_guest->pausedGuest(), request.arguments) };
}

Answer EngineHandlers::writeMemory(Request const& request)
{
    auto result = _memories.write(*_guest->pausedGuest(), request.arguments);
    if (!result.has_value())
        return { .body = std::unexpected { std::move(result).error() } };
    return { .body = std::move(result->body),
             .events =
                 result->changed == Changed::Yes ? _variables.changed() : std::vector<json::Object> {} };
}

json::Object EngineHandlers::moduleOf(std::size_t index, ModuleView const& view)
{
    return { { "id", static_cast<int64_t>(index) + 1 },
             { "name", view.name },
             { "symbolStatus", view.symbolStatus } };
}

Answer EngineHandlers::modules(Request const& request)
{
    auto const start = std::min(countIn(request.arguments["startModule"], 0), _modules.size());
    // No count, and 0, are all modules.
    auto const asked = countIn(request.arguments["moduleCount"], 0);
    auto const count = std::min(_modules.size() - start, asked == 0 ? _modules.size() : asked);
    auto shown = json::Array {};
    for (auto const index: std::views::iota(start, start + count))
        shown.emplace_back(moduleOf(index, _modules[index]));
    return { .body = json::Object { { "modules", std::move(shown) }, { "totalModules", _modules.size() } } };
}

Answer EngineHandlers::loadedSources(Request const& /*request*/)
{
    auto files = std::set<std::string> {};
    for (auto const& each: _sources)
        for (auto& file: each.source.get().files())
            files.insert(std::move(file));
    auto shown = json::Array {};
    for (auto const& file: files | std::views::take(_limits.sourcesOfAnswer))
        shown.emplace_back(sourceOf(file));
    auto events = std::vector<json::Object> {};
    if (files.size() > shown.size())
        events.push_back(
            outputEvent(OutputCategory::Console,
                        std::format("the program has {} source files, of which the first {} are listed\n",
                                    files.size(),
                                    shown.size())));
    return { .body = json::Object { { "sources", std::move(shown) } }, .events = std::move(events) };
}

void EngineHandlers::resumed()
{
    _firstFrame += static_cast<int64_t>(std::exchange(_framesGiven, 0));
    // The values first: they read the guest through the other.
    _variables.resumed();
    _paused.reset();
    _waiting.clear();
    _labels.clear();
}

std::expected<std::size_t, RequestError> EngineHandlers::placeOfFrame(int64_t id) const
{
    if (id >= 1 && id < _firstFrame)
        return std::unexpected { RequestError { .code = RequestErrorCode::StaleReference } };
    if (id < 1 || std::cmp_greater_equal(id - _firstFrame, _framesGiven))
        return std::unexpected { RequestError { .code = RequestErrorCode::BadValue,
                                                .detail = std::format("there is no frame {}", id) } };
    return static_cast<std::size_t>(id - _firstFrame);
}

Answer EngineHandlers::evaluate(Request const& request)
{
    // Without a frame the protocol means what is known everywhere. The newest frame knows that, too.
    auto const id = request.arguments["frameId"].asInteger();
    auto const place = id.has_value() ? placeOfFrame(*id) : std::size_t { 0 };
    if (!place.has_value())
        return { .body = std::unexpected { place.error() } };
    return _variables.evaluate(*place, request);
}

std::optional<EngineHandlers::ShownFrame> EngineHandlers::frameAt(std::size_t place)
{
    if (auto const frames = _driver.shown(); place < frames.size())
        return ShownFrame { .frame = &frames[place] };
    for (auto const& each: _waiting)
        if (place >= each->firstPlace && place - each->firstPlace < each->frames.size())
            return ShownFrame { .thread = each.get(), .frame = &each->frames[place - each->firstPlace] };
    return std::nullopt;
}

std::vector<FrameView> EngineHandlers::views(std::size_t place)
{
    auto const shown = frameAt(place);
    if (!shown.has_value())
        return {};
    if (shown->thread == nullptr && !_paused.has_value())
        _paused.emplace(*_guest->pausedGuest(), _sources, _machineSources);
    auto& paused = shown->thread != nullptr ? shown->thread->views : *_paused;
    auto const physical = shown->frame->physicalFrame;
    auto views = std::vector<FrameView> {};
    if (auto* const source = paused.program.sourceOf(physical); source != nullptr)
        views.push_back({ .level = FrameView::Level::Program,
                          .source = source,
                          .frame = shown->frame,
                          .guest = &paused.program.guest(physical) });
    auto const frame =
        std::ranges::find(paused.machineFrames, physical, &symbols::LogicalFrame::physicalFrame);
    if (auto* const source = paused.machine.sourceOf(physical);
        source != nullptr && frame != paused.machineFrames.end())
        views.push_back({ .level = FrameView::Level::Machine,
                          .source = source,
                          .frame = &*frame,
                          .guest = &paused.machine.guest(physical) });
    return views;
}

std::optional<std::string> EngineHandlers::memoryReference(std::size_t place, uint64_t address)
{
    // The memory that symbols::PausedGuestStack reads.
    constexpr auto Memory = uint32_t { 0 };
    auto const shown = frameAt(place);
    Require(shown.has_value());
    auto const stack =
        shown->thread != nullptr ? shown->thread->stack.frames() : _guest->pausedGuest()->frames();
    return _memories.referenceTo(stack[shown->frame->physicalFrame].instance, Memory, address);
}

std::optional<std::string> EngineHandlers::whyReadOnly(std::size_t place)
{
    auto const shown = frameAt(place);
    if (!shown.has_value() || shown->thread == nullptr)
        return std::nullopt;
    return std::format("the variables of a thread that waits can only be read; the thread that stopped is {}",
                       _stoppedThread);
}

Answer EngineHandlers::scopes(Request const& request)
{
    auto const place = placeOfFrame(*request.arguments["frameId"].asInteger());
    if (!place.has_value())
        return { .body = std::unexpected { place.error() } };
    return _variables.scopes(*place);
}

Answer EngineHandlers::stackTrace(Request const& request)
{
    auto const thread = request.arguments["threadId"].asInteger().value_or(0);
    auto* const guest = _guest->pausedGuest();
    if (guest == nullptr || thread != _stoppedThread)
        return waitingTrace(request, thread);
    // Those of the threads that wait come behind them.
    _framesGiven = std::max(_framesGiven, _driver.shown().size());
    return traceOf(request, nullptr);
}

EngineHandlers::WaitingThread* EngineHandlers::waitingThread(int64_t thread)
{
    auto const known =
        std::ranges::find_if(_waiting, [thread](auto const& each) { return each->entry.id == thread; });
    if (known != _waiting.end())
        return known->get();
    auto const threads = this->threads();
    auto const entry = std::ranges::find(threads, thread, &ThreadEntry::id);
    if (entry == threads.end() || !entry->stack.has_value())
        return nullptr;
    auto* const guest = _guest->pausedGuest();
    auto stacks = guest != nullptr ? guest->suspended() : _debugger->suspended();
    auto const stack = std::ranges::find(stacks, *entry->stack, &debug::SuspendedStack::id);
    // One that has not run any code yet has a stack without frames.
    if (stack == stacks.end())
        return nullptr;
    auto const place = nextPlace();
    auto& made = *_waiting.emplace_back(
        std::make_unique<WaitingThread>(guest, *entry, std::move(*stack), place, _sources, _machineSources));
    _framesGiven = made.firstPlace + made.frames.size();
    return &made;
}

std::size_t EngineHandlers::nextPlace()
{
    return _guest->pausedGuest() != nullptr ? std::max(_framesGiven, _driver.shown().size()) : _framesGiven;
}

int64_t EngineHandlers::labelOf(int64_t thread)
{
    auto const [label, isNew] = _labels.try_emplace(thread, nextPlace());
    if (isNew)
        _framesGiven = label->second + 1;
    return _firstFrame + static_cast<int64_t>(label->second);
}

Answer EngineHandlers::waitingTrace(Request const& request, int64_t thread)
{
    auto const threads = this->threads();
    auto const entry = std::ranges::find(threads, thread, &ThreadEntry::id);
    if (entry == threads.end())
        return refused(std::format("there is no thread {}", thread));
    if (auto const* const waiting = waitingThread(thread); waiting != nullptr)
        return traceOf(request, waiting);
    // It has no frame to show, and says why.
    auto frames = json::Array {};
    if (countIn(request.arguments["startFrame"], 0) == 0)
        frames.emplace_back(json::Object { { "id", labelOf(thread) },
                                           { "name", waitOf(*entry) },
                                           { "line", 0 },
                                           { "column", 0 },
                                           { "presentationHint", "label" } });
    return { .body = json::Object { { "stackFrames", std::move(frames) }, { "totalFrames", 1 } } };
}

std::string EngineHandlers::waitOf(ThreadEntry const& thread)
{
    return std::format("[waits for {}]",
                       thread.waitsFor.empty() ? std::string_view { "the host" } : thread.waitsFor);
}

Answer EngineHandlers::traceOf(Request const& request, WaitingThread const* waiting) const
{
    auto* const guest = _guest->pausedGuest();
    auto const frames = waiting != nullptr ? std::span { waiting->frames } : _driver.shown();
    auto const stack = waiting != nullptr ? waiting->stack.frames() : guest->frames();
    auto const first = _firstFrame + static_cast<int64_t>(waiting != nullptr ? waiting->firstPlace : 0);
    auto const start = std::min(countIn(request.arguments["startFrame"], 0), frames.size());
    // No count, and 0, are all frames.
    auto const asked = countIn(request.arguments["levels"], 0);
    auto const count =
        std::min({ frames.size() - start, asked == 0 ? frames.size() : asked, _limits.framesOfAnswer });
    auto shown = json::Array {};
    shown.reserve(count);
    for (auto const index: std::views::iota(start, start + count))
    {
        auto const& physical = stack[frames[index].physicalFrame];
        auto const* const module =
            waiting != nullptr ? waiting->stack.moduleOf(physical) : guest->moduleOf(physical);
        auto each = frameOf(first + static_cast<int64_t>(index), physical, module, frames[index]);
        // The function it waits in, of which no more is known than what for.
        if (waiting != nullptr && index == 0 && module == nullptr)
            each.set("name", waitOf(waiting->entry));
        shown.emplace_back(std::move(each));
    }
    return { .body = json::Object { { "stackFrames", std::move(shown) }, { "totalFrames", frames.size() } } };
}

json::Object EngineHandlers::frameOf(int64_t id,
                                     debug::FrameInfo const& physical,
                                     api::Module const* module,
                                     symbols::LogicalFrame const& frame) const
{
    auto shown = json::Object { { "id", id }, { "name", "[host]" }, { "line", 0 }, { "column", 0 } };
    if (module == nullptr)
    {
        shown.set("presentationHint", "label");
        return shown;
    }
    if (frame.position.has_value())
    {
        shown.set("source", sourceOf(frame.position->path));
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
