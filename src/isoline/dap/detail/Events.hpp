// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Clock.hpp>

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <functional>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <isoline/dap/ByteStream.hpp>
#include <isoline/dap/Debuggee.hpp>
#include <isoline/dap/Limits.hpp>
#include <isoline/dap/WaitClock.hpp>
#include <isoline/dap/detail/Output.hpp>
#include <isoline/dap/detail/Requests.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/symbols/DwarfSymbols.hpp>
#include <isoline/symbols/FormatterRules.hpp>

/// @file
/// What the session's thread waits for. It waits for nothing else, never for the gate.

namespace isoline::dap::detail
{

/// Whether a request was cancelled before it was taken.
enum class Cancellation : uint8_t
{
    None,
    Cancelled,
};

/// A request came.
struct RequestCame
{
    Request request;                                ///< It.
    Cancellation cancellation = Cancellation::None; ///< Whether the client wants no answer any more.
};

/// How a person wants to see the program's source and values, as the launch has it.
struct SourceSettings
{
    std::vector<symbols::PathPrefix> sourceMap {}; ///< The launch's prefix pairs.
    std::vector<RuleFile> ruleFiles {};            ///< The user's rule files, unread.
    /// Whether the rules for the C++ library count, too.
    symbols::BuiltInRules builtInRules = symbols::BuiltInRules::Used;
};

/// What the session is told of a program that was loaded.
struct LoadedProgram
{
    std::string name {};                  ///< For people, the program's file name.
    std::vector<std::string> usedKeys {}; ///< The keys of the launch the launcher read.
    SourceSettings source {};             ///< What the launcher read of them.
};

/// The program was loaded, or was not, and why.
struct ProgramLoaded
{
    std::expected<LoadedProgram, std::string> result; ///< The program; or what to tell the person.
};

/// The guest's thread is parked, and the session has the debugger to itself.
struct GuestParked
{
    /// Why it stopped; none where it is between two turns, without a paused guest.
    std::optional<debug::StopReason> reason {};
    std::vector<OutputPart> output {}; ///< What the guest wrote before that was not sent yet.
};

/// The guest ended, or never ran and never will.
struct GuestEnded
{
    std::optional<GuestEnd> how {};    ///< How it ended; none where it never ran.
    std::vector<OutputPart> output {}; ///< What the guest wrote that was not sent yet.
};

/// Nothing more comes from the client.
struct StreamEnded
{
    StreamError error = StreamError::Closed; ///< Why.
    std::string reason {};                   ///< What was wrong with what came, for a person; else empty.
};

/// The time that was asked for has come.
struct TimerCame
{
};

/// What the session's thread takes, one at a time.
using Event = std::variant<StreamEnded,
                           GuestEnded,
                           ProgramLoaded,
                           GuestParked,
                           TimerCame,
                           RequestCame,
                           BadMessage,
                           OutputPart>;

/// Whether a message of the client was taken.
enum class Taken : uint8_t
{
    TooMany, ///< It was not: more wait than may.
    Yes,
};

/// The events that wait and the order they are taken in, without a lock.
///
/// The stream's end, the guest's end, the program's loading and the park are flags: of each at most one is
/// outstanding, and none counts against a bound. They come first, then a message, then output, so that a
/// guest that prints does not starve a request. The stream's end alone waits until the messages before it are
/// taken, and so a client that writes its requests and hangs up still has an answer to each. A long one is
/// given up after a while, as if it was cancelled: isCancelled().
///
/// What a guest printed before it parked or ended comes with that event: else a client would read it after
/// `terminated`, which many take for the end.
class EventQueue
{
  public:
    /// @param limits How much may wait.
    explicit EventQueue(Limits const& limits);

    /// Puts a message of the client behind the others. A `cancel` also marks the request it names, if that
    /// one waits or is in progress. A `disconnect` has a place even where no other request has.
    [[nodiscard]] Taken put(std::expected<Request, BadMessage> message);

    /// Tells that the client sends no more. Output is dropped from now on. Only the first call counts.
    /// @param error Why.
    /// @param reason What was wrong with what came, for a person; else empty.
    void streamEnded(StreamError error, std::string reason = {});

    /// Tells that loading the program is over.
    void programLoaded(std::expected<LoadedProgram, std::string> result);

    /// Tells that the guest's thread is parked.
    /// @param reason Why it stopped; none between turns.
    void parked(std::optional<debug::StopReason> reason);

    /// Tells that the guest ended, once.
    /// @param how How; none where it never ran.
    void guestEnded(std::optional<GuestEnd> how);

