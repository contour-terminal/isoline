// SPDX-License-Identifier: Apache-2.0
//
// Walks every order of the steps of three threads, the reader, the session and the guest, over the real
// events, gate rules and session logic, as tests/dap/gate_model.py walks its model of them, over the same
// kinds of guests. The client sends a few requests of five kinds: one that needs the guest parked, a pause, a
// resume, and both ways to end. A stop is shown, passed by, or goes on by a new plan. It asks what the model
// asks: that something can always go on, that the end can be reached from everywhere, and that nobody waits
// for a park that was not asked for. It also looks at what each step sends: every request gets one answer, no
// stop is shown once the guest is to end, no pause that nobody asked for. It does not cover the locks of
// Events and Gate (their own tests do), errors in requests, `cancel`, or the time.
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <format>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/dap/testing/World.hpp>

using namespace isoline::dap;
using namespace isoline::dap::testing;
namespace debug = isoline::debug;

namespace
{

/// Whether the guest runs on a component's store, which comes to turns.
enum class Kind : uint8_t
{
    Core,
    Component,
};

/// How a guest behaves.
enum class Nature : uint8_t
{
    Waiting, ///< It waits, writes and returns.
    Busy,    ///< It never leaves guest code.
    Stuck,   ///< Nobody wakes it from an atomic wait.
};

/// One walk: a guest, and how much happens.
struct Walk
{
    std::string_view name;
    Kind kind = Kind::Component;
    Nature nature = Nature::Waiting;
    int capacity = 2; ///< The requests that may wait.
    int requests = 3; ///< Those the client sends, each of every kind.
    int outputs = 0;  ///< What the guest writes; Forever: without end.
    int stops = 0;    ///< The breakpoints it meets.
};

constexpr auto Forever = -1;

/// The requests a client sends: a breakpoint change, a pause, a resume, and both ways to end.
constexpr auto Commands =
    std::to_array<std::string_view>({ "setBreakpoints", "pause", "continue", "terminate", "disconnect" });

/// What a stop at a breakpoint, or a park between turns, comes to.
enum class Choice : uint8_t
{
    ShowOrWait,     ///< The stop is shown; between turns, the guest's thread waits.
    ProceedOrReady, ///< The condition is false; between turns, the guest's thread is ready.
    GoOnByPlan, ///< A step goes on by a plan of its own, which uses up a pause the debugger was asked for.
};

struct State
{
    World world;
    int requestsLeft;
    int outputsLeft;
    int stopsLeft;
    std::string wrong {}; ///< What must not be, if it is.

    [[nodiscard]] std::string key() const
    {
        return std::format("{}|{}|{}|{}", world.key(), requestsLeft, outputsLeft, stopsLeft);
    }
};

struct Step
{
    std::string_view label;
    State state;
};

class Walker
{
  public:
    explicit Walker(Walk const& walk): _walk { walk } {}

    /// Walks it all.
    /// @return What is wrong, with the steps that lead there; empty where nothing is.
    std::string run()
    {
        // One byte of output fills the queue, and two requests the list of those that wait for a park.
        auto const limits = Limits { .requestsWaiting = static_cast<std::size_t>(_walk.capacity),
                                     .waitingForPark = 2,
                                     .outputWaiting = 1 };
        auto start = World { _handlers, limits };
        start.configure();
        static_cast<void>(start.takeSent());
        add({ std::move(start), _walk.requests, _walk.outputs, _walk.stops }, 0, "the program is loaded");
        while (!_open.empty())
        {
            auto [index, state] = std::move(_open.front());
            _open.pop_front();
            if (auto wrong = check(state); !wrong.empty())
                return trace(index, wrong);
            auto next = steps(state);
            auto moved = false;
            for (auto& step: next)
                moved = add(std::move(step.state), index, step.label) || moved;
            if (!_wrong.empty())
                return _wrong;
            if (!moved && !isOver(state))
                return trace(index, "nothing can go on");
            if (isOver(state))
                _ends.push_back(index);
        }
        return reachesEnd();
    }

    [[nodiscard]] std::size_t states() const noexcept { return _nodes.size(); }

  private:
    struct Node
    {
        std::size_t from;
        std::string_view label;
        std::vector<std::size_t> before {}; ///< Every state one step leads here from.
    };

    static bool isOver(State const& state)
    {
        return state.world.logic().ended().has_value() && state.world.guest() == GuestAt::Done
               && !state.world.isStreamOpen();
    }

    /// Adds a state behind @p from.
    /// @return Whether it is another state than that.
    bool add(State state, std::size_t from, std::string_view label)
    {
        // What a step did wrong is no part of the state it leads to, which may be a known one.
        if (!state.wrong.empty() && _wrong.empty())
            _wrong = std::format("{}\n  {}", trace(from, state.wrong), label);
        auto const [entry, isNew] = _index.try_emplace(state.key(), _nodes.size());
        if (isNew)
        {
            _nodes.push_back({ .from = from, .label = label });
            _open.emplace_back(entry->second, std::move(state));
        }
        _nodes[entry->second].before.push_back(from);
        return entry->second != from || isNew;
    }

