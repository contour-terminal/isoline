// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/dap/Limits.hpp>
#include <isoline/dap/Protocol.hpp>
#include <isoline/dap/detail/Events.hpp>
#include <isoline/dap/detail/Gate.hpp>
#include <isoline/dap/detail/SessionLogic.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/json/Value.hpp>

namespace isoline::dap::testing
{

/// Handlers that answer every request with nothing, and decide stops as the test says.
class ScriptedHandlers final: public detail::IRequestHandlers, public detail::IProgramOpener
{
  public:
    /// What a stop for another reason than a pause comes to.
    detail::StopVerdict verdict { detail::ShownStop { .kind = StopKind::Breakpoint } };
    std::vector<ThreadEntry> threadList { { .id = 1, .name = "main" } }; ///< What threads() gives.
    detail::Answer reply { .body = json::Value {} };                     ///< What answer() gives.
    std::vector<json::Object> atStop {};                                 ///< The events of every decision.
    std::vector<json::Object> atLoad {};                                 ///< The events open() gives.
    std::vector<std::string> served {};                                  ///< The commands answer() was given.
    std::size_t resumes = 0;                                             ///< How often resumed() was called.
    std::size_t continues = 0;                                           ///< How often continued() was.
    std::size_t decisions = 0;                                           ///< How often decide() was.
    ClientFeatures client {};                                            ///< What open() was told.
    detail::SourceSettings settings {};                                  ///< Likewise.

    [[nodiscard]] detail::OpenedProgram open(ClientFeatures const& features,
                                             detail::SourceSettings const& given) override
    {
        client = features;
        settings = given;
        return { .handlers = *this, .events = atLoad };
    }
    [[nodiscard]] detail::Answer answer(Command command, detail::Request const& /*request*/) override
    {
        served.emplace_back(rowOf(command).name);
        return reply;
    }
    [[nodiscard]] std::vector<ThreadEntry> threads() override { return threadList; }
    [[nodiscard]] detail::Decision decide(debug::StopReason /*reason*/) override
    {
        ++decisions;
        return { .verdict = verdict, .events = atStop };
    }
    [[nodiscard]] detail::ShownStop shownPause() override
    {
        auto const running = std::ranges::find(threadList, ThreadState::Runs, &ThreadEntry::state);
        return { .kind = StopKind::Pause,
                 .threadId = running != threadList.end() ? running->id : threadList.front().id };
    }
    void continued() override { ++continues; }
    void resumed() override { ++resumes; }
};

/// Arguments that hold what the row of @p command asks for, and no more; null for a command without a row.
[[nodiscard]] json::Value fittingArguments(std::string_view command);

/// Where the guest of a World is.
enum class GuestAt : uint8_t
{
    Start,      ///< It has not begun.
    Code,       ///< In guest code.
    HostWait,   ///< Between turns: it waits for the host, or yielded.
    RoomWait,   ///< Between turns: its output waits for room.
    AtomicWait, ///< In memory.atomic.wait, where no turn comes.
    Parked,     ///< At the gate.
    Done,       ///< It ended.
};

/// A session without threads: the real events, rules of the gate and logic, and a guest and a debugger made
/// up. Each function is one step of one of the three threads, taken whole. It is copied to try several steps
/// from one state.
class World
{
  public:
    /// @param handlers The handlers; must outlive it and its copies.
    /// @param limits The session's.
    explicit World(ScriptedHandlers& handlers, Limits const& limits = {});

    // The reader's steps.

    /// The client sends a request.
    /// @param command Its command.
    /// @param arguments Its arguments; without them, such as its row asks for.
    /// @return Its number.
    int64_t request(std::string_view command, std::optional<json::Value> arguments = {});

    /// The stream ends.
    void hangUp(StreamError error = StreamError::Closed);

    // The session's steps.

    /// Takes the next event and does what the logic says.
    /// @return False where none waits, or the session ended.
    bool serveOne();

    /// Takes every event that waits.
    void serveAll();

    /// Lets time pass.
    void pass(std::chrono::milliseconds time) { _now += time; }

