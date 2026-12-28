// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/dap/ByteStream.hpp>
#include <isoline/dap/Debuggee.hpp>
#include <isoline/dap/Limits.hpp>
#include <isoline/dap/Protocol.hpp>
#include <isoline/dap/SessionEnd.hpp>
#include <isoline/dap/detail/Events.hpp>
#include <isoline/dap/detail/Requests.hpp>
#include <isoline/dap/detail/StopFilter.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/json/Value.hpp>
#include <isoline/symbols/DwarfSymbols.hpp>

namespace isoline::dap::detail
{

// ---------------------------------------------------------------------------------------------------------------
// What the session is to do, in order.

/// Send a message; the writer numbers it.
struct Send
{
    json::Object message; ///< It.
};

/// Have the guest's thread load the program: Gate::launch().
struct LoadProgram
{
    json::Value arguments; ///< The launch request's.
    Stops entry;           ///< Whether the first instruction is a stop.
    Debugging debugging;   ///< Whether anything but a pause is.
};

/// Turn a filter on or off: StopFilter::set().
struct SetFilter
{
    ExceptionFilter filter; ///< Which.
    Stops stops;            ///< Whether the guest stops there.
};

/// A stop is shown: StopFilter::useUpEntry().
struct UseUpEntry
{
};

/// Let the guest's thread run the program: Gate::start().
struct StartGuest
{
};

/// Ask for the guest's thread to be parked: Gate::askForPark().
struct AskForPark
{
};

/// Let the parked guest go on: Gate::release().
struct ReleaseGuest
{
    debug::Resume how {}; ///< How.
};

/// End the guest, in whatever state it is: Gate::endGuest().
struct EndGuest
{
};

/// Have TimerCame be an event after a while, in place of any earlier time: Events::setTimer().
struct SetTimer
{
    std::chrono::milliseconds wait { 0 }; ///< How long.
};

/// Close the stream, which ends the reader.
struct CloseStream
{
};

/// One thing to do.
using Action = std::variant<Send,
                            LoadProgram,
                            SetFilter,
                            UseUpEntry,
                            StartGuest,
                            AskForPark,
                            ReleaseGuest,
                            EndGuest,
                            SetTimer,
                            CloseStream>;

// ---------------------------------------------------------------------------------------------------------------
// What the logic leaves to what knows symbols, breakpoints and the engine.

/// A stop to show.
struct ShownStop
{
    StopKind kind = StopKind::Pause;        ///< Why.
    int64_t threadId = 1;                   ///< The thread that stopped.
    std::vector<int64_t> hitBreakpoints {}; ///< The breakpoints that held.
    std::string description {};             ///< For people, in place of the reason; may be empty.
    std::string text {};                    ///< More of it, such as a trap's name; may be empty.
};

/// Whether a stop is shown, or how the guest goes on from it: a false condition, a log point, a step that is
/// not over.
using StopVerdict = std::variant<ShownStop, debug::Resume>;

/// What a stop of the guest comes to.
struct Decision
{
    StopVerdict verdict; ///< It.
    std::vector<json::Object>
        events {}; ///< To send first: what a person is told, whether it is shown or not.
};

/// The answer to a request.
struct Answer
{
    std::expected<json::Value, RequestError> body; ///< The response's body, null for none; or why it failed.

    /// For a step, what follows the answer: how the guest goes on, or the next stop, where the step was over
    /// without a run of the guest.
    std::optional<StopVerdict> next {};

    std::vector<json::Object> events {}; ///< What the client is told beside it.
};

/// Whether a person waits for the guest to stop.
enum class PauseAsked : uint8_t
{
    No, ///< Nobody does. The debugger may have been asked all the same, by the session, to park the guest.
    ByPerson, ///< A `pause` came: the next stop is shown, whatever the handlers say.
};

/// What answers, for a loaded program, the requests the logic does not answer itself. There is none before a
/// program is loaded (IProgramOpener). Every function is called on the session's thread, and none waits.
class IRequestHandlers
{
  public:
    virtual ~IRequestHandlers() = default;

    /// Answers a request, whose phase, arguments and need of the guest hold: where CommandRow::need is
    /// Parked, the debugger is free, and where it is Stopped, there is a paused guest.
    [[nodiscard]] virtual Answer answer(Command command, Request const& request) = 0;