    static std::string check(State const& state)
    {
        auto const& world = state.world;
        auto const& gate = world.gate();
        if (!world.logic().waiting().empty() && world.logic().ended().has_value())
            return "the session ended, and a request it kept aside was not answered";
        auto const isParkAwaited = !world.logic().waiting().empty() || world.logic().isPauseWanted();
        if (isParkAwaited && !(gate.isParkWanted() && world.isPauseRequested())
            && gate.state() != detail::GateState::Parked && gate.state() != detail::GateState::Ended
            && !gate.isEnding())
            return "a request waits for a park nobody asked for";
        return {};
    }

    /// Checks what one step sent, and forgets it.
    /// @param pausesBefore The `pause`s that waited before.
    static void checkSent(State& state, int64_t answersBefore, bool wasPauseWanted)
    {
        auto answers = int64_t { 0 };
        for (auto const& message: state.world.takeSummary())
        {
            if (!message.starts_with("event:"))
                ++answers;
            if (message.starts_with("event:stopped") && state.world.gate().isEnding())
                state.wrong = "a stop is shown although the guest is to end";
            if (message == "event:stopped:pause" && !wasPauseWanted)
                state.wrong = "a pause is shown nobody asked for";
        }
        if (answers != answersBefore)
            state.wrong = std::format("{} answers where {} are due", answers, answersBefore);
    }

    /// The requests that were taken in and not answered yet, the launch among them.
    static int64_t unanswered(State const& state)
    {
        return static_cast<int64_t>(state.world.events().messagesWaiting()
                                    + state.world.logic().waiting().size())
               + (state.world.logic().phase() < Phase::Running ? 1 : 0);
    }

    std::vector<Step> steps(State const& state)
    {
        auto next = std::vector<Step> {};
        readerSteps(state, next);
        guestSteps(state, next);
        sessionSteps(state, next);
        return next;
    }

    /// Adds what @p change makes of @p state.
    template <typename Change>
    static void put(std::vector<Step>& next, std::string_view label, State const& state, Change change)
    {
        auto changed = state;
        change(changed);
        next.push_back({ label, std::move(changed) });
    }

    static void readerSteps(State const& state, std::vector<Step>& next)
    {
        if (!state.world.isStreamOpen())
            return;
        if (state.requestsLeft == 0)
        {
            put(next, "reader: the stream ends", state, [](State& each) { each.world.hangUp(); });
            return;
        }
        for (auto const command: Commands)
            put(next, command, state, [&](State& each) {
                static_cast<void>(each.world.request(command));
                each.requestsLeft = each.world.isStreamOpen() ? each.requestsLeft - 1 : 0;
            });
    }

    void guestSteps(State const& state, std::vector<Step>& next) const
    {
        switch (state.world.guest())
        {
            case GuestAt::Start:
            case GuestAt::Done: return;
            case GuestAt::Code: codeSteps(state, next); return;
            case GuestAt::HostWait:
                put(next, "guest: a turn", state, [](State& each) { each.world.turn(); });
                if (!state.world.gate().isEnding())
                    put(next, "guest: the host completes", state, [](State& each) { each.world.wakeUp(); });
                return;
            case GuestAt::RoomWait:
                put(next, "guest: a turn", state, [](State& each) { each.world.turn(); });
                if (state.world.hasRoom() && !state.world.gate().isEnding())
                    put(next, "guest: its write completes", state, [](State& each) { each.world.wakeUp(); });
                return;
            case GuestAt::AtomicWait:
                if (state.world.isInterrupted())
                    put(next, "guest: interrupted", state, [](State& each) { each.world.end(); });
                if (_walk.nature != Nature::Stuck)
                    put(next, "guest: woken", state, [](State& each) { each.world.wakeUp(); });
                return;
            case GuestAt::Parked:
                put(next, "guest: looks whether it is released", state, [](State& each) {
                    static_cast<void>(each.world.leave());
                });
                return;
        }
    }

    void codeSteps(State const& state, std::vector<Step>& next) const
    {
        if (state.world.isPauseRequested())
            put(next, "guest: stops for a pause", state, [](State& each) { each.world.stopForPause(); });
        if (state.stopsLeft != 0)
            put(next, "guest: stops at a breakpoint", state, [](State& each) {
                --each.stopsLeft;
                each.world.stop(debug::StopReason::Breakpoint);
            });
        if (_walk.nature == Nature::Busy)
            return;
        if (_walk.kind == Kind::Component)
        {
            put(next, "guest: waits for the host", state, [](State& each) {
                each.world.wait(GuestAt::HostWait);
            });
            if (state.outputsLeft != 0)
                put(next, "guest: writes", state, [](State& each) {
                    each.outputsLeft -= each.outputsLeft == Forever ? 0 : 1;
                    each.world.print("x");
                });
        }
        else
            put(next, "guest: memory.atomic.wait", state, [](State& each) {
                each.world.wait(GuestAt::AtomicWait);
            });
        if (state.outputsLeft == 0)
            put(next, "guest: returns", state, [](State& each) { each.world.end(); });
    }

