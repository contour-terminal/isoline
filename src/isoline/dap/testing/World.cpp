// SPDX-License-Identifier: Apache-2.0
#include <isoline/dap/testing/World.hpp>

#include <core/Assert.hpp>
#include <core/Overloaded.hpp>

#include <array>
#include <cstddef>
#include <format>
#include <utility>
#include <variant>

namespace isoline::dap::testing
{

using namespace detail;

namespace
{
    /// What a summary calls each error, by RequestErrorCode.
    constexpr auto ErrorNames = std::to_array<std::string_view>({ "badMessage",
                                                                  "unsupported",
                                                                  "wrongPhase",
                                                                  "missingArgument",
                                                                  "wrongArgument",
                                                                  "wrongArgument",
                                                                  "notStopped",
                                                                  "notStopped",
                                                                  "ending",
                                                                  "busy",
                                                                  "cancelled",
                                                                  "launchFailed",
                                                                  "staleReference",
                                                                  "expressionFailed" });
    static_assert(ErrorNames.size() == RequestErrorTable.size());

    std::string summaryOf(json::Value const& message)
    {
        auto const text = [](json::Value const& value) {
            return value.asString().value_or("?");
        };
        if (message["type"].asString() == "event")
            return message["event"].asString() == "stopped"
                       ? std::format("event:stopped:{}", text(message["body"]["reason"]))
                       : std::format("event:{}", text(message["event"]));
        if (message["success"].isTrue())
            return std::format("response:{}", text(message["command"]));
        auto const id = message["body"]["error"]["id"].asInteger().value_or(0);
        return std::format(
            "error:{}:{}", text(message["command"]), ErrorNames.at(static_cast<std::size_t>(id - 1)));
    }
} // namespace

json::Value fittingArguments(std::string_view command)
{
    auto const* const row = findCommand(command);
    if (row == nullptr)
        return {};
    auto arguments = json::Object {};
    for (auto const& member: row->members)
    {
        if (member.presence == Presence::Optional)
            continue;
        auto const value = [&]() -> json::Value {
            switch (member.kind)
            {
                case MemberKind::Boolean: return true;
                case MemberKind::Integer: return 1;
                case MemberKind::String: return "x";
                case MemberKind::Array: return json::Array {};
                case MemberKind::Object: return json::Object {};
            }
            return {};
        }();
        arguments.set(std::string { member.name }, value);
    }
    return arguments;
}

World::World(ScriptedHandlers& handlers, Limits const& limits):
    _events { limits }, _logic { handlers, limits }
{
}

int64_t World::request(std::string_view command, std::optional<json::Value> arguments)
{
    auto const seq = ++_requests;
    auto const taken = _events.put(Request {
        .seq = seq,
        .command = std::string { command },
        .arguments = arguments.has_value() ? *std::move(arguments) : fittingArguments(command),
    });
    if (taken == Taken::TooMany)
        hangUp(StreamError::Failed);
    else
        _mailbox += command.empty() ? '?' : command.front();
    return seq;
}

void World::hangUp(StreamError error)
{
    if (!_isStreamOpen)
        return;
    _isStreamOpen = false;
    _events.streamEnded(error);
    _flags += 'x';
}

std::optional<Event> World::takeEvent()
{
    auto event = _events.next(_now);
    if (!event.has_value())
        return event;
    if (_events.takeOwedCall())
        _hasRoom = true;
    auto const flag = std::visit(core::Overloaded { [](StreamEnded const&) { return 'x'; },
                                                    [](GuestEnded const&) { return 'e'; },
                                                    [](ProgramLoaded const&) { return 'l'; },
                                                    [](GuestParked const&) { return 'p'; },
                                                    [](auto const&) { return '-'; } },
                                 *event);
    std::erase(_flags, flag);
    if (auto const* const came = std::get_if<RequestCame>(&*event); came != nullptr)
    {
        _mailbox.erase(0, 1);
        _isEndAsked = _isEndAsked || came->request.command == "disconnect";
    }
    _isEndAsked = _isEndAsked || flag == 'x';
    return event;
}

void World::serve(Event event)
{
    for (auto const& action: _logic.handle(std::move(event)))
        perform(action);
}

bool World::serveOne()
{
    if (_logic.ended().has_value())
        return false;
    auto event = takeEvent();
    if (!event.has_value())
        return false;
    serve(*std::move(event));
    return true;
}

void World::serveAll()
{
    while (serveOne())
        ;
}

void World::perform(Action const& action)
{
    std::visit(core::Overloaded {
                   [&](Send const& send) { _sent.emplace_back(send.message); },
                   [&](StartGuest const&) {
                       _gate.start();
                       _guest = GuestAt::Code;
                   },
                   [&](AskForPark const&) {
                       if (_gate.askForPark() == ParkAsked::Asked)
                           _debugger.isRequested = true;
                   },
                   [&](ReleaseGuest const& release) {
                       _releasedBy = release.how.kind;
                       _gate.release(release.how);
                   },
                   [&](EndGuest const&) {
                       if (_gate.beginEnding() == Ran::Never)
                       {
                           _guest = GuestAt::Done;
                           _events.guestEnded(std::nullopt);
                           _flags += 'e';
                       }
                       _debugger.isRequested = true;
                       _isInterrupted = true;
                   },
                   [&](SetTimer const& timer) { _events.setTimer(_now + timer.wait); },
                   [&](CloseStream const&) { hangUp(); },
                   [](UseUpEntry const&) {},
                   [&](auto const& other) { others.emplace_back(other); },
               },
               action);
}

void World::load(std::expected<LoadedProgram, std::string> result)
{
    _events.programLoaded(std::move(result));
    _flags += 'l';
}

void World::arrive(std::optional<debug::StopReason> reason)
{
    _back = std::exchange(_guest, GuestAt::Parked);
    _events.parked(reason);
    _parkedFor = reason;
    _flags += 'p';
}

void World::stopForPause()
{
    Require(_guest == GuestAt::Code && _debugger.isRequested);
    _debugger = {};
    if (_gate.stopped(debug::StopReason::Pause).has_value())
        end();
    else
        arrive(debug::StopReason::Pause);
}

void World::stop(debug::StopReason reason)
{
    Require(_guest == GuestAt::Code);
    _debugger = { .isRequested = false, .isAnswered = _debugger.isRequested };
    if (_gate.stopped(reason).has_value())
        end();
    else
        arrive(reason);
}

void World::wait(GuestAt where)
{
    Require(_guest == GuestAt::Code);
    _guest = where;
}

void World::wakeUp()
{
    Require(_guest == GuestAt::HostWait || _guest == GuestAt::AtomicWait
            || (_guest == GuestAt::RoomWait && _hasRoom));
    _guest = GuestAt::Code;
}

void World::print(std::string_view text)
{
    Require(_guest == GuestAt::Code);
    _hasRoom = false;
    if (_events.write(OutputCategory::Stdout, text) == Room::Full)
        _guest = GuestAt::RoomWait;
}

void World::turn()
{
    Require(_guest == GuestAt::HostWait || _guest == GuestAt::RoomWait);
    auto const turn = _gate.betweenTurns();
    if (!turn.has_value())
        arrive(std::nullopt);
    else if (*turn == Turn::End)
        end();
}

bool World::leave()
{
    Require(_guest == GuestAt::Parked);
    auto const how = _gate.leave();
    if (!how.has_value())
        return false;
    _guest = _back;
    _releasedBy.reset();
    if (_debugger.isAnswered && how->kind == debug::ResumeKind::Proceed)
        _debugger.isRequested = true;
    _debugger.isAnswered = false;
    if (_gate.isEnding())
        end();
    return true;
}

void World::end(GuestEnd how)
{
    _gate.ended();
    _guest = GuestAt::Done;
    _events.guestEnded(std::move(how));
    _flags += 'e';
}

void World::configure(json::Value launchArguments)
{
    static_cast<void>(request("initialize"));
    serveAll();
    static_cast<void>(request("launch", std::move(launchArguments)));
    serveAll();
    load();
    serveAll();
}

void World::run()
{
    configure();
    static_cast<void>(request("configurationDone"));
    serveAll();
    static_cast<void>(takeSent());
}

std::vector<std::string> World::takeSummary()
{
    auto summary = std::vector<std::string> {};
    for (auto const& message: std::exchange(_sent, {}))
        summary.push_back(summaryOf(message));
    return summary;
}

std::string World::key() const
{
    auto waiting = std::string {};
    for (auto const& request: _logic.waiting())
        waiting += request.command.front();
    auto const bits = [](auto... each) {
        auto text = std::string {};
        ((text += each ? '1' : '0'), ...);
        return text;
    };
    return std::format("{} {} {} {} {} {} {} {} {} {} {}",
                       _mailbox,
                       _flags,
                       // What the park that is yet to be looked at was for.
                       _flags.contains('p') && _parkedFor.has_value() ? static_cast<int>(*_parkedFor) : -1,
                       waiting,
                       std::to_underlying(_guest),
                       std::to_underlying(_back),
                       std::to_underlying(_gate.state()),
                       std::to_underlying(_logic.phase()),
                       _events.outputWaiting(),
                       _releasedBy.has_value() ? static_cast<int>(*_releasedBy) : -1,
                       bits(_gate.isParkWanted(),
                            _gate.isEnding(),
                            _logic.isStopShown(),
                            _logic.isWaitShown(),
                            _logic.isPauseWanted(),
                            _logic.isEnding(),
                            _logic.ended().has_value(),
                            _debugger.isRequested,
                            _debugger.isAnswered,
                            _isInterrupted,
                            _isStreamOpen,
                            _hasRoom,
                            _isEndAsked));
}

} // namespace isoline::dap::testing