    /// The threads there are, while the guest's thread is parked. Never none.
    [[nodiscard]] virtual std::vector<ThreadEntry> threads() = 0;

    /// Decides a stop of the guest for another reason than a pause. That the session may have parked the
    /// guest for itself meanwhile does not matter: a step goes on, and ends where it should.
    /// @param reason Why it stopped.
    [[nodiscard]] virtual Decision decide(debug::StopReason reason) = 0;

    /// A person asked for a pause, and the guest is at a stop that is shown for no other reason. A step in
    /// progress ends there.
    [[nodiscard]] virtual ShownStop shownPause() = 0;

    /// The person lets the guest go on without a step: one in progress is to stop it no more. It may be,
    /// where what is shown is a guest that waits for the host.
    virtual void continued() = 0;

    /// The stop that was shown is over: references into it are stale.
    virtual void resumed() = 0;
};

/// A program that was opened.
struct OpenedProgram
{
    std::reference_wrapper<IRequestHandlers> handlers; ///< Its handlers, which outlive the logic's last call.
    std::vector<json::Object> events {}; ///< To send before `initialized`: its modules, and what is missing.
};

/// Makes the handlers of a program, which is there from then on: nothing asks about one that is not.
class IProgramOpener
{
  public:
    virtual ~IProgramOpener() = default;

    /// Opens the program that was loaded, with its symbols. Called on the session's thread, once at most.
    /// @param client What the client said of itself.
    /// @param settings How the person wants to see its source.
    [[nodiscard]] virtual OpenedProgram open(ClientFeatures const& client,
                                             SourceSettings const& settings) = 0;
};

// ---------------------------------------------------------------------------------------------------------------

/// The rules of a session: one event in, what is to be done out. It has no thread and no lock, never waits,
/// and touches neither the gate nor the stream itself.
class SessionLogic
{
  public:
    /// @param opener What makes the handlers of the other requests; must outlive it.
    /// @param limits How much may wait.
    SessionLogic(IProgramOpener& opener, Limits const& limits);

    /// Takes one event.
    /// @param event It.
    /// @return What is to be done, in this order, before the next event is taken.
    [[nodiscard]] std::vector<Action> handle(Event event);

    /// Why the session ended.
    /// @return Nothing while it goes on.
    [[nodiscard]] std::optional<SessionEnd> ended() const noexcept { return _ended; }

    /// How far it has come.
    [[nodiscard]] Phase phase() const noexcept { return _phase; }

    /// Whether the client is shown a stop.
    [[nodiscard]] bool isStopShown() const noexcept { return _shown != Shown::Nothing; }

    /// Whether what the client is shown is a guest that waits for the host.
    [[nodiscard]] bool isWaitShown() const noexcept { return _shown == Shown::Wait; }

    /// Whether a person asked for a pause and no stop was shown since.
    [[nodiscard]] bool isPauseWanted() const noexcept { return _pause == PauseAsked::ByPerson; }

    /// For SessionEnd::StreamFailed, what was wrong; else empty.
    [[nodiscard]] std::string const& reason() const noexcept { return _reason; }

    /// Whether the guest is to end.
    [[nodiscard]] bool isEnding() const noexcept { return _ending == Ending::Yes; }

    /// The requests that wait for the guest to be parked, in their order.
    [[nodiscard]] std::vector<Request> const& waiting() const noexcept { return _waiting; }

  private:
    /// What the client is shown.
    enum class Shown : uint8_t
    {
        Nothing, ///< The guest runs, as far as the client knows.
        Stop,    ///< A stop, with a paused guest.
        Wait,    ///< A guest that waits for the host, without one.
    };

    /// Whether the guest is to end.
    enum class Ending : uint8_t
    {
        No,
        Yes,
    };

    /// What serving a request comes to: its answer was sent; or why it failed, which is yet to be answered.
    using Outcome = std::expected<void, RequestError>;

    /// A request the logic answers itself.
    struct OwnRequest
    {
        Command command;                               ///< Which.
        Outcome (SessionLogic::*take)(Request const&); ///< What does.
    };

    /// Those requests; every other is the handlers'.
    [[nodiscard]] static std::span<OwnRequest const> ownRequests() noexcept;

    // One function per event.
    void take(StreamEnded const& event);
    void take(GuestEnded& event);
    void take(ProgramLoaded& event);
    void take(GuestParked& event);
    void take(TimerCame const& event);
    void take(RequestCame& event);
    void take(BadMessage const& event);
    void take(OutputPart const& event);

