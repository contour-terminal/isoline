// SPDX-License-Identifier: Apache-2.0
#include <isoline/dap/detail/Events.hpp>

#include <algorithm>
#include <iterator>
#include <ranges>
#include <utility>

namespace isoline::dap::detail
{

namespace
{
    bool is(std::expected<Request, BadMessage> const& message, Command command)
    {
        return message.has_value() && message->command == rowOf(command).name;
    }
} // namespace

EventQueue::EventQueue(Limits const& limits):
    _mostMessages { std::max(limits.requestsWaiting, std::size_t { 1 }) }, _output { limits }
{
}

Taken EventQueue::put(std::expected<Request, BadMessage> message)
{
    auto const most = _mostMessages + (is(message, Command::Disconnect) ? 1 : 0);
    if (_messages.size() >= most)
        return Taken::TooMany;
    if (is(message, Command::Cancel))
        markCancelled(*message);
    _messages.push_back(std::move(message));
    return Taken::Yes;
}

void EventQueue::markCancelled(Request const& cancel)
{
    auto const seq = cancel.arguments["requestId"].asInteger();
    if (!seq.has_value())
        return;
    auto const waits = std::ranges::any_of(
        _messages, [&](auto const& message) { return message.has_value() && message->seq == *seq; });
    if (waits || _inProgress == seq)
        _cancelled.insert(*seq);
}

void EventQueue::streamEnded(StreamError error, std::string reason)
{
    if (_stream == StreamState::Ended)
        return;
    _stream = StreamState::Ended;
    _streamEnd = StreamEnded { .error = error, .reason = std::move(reason) };
    _output.drop();
}

void EventQueue::programLoaded(std::expected<LoadedProgram, std::string> result)
{
    _loaded = ProgramLoaded { std::move(result) };
}

void EventQueue::parked(std::optional<debug::StopReason> reason)
{
    _park = GuestParked { .reason = reason };
}

void EventQueue::guestEnded(std::optional<GuestEnd> how)
{
    _guestEnd.emplace(std::move(how));
}

std::optional<Event> EventQueue::next(core::SteadyTimePoint now)
{
    if (_streamEnd.has_value() && _messages.empty())
        return *std::exchange(_streamEnd, std::nullopt);
    if (_guestEnd.has_value())
        return GuestEnded { .how = *std::exchange(_guestEnd, std::nullopt), .output = _output.takeRest() };
    if (_loaded.has_value())
        return *std::exchange(_loaded, std::nullopt);
    if (_park.has_value())
    {
        auto park = *std::exchange(_park, std::nullopt);
        park.output = _output.takeAll();
        return park;
    }
    if (_timer.has_value() && *_timer <= now)
    {
        _timer.reset();
        return TimerCame {};
    }
    if (!_messages.empty())
        return takeMessage();
    if (auto part = _output.take(); part.has_value())
        return *std::move(part);
    return std::nullopt;
}

Event EventQueue::takeMessage()
{
    if (_inProgress.has_value())
        _cancelled.erase(*_inProgress);
    _inProgress.reset();
    auto message = std::move(_messages.front());
    _messages.pop_front();
    if (!message.has_value())
        return std::move(message).error();
    _inProgress = message->seq;
    auto const cancellation = isCancelled(message->seq) ? Cancellation::Cancelled : Cancellation::None;
    return RequestCame { .request = *std::move(message), .cancellation = cancellation };
}

Events::Events(Limits const& limits, IWaitClock& clock): _clock { &clock }, _queue { limits }
{
}

Taken Events::put(std::expected<Request, BadMessage> message)
{
    auto const taken = [&] {
        auto const lock = std::scoped_lock { _mutex };
        return _queue.put(std::move(message));
    }();
    _changed.notify_one();
    return taken;
}

void Events::streamEnded(StreamError error, std::string reason)
{
    {
        auto const lock = std::scoped_lock { _mutex };
        _queue.streamEnded(error, std::move(reason));
    }
    _changed.notify_one();
}

void Events::programLoaded(std::expected<LoadedProgram, std::string> result)
{
    {
        auto const lock = std::scoped_lock { _mutex };
        _queue.programLoaded(std::move(result));
    }
    _changed.notify_one();
}

void Events::parked(std::optional<debug::StopReason> reason)
{
    {
        auto const lock = std::scoped_lock { _mutex };
        _queue.parked(reason);
    }
    _changed.notify_one();
}

void Events::guestEnded(std::optional<GuestEnd> how)
{
    {
        auto const lock = std::scoped_lock { _mutex };
        _queue.guestEnded(std::move(how));
    }
    _changed.notify_one();
}

bool Events::isCancelled(int64_t seq)
{
    auto const lock = std::scoped_lock { _mutex };
    return _queue.isCancelled(seq);
}

void Events::setTimer(core::SteadyDuration wait)
{
    auto const lock = std::scoped_lock { _mutex };
    _queue.setTimer(_clock->now() + wait);
}

Room Events::write(OutputCategory category, std::span<std::byte const> bytes)
{
    auto text = std::string {};
    text.reserve(bytes.size());
    std::ranges::transform(
        bytes, std::back_inserter(text), [](std::byte byte) { return static_cast<char>(byte); });
    auto const room = [&] {
        auto const lock = std::scoped_lock { _mutex };
        return _queue.write(category, text);
    }();
    _changed.notify_one();
    return room;
}

void Events::onRoom(std::function<void()> roomAgain)
{
    auto const lock = std::scoped_lock { _mutex };
    _roomAgain = std::move(roomAgain);
}

Event Events::next()
{
    auto lock = std::unique_lock { _mutex };
    auto event = _queue.next(_clock->now());
    while (!event.has_value())
    {
        if (auto const timer = _queue.timer(); timer.has_value())
            _clock->waitUntil(lock, _changed, *timer);
        else
            _changed.wait(lock);
        event = _queue.next(_clock->now());
    }
    // Without a function there is nobody to call, and the call stays owed.
    auto const call = _roomAgain && _queue.takeOwedCall() ? _roomAgain : std::function<void()> {};
    lock.unlock();
    if (call)
        call();
    return *std::move(event);
}

} // namespace isoline::dap::detail