    /// Takes the next event out, without serving it.
    [[nodiscard]] std::optional<detail::Event> takeEvent();

    /// Does what the logic says to @p event.
    void serve(detail::Event event);

    // The guest's steps. Each is possible only where the guest is at the right place.

    /// Loading the program is over.
    void load(std::expected<detail::LoadedProgram, std::string> result = detail::LoadedProgram {
                  .name = "guest" });

    /// An instruction stops for the debugger's request. Precondition: pauseRequested().
    void stopForPause();

    /// An instruction stops for another reason.
    void stop(debug::StopReason reason);

    /// Guest code goes over into a wait.
    void wait(GuestAt where);

    /// The wait is over.
    void wakeUp();

    /// The guest writes @p text, and waits for room if it is told to.
    void print(std::string_view text);

    /// A turn of the component's store is over: the guest looks at the gate.
    void turn();

    /// The parked guest looks whether it was released, and goes on if so.
    /// @return Whether it was.
    bool leave();

    /// The guest returns, or its wait is ended by the interrupter.
    void end(GuestEnd how = {});

    // Short ways.

    /// Goes from the start to a program that is loaded and to be configured.
    void configure(json::Value launchArguments = json::Object {});

    /// Goes from the start to a guest in guest code.
    void run();

    /// Takes what was sent since the last call, each as "response:<command>", "error:<command>:<its name>",
    /// "event:<name>", or "event:stopped:<reason>".
    [[nodiscard]] std::vector<std::string> takeSummary();

    /// Takes what was sent since the last call.
    [[nodiscard]] std::vector<json::Value> takeSent() { return std::exchange(_sent, {}); }

    [[nodiscard]] detail::SessionLogic const& logic() const noexcept { return _logic; }
    [[nodiscard]] detail::GateRules const& gate() const noexcept { return _gate; }
    [[nodiscard]] detail::EventQueue const& events() const noexcept { return _events; }
    [[nodiscard]] GuestAt guest() const noexcept { return _guest; }
    /// How the guest was released and has not gone on yet.
    [[nodiscard]] std::optional<debug::ResumeKind> releasedBy() const noexcept { return _releasedBy; }
    [[nodiscard]] bool isPauseRequested() const noexcept { return _debugger.isRequested; }
    [[nodiscard]] bool isInterrupted() const noexcept { return _isInterrupted; }
    [[nodiscard]] bool isStreamOpen() const noexcept { return _isStreamOpen; }
    [[nodiscard]] bool hasRoom() const noexcept { return _hasRoom; }

    /// Everything the next steps depend on, as text: two worlds of one key go on alike.
    [[nodiscard]] std::string key() const;

    /// What the logic told to do and the test did not expect to see done by itself.
    std::vector<detail::Action> others {};

  private:
    /// The debugger's request, as debug::Debugger::requestPause() describes it.
    struct Requests
    {
        bool isRequested = false; ///< The next instruction stops for it.
        bool isAnswered = false;  ///< The stop the guest is at answers it, unless it goes on by Proceed.
    };

    void perform(detail::Action const& action);
    void arrive(std::optional<debug::StopReason> reason);

    detail::EventQueue _events;
    detail::GateRules _gate {};
    detail::SessionLogic _logic;
    GuestAt _guest = GuestAt::Start;
    GuestAt _back = GuestAt::Code; ///< Where the parked guest goes on.
    Requests _debugger {};
    bool _isInterrupted = false; ///< IDebuggee::end() was called.
    bool _isStreamOpen = true;
    bool _hasRoom = false;    ///< The function given to onRoom() was called since the guest was told Full.
    bool _isEndAsked = false; ///< By `disconnect`, or the stream's end was taken.
    core::SteadyTimePoint _now {};
    int64_t _requests = 0;
    std::string _mailbox {};                        ///< The first letters of the requests that wait.
    std::string _flags {};                          ///< Those of the events that are flags.
    std::optional<debug::StopReason> _parkedFor {}; ///< Why the guest stopped last; none between turns.
    std::optional<debug::ResumeKind> _releasedBy {};
    std::vector<json::Value> _sent {};
};

} // namespace isoline::dap::testing
