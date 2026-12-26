// SPDX-License-Identifier: Apache-2.0
#include <isoline/dap/detail/SessionLogic.hpp>

#include <algorithm>
#include <array>
#include <expected>
#include <format>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/dap/detail/ShownName.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::dap::detail
{

namespace
{
    /// The name a thread is shown by, which says of one that cannot go on by itself what it waits for.
    std::string shownName(ThreadEntry const& thread)
    {
        switch (thread.state)
        {
            case ThreadState::Runs:
            case ThreadState::Ready: break;
            case ThreadState::Waits:
                return std::format("{} (waits for {})",
                                   thread.name,
                                   thread.waitsFor.empty() ? std::string_view { "the host" }
                                                           : thread.waitsFor);
            case ThreadState::Suspended:
                return thread.waitsFor.empty()
                           ? std::format("{} (suspended)", thread.name)
                           : std::format("{} (waits for {})", thread.name, thread.waitsFor);
        }
        return thread.name;
    }

    json::Object stoppedEvent(ShownStop const& stop)
    {
        auto body = json::Object { { "reason", StopKindTable[static_cast<std::size_t>(stop.kind)].reason },
                                   { "threadId", stop.threadId },
                                   { "allThreadsStopped", true } };
        if (!stop.hitBreakpoints.empty())
            body.set("hitBreakpointIds", json::Array(stop.hitBreakpoints.begin(), stop.hitBreakpoints.end()));
        if (!stop.description.empty())
            body.set("description", stop.description);
        if (!stop.text.empty())
            body.set("text", stop.text);
        return event("stopped", std::move(body));
    }

    /// Why a request of @p row is refused in the phase @p now: when it is taken instead.
    std::string phaseRefusal(CommandRow const& row, Phase now)
    {
        auto taken = std::string {};
        for (auto const& each: PhaseTable)
            if (row.phases.contains(each.phase))
                taken += std::format("{}{}", taken.empty() ? "" : " or ", each.words);
        return std::format(
            "`{}` is taken {}, not {}", row.name, taken, PhaseTable[static_cast<std::size_t>(now)].words);
    }

    /// Whether the session warns of the launch key @p name, which nobody read.
    bool isUnknownKey(std::string_view name, LoadedProgram const& program)
    {
        return !name.starts_with(EditorKeyPrefix) && !std::ranges::contains(KnownLaunchKeys, name)
               && !std::ranges::contains(program.usedKeys, name);
    }
} // namespace

SessionLogic::SessionLogic(IProgramOpener& opener, Limits const& limits):
    _opener { &opener },
    _mostWaiting { limits.waitingForPark },
    _pauseNotice { limits.pauseNotice },
    // Before the first park nobody has looked.
    _threads { ThreadEntry { .id = 1, .name = "main" } }
{
}

std::vector<Action> SessionLogic::handle(Event event)
{
    std::visit([&](auto& each) { take(each); }, event);
    return std::exchange(_actions, {});
}

// ---------------------------------------------------------------------------------------------------------------
// Events.

void SessionLogic::take(StreamEnded const& event)
{
    if (!_endAsked.has_value())
    {
        _endAsked = event.error == StreamError::Closed ? SessionEnd::StreamClosed : SessionEnd::StreamFailed;
        _reason = event.reason;
    }
    // A client that has said nothing right yet would not know what an event is.
    if (!event.reason.empty() && _phase != Phase::BeforeInitialize)
        note(std::format("the session ends: {}", event.reason));
    beginEnding();
    endSession();
}

void SessionLogic::take(GuestEnded& event)
{
    auto const wasLaunched = _phase >= Phase::Loading;
    // Without handlers no program was loaded, or it was given up while it was.
    _phase = _handlers != nullptr ? Phase::Ended : Phase::NoProgram;
    _shown = Shown::Nothing;
    if (_launch.has_value())
        fail(*std::exchange(_launch, std::nullopt), { .code = RequestErrorCode::Ending });
    _pause = PauseAsked::No;
    // Without a guest the debugger is free.
    serveWaiting();
    send(event.output);
    if (event.how.has_value())
    {
        // Of an end that was asked for, how it came about says nothing.
        if (!event.how->error.empty() && !isEnding())
            send(outputEvent(OutputCategory::Stderr, event.how->error + "\n"));
        send(detail::event("exited", json::Object { { "exitCode", event.how->exitCode } }));
    }
    if (wasLaunched)
        send(detail::event("terminated"));
    endSession();
}

void SessionLogic::take(ProgramLoaded& event)
{
    // The session gave the program up while it was loaded, and answered the launch.
    if (_phase != Phase::Loading || isEnding())
        return;
    if (!event.result.has_value())
    {
        fail(*std::exchange(_launch, std::nullopt),
             { .code = RequestErrorCode::LaunchFailed, .detail = std::move(event.result).error() });
        beginEnding();
        return;
    }
    _program = event.result->name;
    auto settings = std::move(event.result->source);
    if (_launch->arguments["builtInFormatters"].asBoolean() == json::Truth::False)
        settings.builtInRules = symbols::BuiltInRules::Ignored;
    auto opened = _opener->open(_client, settings);
    _handlers = &opened.handlers.get();
    for (auto& message: opened.events)
        send(std::move(message));
    if (auto const* const keys = _launch->arguments.asObject(); keys != nullptr)
        for (auto const& key: *keys)
            if (isUnknownKey(key.name, *event.result))
                note(std::format("the launch has a key nobody knows: `{}`", key.name));
    _phase = Phase::Configuring;
    send(detail::event("initialized"));
}

void SessionLogic::take(GuestParked& event)
{
    send(event.output);
    // The guest was released to its end, whatever it stopped for.
    if (isEnding())
        return;
    _threads = handlers().threads();
    serveWaiting();
    if (event.reason.has_value())
        decideStop(*event.reason);
    else
        decideTurn();
}

void SessionLogic::take(TimerCame const& /*event*/)
{
    if (isPauseWanted() && !isEnding())
        note("the program has not stopped yet: it may be waiting in the host or for another thread, where "
             "nothing "
             "stops it; it stops as soon as it goes on, and can be terminated meanwhile");
}

void SessionLogic::take(RequestCame& event)
{
    auto& request = event.request;
    if (event.cancellation == Cancellation::Cancelled)
    {
        fail(request, { .code = RequestErrorCode::Cancelled });
        return;
    }
    auto const outcome = admit(request).and_then(
        [&](CommandRow const* row) { return serveOrKeep(row->command, row->need, request); });
    if (!outcome.has_value())
        fail(request, outcome.error());
}

void SessionLogic::take(BadMessage const& event)
{
    if (event.seq.has_value())
        send(failure(
            *event.seq, event.command, { .code = RequestErrorCode::BadMessage, .detail = event.why }));
    else
        note(std::format("a message of the client was dropped: {}", event.why));
}

void SessionLogic::take(OutputPart const& event)
{
    send(outputEvent(event.category, event.text));
}

// ---------------------------------------------------------------------------------------------------------------
// Requests.

IRequestHandlers& SessionLogic::handlers() const noexcept
{
    ISOLINE_PRECONDITION(_handlers != nullptr);
    return *_handlers;
}

std::expected<CommandRow const*, RequestError> SessionLogic::admit(Request const& request) const
{
    auto const* const row = findCommand(request.command);
    auto const refuse = [](RequestErrorCode code, std::string_view detail = {}) {
        return std::unexpected { RequestError { .code = code, .detail = std::string { detail } } };
    };
    if (row == nullptr)
        return refuse(RequestErrorCode::Unsupported, request.command);
    if (!row->phases.contains(_phase))
        return refuse(RequestErrorCode::WrongPhase, phaseRefusal(*row, _phase));
    if (auto const checked = checkArguments(request, *row); !checked.has_value())
        return std::unexpected { checked.error() };
    if (row->need == GuestNeed::None)
        return row;
    // The guest may still run, and nothing parks it any more: neither it nor the debugger is to be touched.
    if (isEnding() && !isOver())
        return refuse(RequestErrorCode::Ending);
    if (row->need == GuestNeed::Stopped)
    {
        if (!isStopShown())
            return refuse(RequestErrorCode::NotStopped);
        if (_shown == Shown::Wait && row->whileWaiting == WhileWaiting::Refused)
            return refuse(RequestErrorCode::WaitsForHost);
    }
    return row;
}

std::span<SessionLogic::OwnRequest const> SessionLogic::ownRequests() noexcept
{
    static constexpr auto Rows = std::to_array<OwnRequest>({
        { .command = Command::Initialize, .take = &SessionLogic::initialize },
        { .command = Command::Launch, .take = &SessionLogic::launch },
        { .command = Command::ConfigurationDone, .take = &SessionLogic::configurationDone },
        { .command = Command::SetExceptionBreakpoints, .take = &SessionLogic::setExceptionBreakpoints },
        { .command = Command::Threads, .take = &SessionLogic::threads },
        { .command = Command::StackTrace, .take = &SessionLogic::stackTrace },
        { .command = Command::Continue, .take = &SessionLogic::resume },
        { .command = Command::Pause, .take = &SessionLogic::pause },
        { .command = Command::Terminate, .take = &SessionLogic::terminate },
        { .command = Command::Disconnect, .take = &SessionLogic::disconnect },
        { .command = Command::Cancel, .take = &SessionLogic::cancel },
    });
    return Rows;
}

SessionLogic::Outcome SessionLogic::serveOrKeep(Command command, GuestNeed need, Request& request)
{
    if (need != GuestNeed::Parked || _phase != Phase::Running || isStopShown())
        return serveByRow(command, request);
    if (_waiting.size() >= _mostWaiting)
        return std::unexpected { RequestError { .code = RequestErrorCode::Busy } };
    _waiting.push_back(std::move(request));
    _actions.emplace_back(AskForPark {});
    return {};
}

void SessionLogic::serve(Command command, Request const& request)
{
    if (auto const outcome = serveByRow(command, request); !outcome.has_value())
        fail(request, outcome.error());
}

SessionLogic::Outcome SessionLogic::serveByRow(Command command, Request const& request)
{
    auto const rows = ownRequests();
    auto const own = std::ranges::find(rows, command, &OwnRequest::command);
    return own != rows.end() ? (this->*own->take)(request) : serveByHandlers(command, request);
}

SessionLogic::Outcome SessionLogic::serveByHandlers(Command command, Request const& request)
{
    auto answer = handlers().answer(command, request);
    auto error = answer.body.has_value() ? std::nullopt : std::optional { std::move(answer.body).error() };
    if (!error.has_value())
        send(success(request, *std::move(answer.body)));
    for (auto& event: answer.events)
        send(std::move(event));
    if (error.has_value())
        return std::unexpected { *std::move(error) };
    if (!answer.next.has_value())
        return {};
    if (auto const* const stop = std::get_if<ShownStop>(&*answer.next); stop != nullptr)
    {
        // The guest stays where it is, but what the client knows of it is of the stop before.
        handlers().resumed();
        show(Shown::Stop, *stop);
        return {};
    }
    goOn(std::get<debug::Resume>(*std::move(answer.next)));
    return {};
}

SessionLogic::Outcome SessionLogic::initialize(Request const& request)
{
    if (request.arguments["pathFormat"].asString().value_or("path") != "path")
        return std::unexpected { RequestError { .code = RequestErrorCode::BadValue,
                                                .detail = "paths are taken as `path` alone" } };
    for (auto const& row: ClientFeatureTable)
    {
        auto const said = request.arguments[row.name].asBoolean();
        auto& feature = _client[static_cast<std::size_t>(row.feature)];
        feature = row.unsaid;
        if (said != json::Truth::NoBoolean)
            feature = said == json::Truth::True ? Support::Yes : Support::No;
    }
    _phase = Phase::BeforeLaunch;
    send(success(request, capabilities()));
    return {};
}

SessionLogic::Outcome SessionLogic::launch(Request const& request)
{
    // Answered once the client has configured everything.
    _launch = request;
    _phase = Phase::Loading;
    _actions.emplace_back(LoadProgram {
        .arguments = request.arguments,
        .entry = request.arguments["stopOnEntry"].isTrue() ? Stops::Yes : Stops::No,
        .debugging = request.arguments["noDebug"].isTrue() ? Debugging::Off : Debugging::On,
    });
    return {};
}

SessionLogic::Outcome SessionLogic::configurationDone(Request const& request)
{
    // `terminate` ended the program before it ran.
    if (isEnding())
        return std::unexpected { RequestError { .code = RequestErrorCode::Ending } };
    send(success(request, {}));
    send(success(*std::exchange(_launch, std::nullopt), {}));
    send(event("process", json::Object { { "name", _program }, { "startMethod", "launch" } }));
    _phase = Phase::Running;
    _actions.emplace_back(StartGuest {});
    return {};
}

SessionLogic::Outcome SessionLogic::setExceptionBreakpoints(Request const& request)
{
    auto stops = std::array<Stops, ExceptionFilterTable.size()> {};
    for (auto const& name: *request.arguments["filters"].asArray())
    {
        auto const row = std::ranges::find(ExceptionFilterTable, name.asString(), [](auto const& each) {
            return std::optional { each.name };
        });
        if (row == ExceptionFilterTable.end())
            return std::unexpected { RequestError {
                .code = RequestErrorCode::BadValue,
                .detail = std::format("there is no exception filter `{}`", name.asString().value_or("?")) } };
        stops[static_cast<std::size_t>(row->filter)] = Stops::Yes;
    }
    for (auto const& row: ExceptionFilterTable)
        _actions.emplace_back(
            SetFilter { .filter = row.filter, .stops = stops[static_cast<std::size_t>(row.filter)] });
    send(success(request, {}));
    return {};
}

SessionLogic::Outcome SessionLogic::threads(Request const& request)
{
    auto list = json::Array {};
    for (auto const& thread: _threads)
        list.emplace_back(json::Object { { "id", thread.id }, { "name", shownName(thread) } });
    send(success(request, json::Object { { "threads", std::move(list) } }));
    return {};
}

SessionLogic::Outcome SessionLogic::stackTrace(Request const& request)
{
    auto const thread = request.arguments["threadId"].asInteger().value_or(0);
    if (!std::ranges::contains(_threads, thread, &ThreadEntry::id))
        return std::unexpected { RequestError { .code = RequestErrorCode::BadValue,
                                                .detail = std::format("there is no thread {}", thread) } };
    if (_shown == Shown::Stop)
        return serveByHandlers(Command::StackTrace, request);
    // The guest waits for the host, and has no frame that could be read.
    auto frames = json::Array {};
    if (request.arguments["startFrame"].asInteger().value_or(0) == 0)
        frames.emplace_back(json::Object { { "id", 0 },
                                           { "name", "[waits for the host]" },
                                           { "line", 0 },
                                           { "column", 0 },
                                           { "presentationHint", "label" } });
    send(success(request, json::Object { { "stackFrames", std::move(frames) }, { "totalFrames", 1 } }));
    return {};
}

SessionLogic::Outcome SessionLogic::resume(Request const& request)
{
    send(success(request, json::Object { { "allThreadsContinued", true } }));
    handlers().continued();
    goOn({ .kind = debug::ResumeKind::Continue });
    return {};
}

SessionLogic::Outcome SessionLogic::pause(Request const& request)
{
    if (isEnding())
        return std::unexpected { RequestError { .code = RequestErrorCode::Ending } };
    // An acknowledgement: the stop is told when there is one, and if the program ends first, there is none.
    send(success(request, {}));
    if (isStopShown())
        return {};
    if (!isPauseWanted())
        _actions.emplace_back(SetTimer { _pauseNotice });
    _pause = PauseAsked::ByPerson;
    _actions.emplace_back(AskForPark {});
    return {};
}

SessionLogic::Outcome SessionLogic::terminate(Request const& request)
{
    send(success(request, {}));
    beginEnding();
    return {};
}

SessionLogic::Outcome SessionLogic::disconnect(Request const& request)
{
    send(success(request, {}));
    if (!_endAsked.has_value())
        _endAsked = SessionEnd::Disconnected;
    beginEnding();
    endSession();
    return {};
}

SessionLogic::Outcome SessionLogic::cancel(Request const& request)
{
    // One that is not taken yet was marked by the reader.
    if (auto const seq = request.arguments["requestId"].asInteger(); seq.has_value())
        if (auto const found = std::ranges::find(_waiting, *seq, &Request::seq); found != _waiting.end())
        {
            fail(*found, { .code = RequestErrorCode::Cancelled });
            _waiting.erase(found);
        }
    send(success(request, {}));
    return {};
}

// ---------------------------------------------------------------------------------------------------------------
// The guest.

void SessionLogic::serveWaiting()
{
    for (auto const& request: std::exchange(_waiting, {}))
    {
        // Only requests of known commands are kept aside.
        auto const* const known = findCommand(request.command);
        Require(known != nullptr);
        serve(known->command, request);
    }
}

void SessionLogic::decideStop(debug::StopReason reason)
{
    // A stop for a pause is shown if somebody waits for one. Else the request behind it is stale: it stood
    // for a breakpoint change, or for a pause that was shown between two turns.
    auto how = debug::Resume { .kind = debug::ResumeKind::Proceed };
    // The end of a step is the pause itself where one is waited for.
    auto const isPause =
        reason == debug::StopReason::Pause || (reason == debug::StopReason::Step && isPauseWanted());
    if (!isPause)
    {
        auto [verdict, events] = handlers().decide(reason);
        for (auto& each: events)
            send(std::move(each));
        if (auto const* const stop = std::get_if<ShownStop>(&verdict); stop != nullptr)
        {
            show(Shown::Stop, *stop);
            return;
        }
        how = std::get<debug::Resume>(std::move(verdict));
    }
    if (isPauseWanted())
        show(Shown::Stop, handlers().shownPause());
    else
        _actions.emplace_back(ReleaseGuest { std::move(how) });
}

void SessionLogic::decideTurn()
{
    // One that is suspended runs no more than one that waits: only the host ends what all of them are in.
    auto const waits = [](ThreadEntry const& thread) {
        return thread.state == ThreadState::Waits || thread.state == ThreadState::Suspended;
    };
    if (isPauseWanted() && std::ranges::all_of(_threads, waits))
    {
        // None of them stopped: the one a person looked at last, where it is there still.
        auto const last = std::ranges::contains(_threads, _threadShown, &ThreadEntry::id);
        show(Shown::Wait,
             { .kind = StopKind::Pause,
               .threadId = last ? _threadShown : _threads.front().id,
               .description = "Paused while the program waits for the host" });
        return;
    }
    _actions.emplace_back(ReleaseGuest {});
    // A thread is ready: the pause stops it at its next instruction, with a stack. The park is asked for
    // anew, since it may come to wait before it runs one.
    if (isPauseWanted())
        _actions.emplace_back(AskForPark {});
}

void SessionLogic::show(Shown what, ShownStop const& stop)
{
    _shown = what;
    _threadShown = stop.threadId;
    _pause = PauseAsked::No;
    if (what == Shown::Stop)
        _actions.emplace_back(UseUpEntry {});
    send(stoppedEvent(stop));
}

void SessionLogic::goOn(debug::Resume how)
{
    _shown = Shown::Nothing;
    handlers().resumed();
    _actions.emplace_back(ReleaseGuest { std::move(how) });
}

void SessionLogic::beginEnding()
{
    if (isEnding() || isOver())
        return;
    if (isStopShown())
        handlers().resumed();
    _ending = Ending::Yes;
    _pause = PauseAsked::No;
    _shown = Shown::Nothing;
    _actions.emplace_back(EndGuest {});
}

void SessionLogic::endSession()
{
    if (!_endAsked.has_value() || _ended.has_value() || !isOver())
        return;
    _ended = _endAsked;
    _actions.emplace_back(CloseStream {});
}

// ---------------------------------------------------------------------------------------------------------------
// Messages.

void SessionLogic::send(std::vector<OutputPart> const& output)
{
    for (auto const& part: output)
        take(part);
}

void SessionLogic::fail(Request const& request, RequestError const& error)
{
    send(failure(request.seq, request.command, error));
}

void SessionLogic::note(std::string_view text)
{
    send(outputEvent(OutputCategory::Console, std::format("{}\n", text)));
}

} // namespace isoline::dap::detail