    // One function per request of ownRequests(). Each sends its answer, or gives why there is none but that.
    [[nodiscard]] Outcome initialize(Request const& request);
    [[nodiscard]] Outcome launch(Request const& request);
    [[nodiscard]] Outcome configurationDone(Request const& request);
    [[nodiscard]] Outcome setExceptionBreakpoints(Request const& request);
    [[nodiscard]] Outcome threads(Request const& request);
    [[nodiscard]] Outcome resume(Request const& request);
    [[nodiscard]] Outcome pause(Request const& request);
    [[nodiscard]] Outcome terminate(Request const& request);
    [[nodiscard]] Outcome disconnect(Request const& request);
    [[nodiscard]] Outcome cancel(Request const& request);

    /// The program's handlers.
    ///
    /// Precondition (checked): a program was loaded, as it was in every phase of OnceLoaded.
    [[nodiscard]] IRequestHandlers& handlers() const noexcept;

    /// Whether the guest has ended, or there will be none.
    [[nodiscard]] bool isOver() const noexcept
    {
        return _phase == Phase::Ended || _phase == Phase::NoProgram;
    }

    /// Holds a request to its row.
    /// @return Its row, where it may be served now or once the guest is parked.
    [[nodiscard]] std::expected<CommandRow const*, RequestError> admit(Request const& request) const;

    /// Serves a request that was admitted, now or once the guest is parked.
    [[nodiscard]] Outcome serveOrKeep(Command command, GuestNeed need, Request& request);

    /// Serves a request that may be served now, whatever it comes to.
    void serve(Command command, Request const& request);

    /// Serves it by the function of ownRequests(), or by the handlers.
    [[nodiscard]] Outcome serveByRow(Command command, Request const& request);

    /// Answers by the handlers.
    [[nodiscard]] Outcome serveByHandlers(Command command, Request const& request);

    /// Serves the requests that waited for the park, in their order.
    void serveWaiting();

    /// Decides a park at a stop, once every request that waited for it is served.
    void decideStop(debug::StopReason reason);

    /// Decides a park between two turns, likewise.
    void decideTurn();

    /// Shows a stop, which is what a `pause` waited for.
    void show(Shown what, ShownStop const& stop);

    /// Lets the parked guest go on from what was shown.
    void goOn(debug::Resume how);

    /// Has the guest end, once.
    void beginEnding();

    /// Closes the stream and ends the session, if there is a reason to.
    void endSession();

    void send(json::Object message) { _actions.emplace_back(Send { std::move(message) }); }
    void send(std::vector<OutputPart> const& output);
    void fail(Request const& request, RequestError const& error);
    void note(std::string_view text);

    IProgramOpener* _opener;                ///< What makes the handlers.
    IRequestHandlers* _handlers = nullptr;  ///< The program's: null until it is loaded; see handlers().
    ClientFeatures _client {};              ///< What the client said of itself.
    std::size_t _mostWaiting;               ///< How many requests may wait for a park.
    std::size_t _nameBytes;                 ///< The most that is shown of a thread's name.
    std::chrono::milliseconds _pauseNotice; ///< How long a pause may take before the person is told why.
    Phase _phase = Phase::BeforeInitialize; ///< How far it has come.
    Ending _ending = Ending::No;            ///< Whether the guest is to end.
    Shown _shown = Shown::Nothing;          ///< What the client is shown.
    PauseAsked _pause = PauseAsked::No;     ///< Whether a person waits for a stop.
    std::optional<Request> _launch {};      ///< The launch, until it is answered.
    std::string _program {};                ///< The program's name.
    std::vector<ThreadEntry> _threads;      ///< Those of the last park.
    int64_t _threadShown = 1;               ///< The thread the last `stopped` named.
    std::vector<Request> _waiting {};       ///< The requests kept aside until the guest is parked.
    std::optional<SessionEnd> _endAsked {}; ///< Why the session is to end, once the guest has.
    std::optional<SessionEnd> _ended {};    ///< Why it ended.
    std::string _reason {};          ///< What was wrong with what the client sent, where that ended it.
    std::vector<Action> _actions {}; ///< What the event in progress gave so far.
};

} // namespace isoline::dap::detail