    void sessionSteps(State const& state, std::vector<Step>& next)
    {
        if (state.world.logic().phase() == Phase::Configuring && !state.world.logic().isEnding())
            put(next, "session: configurationDone", state, [](State& each) {
                each.world.serve(
                    detail::RequestCame { .request = { .seq = 1000, .command = "configurationDone" } });
                // Its own answer, and the launch's.
                checkSent(each, 2, false);
            });
        if (state.world.logic().ended().has_value())
            return;
        auto taken = state;
        auto const event = taken.world.takeEvent();
        if (!event.has_value())
            return;
        serve(next, state, taken, *event, Choice::ShowOrWait);
        auto const* const park = std::get_if<detail::GuestParked>(&*event);
        if (park == nullptr)
            return;
        serve(next, state, taken, *event, Choice::ProceedOrReady);
        if (park->reason == debug::StopReason::Breakpoint)
            serve(next, state, taken, *event, Choice::GoOnByPlan);
    }

    void serve(std::vector<Step>& next,
               State const& before,
               State const& taken,
               detail::Event const& event,
               Choice choice)
    {
        auto const isShown = choice == Choice::ShowOrWait;
        if (isShown)
            _handlers.verdict = detail::ShownStop { .kind = StopKind::Breakpoint };
        else
            _handlers.verdict = debug::Resume { choice == Choice::GoOnByPlan ? debug::ResumeKind::StepOver
                                                                             : debug::ResumeKind::Proceed };
        _handlers.threadList.front().state = isShown ? ThreadState::Waits : ThreadState::Ready;
        auto const wasPauseWanted = before.world.logic().isPauseWanted();
        auto const due = unanswered(before);
        put(next,
            isShown ? "session: serves, shows a stop" : "session: serves, shows no stop",
            taken,
            [&](State& each) {
                each.world.serve(event);
                checkSent(each, due - unanswered(each), wasPauseWanted);
            });
    }

    /// Looks whether an end can be reached from every state.
    [[nodiscard]] std::string reachesEnd() const
    {
        auto reaches = std::vector<bool>(_nodes.size());
        auto open = std::deque<std::size_t>(_ends.begin(), _ends.end());
        for (auto const end: _ends)
            reaches[end] = true;
        while (!open.empty())
        {
            auto const index = open.front();
            open.pop_front();
            for (auto const before: _nodes[index].before)
                if (!reaches[before])
                {
                    reaches[before] = true;
                    open.push_back(before);
                }
        }
        auto const stuck = std::ranges::find(reaches, false);
        return stuck == reaches.end()
                   ? std::string {}
                   : trace(static_cast<std::size_t>(stuck - reaches.begin()), "no way leads to the end");
    }

    [[nodiscard]] std::string trace(std::size_t index, std::string_view what) const
    {
        auto labels = std::vector<std::string_view> {};
        while (index != 0)
        {
            labels.push_back(_nodes[index].label);
            index = _nodes[index].from;
        }
        auto text = std::format("{}, after:", what);
        for (auto const label: labels | std::views::reverse)
            text += std::format("\n  {}", label);
        return text;
    }

    Walk _walk;
    ScriptedHandlers _handlers {};
    std::unordered_map<std::string, std::size_t> _index {};
    std::vector<Node> _nodes {};
    std::deque<std::pair<std::size_t, State>> _open {};
    std::vector<std::size_t> _ends {};
    std::string _wrong {}; ///< The first step that did wrong, with those that lead there.
};

/// The model's guests, each with as many events as a test has time for.
constexpr auto Walks = std::to_array<Walk>({
    { .name = "a component that waits", .requests = 3, .stops = 1 },
    { .name = "a component that prints", .requests = 2, .outputs = 2 },
    { .name = "a component that prints for ever", .requests = 2, .outputs = Forever, .stops = 1 },
    { .name = "a component, and one request may wait", .capacity = 1, .requests = 3 },
    { .name = "a component that stays in guest code", .nature = Nature::Busy, .requests = 3, .stops = 1 },
    { .name = "a core module", .kind = Kind::Core, .requests = 2, .stops = 2 },
    { .name = "a core module that stays in guest code",
      .kind = Kind::Core,
      .nature = Nature::Busy,
      .requests = 2,
      .stops = 1 },
    { .name = "a core module nobody wakes",
      .kind = Kind::Core,
      .nature = Nature::Stuck,
      .requests = 2,
      .stops = 1 },
});

} // namespace

TEST_CASE("dap.GateWalk: whatever the order, every request is answered and the session ends", "[dap]")
{
    for (auto const& walk: Walks)
    {
        INFO(walk.name);
        auto walker = Walker { walk };
        auto const wrong = walker.run();
        INFO(wrong);
        CHECK(wrong.empty());
        CHECK(walker.states() > 100);
    }
}