    /// Takes output of the guest.
    [[nodiscard]] Room write(OutputCategory category, std::string_view bytes)
    {
        return _output.write(category, bytes);
    }

    /// Has TimerCame be an event once it is @p when. There is one such time: it takes the place of an
    /// earlier.
    void setTimer(core::SteadyTimePoint when) noexcept { _timer = when; }

    /// When the next event comes by itself.
    /// @return Nothing where no time was asked for.
    [[nodiscard]] std::optional<core::SteadyTimePoint> timer() const noexcept { return _timer; }

    /// Takes the next event.
    /// @param now The time.
    /// @return It; nothing where none waits.
    [[nodiscard]] std::optional<Event> next(core::SteadyTimePoint now);

    /// Whether the writer that was told Room::Full is to be called now, which settles it.
    [[nodiscard]] bool takeOwedCall() noexcept { return _output.takeOwedCall(); }

    /// Whether to give up the answer to the request @p seq, the one taken last: it was cancelled since, or
    /// the client leaves. That is so while a `disconnect` or a `terminate` waits, and once the client sends
    /// no more. They would wait for that answer, so all answers together have Limits::answeringAfterEnd from
    /// the first call that finds the client leaving: most are short, and it may read them.
    /// @param now The time.
    [[nodiscard]] bool isCancelled(int64_t seq, core::SteadyTimePoint now);

    /// Whether to give up whatever is in progress, as the client leaves and that time is over.
    /// @param now The time.
    [[nodiscard]] bool isClientGone(core::SteadyTimePoint now);

    /// How many messages wait.
    [[nodiscard]] std::size_t messagesWaiting() const noexcept { return _messages.size(); }

    /// How many bytes of output wait.
    [[nodiscard]] std::size_t outputWaiting() const noexcept { return _output.size(); }

  private:
    /// Whether the client asked for the end, or can ask for nothing more.
    [[nodiscard]] bool isClientLeaving() const;

    /// Marks the request a `cancel` names.
    void markCancelled(Request const& cancel);

    /// Takes the next message. Precondition: one waits.
    [[nodiscard]] Event takeMessage();

    std::size_t _mostMessages;           ///< How many messages may wait.
    core::SteadyDuration _answeringTime; ///< Limits::answeringAfterEnd.
    /// When isClientGone() first found the client leaving; nothing while it stays.
    std::optional<core::SteadyTimePoint> _leavingSince {};
    std::optional<StreamEnded> _streamEnd {};
    std::optional<std::optional<GuestEnd>> _guestEnd {};
    std::optional<ProgramLoaded> _loaded {};
    std::optional<GuestParked> _park {};
    std::optional<core::SteadyTimePoint> _timer {};
    std::deque<std::expected<Request, BadMessage>> _messages {};
    std::optional<int64_t> _inProgress {}; ///< The request taken last.
    std::set<int64_t> _cancelled {}; ///< Those of the waiting requests and _inProgress that are cancelled.
    OutputQueue _output;
    /// Whether the stream's end was told already.
    enum class StreamState : uint8_t
    {
        Open,
        Ended,
    } _stream = StreamState::Open;
};

/// An EventQueue between threads. Every function may be called on any thread, but next() on the session's
/// alone.
class Events final: public IOutputSink
{
  public:
    /// @param limits How much may wait.
    /// @param clock The time; must outlive it.
    Events(Limits const& limits, IWaitClock& clock);

    /// As EventQueue's.
    [[nodiscard]] Taken put(std::expected<Request, BadMessage> message);
    void streamEnded(StreamError error, std::string reason = {});
    void programLoaded(std::expected<LoadedProgram, std::string> result);
    void parked(std::optional<debug::StopReason> reason);
    void guestEnded(std::optional<GuestEnd> how);
    [[nodiscard]] bool isCancelled(int64_t seq);
    [[nodiscard]] bool isClientGone();

    /// Has TimerCame be an event after @p wait, in place of an earlier time that has not come.
    void setTimer(core::SteadyDuration wait);

    [[nodiscard]] Room write(OutputCategory category, std::span<std::byte const> bytes) override;
    void onRoom(std::function<void()> roomAgain) override;

    /// Waits for the next event. Calls the function given to onRoom() where that is owed.
    /// @return It.
    [[nodiscard]] Event next();

  private:
    IWaitClock* _clock;               ///< The time.
    std::mutex _mutex;                ///< Guards what follows.
    std::condition_variable _changed; ///< Notified when an event is put.
    EventQueue _queue;                ///< The events.
    std::function<void()> _roomAgain; ///< What to call when there is room again.
};

} // namespace isoline::dap::detail
