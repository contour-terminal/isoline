// SPDX-License-Identifier: Apache-2.0
//
// Steps of whole sessions on the real engine: the walks through the debug guests, as a client of the protocol
// takes them, and what may come between.
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/dap/Debuggee.hpp>
#include <isoline/dap/Limits.hpp>
#include <isoline/dap/Protocol.hpp>
#include <isoline/dap/Session.hpp>
#include <isoline/dap/detail/EngineHandlers.hpp>
#include <isoline/dap/detail/Requests.hpp>
#include <isoline/dap/detail/SessionLogic.hpp>
#include <isoline/dap/testing/BreakpointsRequest.hpp>
#include <isoline/dap/testing/Editor.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/json/Value.hpp>
#include <isoline/json/Writer.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/testing/LiveGuest.hpp>
#include <isoline/symbols/testing/MadeUp.hpp>
#include <isoline/symbols/testing/SourceText.hpp>
#include <isoline/symbols/testing/TestModule.hpp>
#include <isoline/symbols/testing/Walks.hpp>

using namespace isoline::dap;
using isoline::dap::testing::atFunctions;
using isoline::dap::testing::atLine;
using isoline::dap::testing::BreakpointsRequest;
using isoline::dap::testing::Editor;
using isoline::dap::testing::isSuccess;
using isoline::dap::testing::stopAt;
using isoline::dap::testing::textAt;
using isoline::dap::testing::threadOne;
using isoline::debug::ResumeKind;
using isoline::symbols::testing::StartPlaces;
using isoline::symbols::testing::Walk;
using isoline::symbols::testing::walks;
namespace json = isoline::json;

namespace
{

using Texts = std::vector<std::string>;

/// The request for a step.
struct StepRequest
{
    ResumeKind kind;          ///< The step.
    std::string_view command; ///< Its command.
};

constexpr auto StepRequests = std::to_array<StepRequest>({
    { .kind = ResumeKind::StepIn, .command = "stepIn" },
    { .kind = ResumeKind::StepOver, .command = "next" },
    { .kind = ResumeKind::StepOut, .command = "stepOut" },
});

/// The walks that a client can take: one that sets a breakpoint at a line gets the places of the line, and no
/// others (StartPlaces::EveryPiece).
[[nodiscard]] std::vector<Walk> walksOfAClient()
{
    auto result = walks();
    std::erase_if(result, [](Walk const& walk) { return walk.start.places != StartPlaces::First; });
    return result;
}

/// The request that stops the guest where a walk begins, and the one that takes that back.
[[nodiscard]] BreakpointsRequest beginOf(Walk const& walk)
{
    return walk.start.function.empty() ? atLine(walk.source, walk.start.line)
                                       : atFunctions({ walk.start.function });
}
[[nodiscard]] BreakpointsRequest nothingFor(Walk const& walk)
{
    return walk.start.function.empty() ? atLine(walk.source, "") : atFunctions({});
}

/// What a person sees at a stop: how many frames there are, the innermost function and its line.
/// @param stack The body of the answer to `stackTrace`.
[[nodiscard]] std::string seenOf(json::Value const& stack)
{
    auto const* const frames = stack["stackFrames"].asArray();
    REQUIRE(frames != nullptr);
    REQUIRE(!frames->empty());
    auto const& frame = frames->front();
    auto const name = textAt(frame, { "name" });
    constexpr auto Nameless = std::string_view { "(anonymous namespace)::" };
    auto shown = isoline::symbols::LogicalFrame {};
    if (!frame["source"].isNull())
        shown.position = isoline::symbols::SourcePosition {
            .path = textAt(frame, { "source", "path" }),
            .line = static_cast<uint32_t>(frame["line"].asInteger().value_or(0)),
        };
    return std::format("{} {}: {}",
                       stack["totalFrames"].asInteger().value_or(-1),
                       std::string_view { name }.substr(name.starts_with(Nameless) ? Nameless.size() : 0),
                       isoline::symbols::testing::lineOf(shown));
}

[[nodiscard]] std::string seenIn(Editor& editor)
{
    auto const answer = editor.ask("stackTrace", threadOne());
    return seenOf(answer["body"]);
}

/// What the client does while a step runs.
enum class Meanwhile : uint8_t
{
    Nothing,
    SetsBreakpoints, ///< It changes the breakpoints of a file, for which the session parks the guest.
};

/// Takes a walk.
/// @return What a person sees at each stop.
[[nodiscard]] Texts walked(Walk const& walk, Meanwhile meanwhile)
{
    auto editor = Editor {};
    stopAt(editor, std::format("{}.wasm", walk.guest), beginOf(walk));
    // What stops the guest from here on are the steps.
    auto const none = nothingFor(walk);
    CHECK(isSuccess(editor.ask(none.command, none.arguments)));
    auto seen = Texts { seenIn(editor) };
    for (auto const kind: walk.steps)
    {
        auto const row = std::ranges::find(StepRequests, kind, &StepRequest::kind);
        auto const step = editor.send(row->command, threadOne());
        if (meanwhile == Meanwhile::SetsBreakpoints)
        {
            auto const source = json::Object { { "path", "/elsewhere.c" } };
            static_cast<void>(editor.ask("setBreakpoints", json::Object { { "source", source } }));
        }
        CHECK(isSuccess(editor.response(step)));
        CHECK(textAt(editor.event("stopped"), { "reason" }) == "step");
        seen.push_back(seenIn(editor));
    }
    CHECK(isSuccess(editor.ask("disconnect")));
    CHECK(editor.join() == SessionEnd::Disconnected);
    return seen;
}

/// Whether the person continues in the middle of a walk.
enum class Continued : uint8_t
{
    No,
    BehindTheFirstStep, ///< While the first step runs.
};

/// The handlers of a session over a debug guest without the session: whatever stops the guest answers a
/// request to pause too, as if the session parked it at every instruction.
class ParkedEverywhere final: public detail::IGuestAccess, public detail::IRequestWatch, private IDebuggee
{
  public:
    explicit ParkedEverywhere(Walk const& walk, Continued continued = Continued::No):
        _walk { &walk },
        _continued { continued },
        _guest { walk.guest },
        _modules { ModuleEntry { .name = "guest", .module = _guest.module() } },
        _handlers { *this, _guest.debugger(), *this, *this, Limits {}, countingFrom1(), {} }
    {
        CHECK(_handlers.introduction().size() == 1);
        _guest.onStopped = [this](isoline::debug::PausedGuest& guest) {
            return onStop(guest);
        };
        set(beginOf(walk));
    }

    /// Takes the walk.
    /// @return What a person sees at each stop.
    [[nodiscard]] Texts walked()
    {
        CHECK(_guest.run() > 0);
        return _seen;
    }

    /// How the guest went on from the stop of a step the person had continued from.
    [[nodiscard]] std::optional<ResumeKind> dropped() const noexcept { return _dropped; }

    // detail::IGuestAccess.
    [[nodiscard]] bool isCancelled(int64_t /*seq*/) override { return false; }
    [[nodiscard]] bool isClientGone() override { return false; }
    [[nodiscard]] isoline::debug::PausedGuest* pausedGuest() override { return _paused; }

  private:
    /// A client that has every feature, and so counts lines and columns from 1.
    [[nodiscard]] static ClientFeatures countingFrom1() noexcept
    {
        auto features = ClientFeatures {};
        features.fill(Support::Yes);
        return features;
    }

    [[nodiscard]] std::span<ModuleEntry const> modules() const noexcept override { return _modules; }
    [[nodiscard]] GuestEnd run(IGuestGate& /*gate*/) override { return {}; }
    void wake() noexcept override {}
    void end() noexcept override {}
    [[nodiscard]] std::vector<ThreadEntry> threads() const override
    {
        return { { .id = 1, .name = "main" } };
    }
    [[nodiscard]] std::string trapText() const override { return {}; }

    /// Has the handlers set breakpoints.
    void set(BreakpointsRequest const& request)
    {
        auto const* const command = findCommand(request.command);
        REQUIRE(command != nullptr);
        CHECK(_handlers.answer(command->command, { .arguments = request.arguments }).body.has_value());
    }

    [[nodiscard]] isoline::debug::Resume onStop(isoline::debug::PausedGuest& guest)
    {
        // A pause may be asked for yet.
        if (_seen.size() > _walk->steps.size())
            return {};
        if (_dropped.has_value())
            return {};
        _paused = &guest;
        if (_continued == Continued::BehindTheFirstStep && guest.reason() == isoline::debug::StopReason::Step)
        {
            _handlers.continued();
            auto const verdict = _handlers.decide(guest.reason()).verdict;
            // Nothing may be thrown here. A stop to show is as good as any wrong answer.
            auto const* const resume = std::get_if<isoline::debug::Resume>(&verdict);
            _dropped = resume != nullptr ? resume->kind : ResumeKind::Proceed;
            return {};
        }
        auto resume = guest.reason() == isoline::debug::StopReason::Pause
                          ? isoline::debug::Resume { .kind = ResumeKind::Proceed }
                          : answered(_handlers.decide(guest.reason()).verdict);
        if (_seen.size() <= _walk->steps.size())
            _guest.debugger().requestPause();
        return resume;
    }

    /// Does what a session and a client do, until the guest goes on.
    [[nodiscard]] isoline::debug::Resume answered(detail::StopVerdict verdict)
    {
        while (std::holds_alternative<detail::ShownStop>(verdict))
        {
            auto const stack = _handlers.answer(Command::StackTrace, { .arguments = threadOne() });
            // What stops the guest from here on are the steps.
            if (_seen.empty())
                set(nothingFor(*_walk));
            _seen.push_back(seenOf(stack.body.value()));
            if (_seen.size() > _walk->steps.size())
                return {};
            auto const kind = _walk->steps[_seen.size() - 1];
            auto const row = std::ranges::find(StepRequests, kind, &StepRequest::kind);
            auto const* const command = findCommand(row->command);
            REQUIRE(command != nullptr);
            auto step = _handlers.answer(command->command, { .arguments = threadOne() });
            REQUIRE(step.next.has_value());
            verdict = *std::move(step.next);
            _handlers.resumed();
        }
        return std::get<isoline::debug::Resume>(std::move(verdict));
    }

    Walk const* _walk;
    Continued _continued;
    std::optional<ResumeKind> _dropped {};
    isoline::symbols::testing::LiveGuest _guest;
    std::vector<ModuleEntry> _modules;
    detail::EngineHandlers _handlers;
    isoline::debug::PausedGuest* _paused = nullptr;
    Texts _seen {};
};

/// Asks for steps and stacks.
/// @return What comes back: a frame of a stack is a line, and so is a stop.
[[nodiscard]] Texts transcript(Editor& editor, std::vector<std::string_view> const& commands)
{
    auto lines = Texts {};
    for (auto const command: commands)
    {
        auto const answer = editor.ask(command, threadOne());
        CHECK(isSuccess(answer));
        if (auto const* const frames = answer["body"]["stackFrames"].asArray(); frames != nullptr)
            for (auto const& frame: *frames)
                lines.push_back(json::write(frame));
        else
            lines.push_back(std::format("{}: {}", command, json::write(editor.event("stopped"))));
    }
    return lines;
}

/// A line of a transcript: a frame of the first module.
/// @param where Its id, name, line and column.
/// @param path Its file.
/// @param address Its instruction.
[[nodiscard]] std::string frameText(std::string_view where, std::string_view path, std::string_view address)
{
    return std::format(R"({{{},"source":{{"name":"{}","path":"{}"}},"moduleId":1,)"
                       R"("instructionPointerReference":"{}"}})",
                       where,
                       path.substr(path.rfind('/') + 1),
                       path,
                       address);
}

/// A line of a transcript: the stop that a step ends with.
[[nodiscard]] std::string stopText(std::string_view command)
{
    return std::format(R"({}: {{"reason":"step","threadId":1,"allThreadsStopped":true}})", command);
}

/// The arguments of a step by instructions.
[[nodiscard]] json::Object byInstruction()
{
    return { { "threadId", 1 }, { "granularity", "instruction" } };
}

/// A step's answer, and the reason of the stop it brought.
[[nodiscard]] std::string stepped(Editor& editor,
                                  std::string_view command,
                                  json::Object arguments = threadOne())
{
    auto const answer = editor.ask(command, std::move(arguments));
    CHECK(isSuccess(answer));
    return textAt(editor.event("stopped"), { "reason" });
}

/// The first frame of the paused guest.
[[nodiscard]] json::Value firstFrame(Editor& editor)
{
    auto const answer = editor.ask("stackTrace", json::Object { { "threadId", 1 }, { "levels", 1 } });
    auto const* const frames = answer["body"]["stackFrames"].asArray();
    REQUIRE(frames != nullptr);
    REQUIRE(frames->size() == 1);
    return frames->front();
}

/// A frame's line.
[[nodiscard]] int64_t lineOf(json::Value const& frame)
{
    return frame["line"].asInteger().value_or(-1);
}

/// Waits for the program's end.
/// @return Its exit code.
[[nodiscard]] int64_t exitCode(Editor& editor)
{
    auto const exited = editor.event("exited");
    return exited["exitCode"].asInteger().value_or(-1);
}

} // namespace

TEST_CASE("dap.Steps: a person sees the same as the step driver shows, line by line", "[dap]")
{
    for (auto const& walk: walksOfAClient())
        DYNAMIC_SECTION(walk.name)
        {
            CHECK(walked(walk, Meanwhile::Nothing) == walk.seen);
        }
}

TEST_CASE("dap.Steps: breakpoints that are set right behind the request for a step do not change it", "[dap]")
{
    // The steps are short: most of these are served at the stop. Those that come while a step runs are the
    // next case's, and that of `works.wat`.
    for (auto const& walk: walksOfAClient())
        DYNAMIC_SECTION(walk.name)
        {
            CHECK(walked(walk, Meanwhile::SetsBreakpoints) == walk.seen);
        }
}

TEST_CASE("dap.Steps: a park of the session at every instruction ends no step", "[dap]")
{
    for (auto const& walk: walksOfAClient())
        DYNAMIC_SECTION(walk.name)
        {
            CHECK(ParkedEverywhere { walk }.walked() == walk.seen);
        }
}

TEST_CASE("dap.Steps: into an inlined call and out of it, word for word", "[dap]")
{
    auto editor = Editor {};
    stopAt(editor, "inlined-o2-v5.wasm", atFunctions({ "outer" }));
    // The step in runs nothing: the address stays, and there is one frame more.
    CHECK(
        transcript(editor, { "stackTrace", "stepIn", "stackTrace", "next", "stackTrace", "stepOut" })
        == Texts {
            frameText(R"("id":1,"name":"outer","line":64,"column":23)", "/guest/inlined.cpp", "0x1000000a0"),
            frameText(R"("id":2,"name":"run","line":156,"column":9)", "/guest/inlined.cpp", "0x10000022e"),
            stopText("stepIn"),
            frameText(R"("id":3,"name":"(anonymous namespace)::middle","line":41,"column":23)",
                      "/guest/inlined.cpp",
                      "0x1000000a0"),
            frameText(R"("id":4,"name":"outer","line":64,"column":23)", "/guest/inlined.cpp", "0x1000000a0"),
            frameText(R"("id":5,"name":"run","line":156,"column":9)", "/guest/inlined.cpp", "0x10000022e"),
            stopText("next"),
            frameText(R"("id":6,"name":"(anonymous namespace)::middle","line":42,"column":10)",
                      "/guest/inlined.cpp",
                      "0x1000000bc"),
            frameText(R"("id":7,"name":"outer","line":64,"column":23)", "/guest/inlined.cpp", "0x1000000bc"),
            frameText(R"("id":8,"name":"run","line":156,"column":9)", "/guest/inlined.cpp", "0x10000022e"),
            stopText("stepOut") });
}

TEST_CASE("dap.Steps: into a function and out of it, word for word", "[dap]")
{
    auto editor = Editor {};
    stopAt(editor, "shapes-o0-v4.wasm", atFunctions({ "calls" }));
    CHECK(transcript(editor, { "stackTrace", "next", "stepIn", "stackTrace", "stepOut" })
          == Texts {
              frameText(R"("id":1,"name":"(anonymous namespace)::calls","line":221,"column":21)",
                        "/guest/shapes.cpp",
                        "0x100000c63"),
              frameText(R"("id":2,"name":"run","line":383,"column":19)", "/guest/shapes.cpp", "0x1000002d0"),
              stopText("next"),
              stopText("stepIn"),
              frameText(R"("id":3,"name":"(anonymous namespace)::Built::Built","line":207,"column":40)",
                        "/guest/shapes.cpp",
                        "0x100000f16"),
              frameText(R"("id":4,"name":"(anonymous namespace)::calls","line":223,"column":11)",
                        "/guest/shapes.cpp",
                        "0x100000c77"),
              frameText(R"("id":5,"name":"run","line":383,"column":19)", "/guest/shapes.cpp", "0x1000002d0"),
              stopText("stepOut") });
}

TEST_CASE("dap.Steps: a step of one instruction stays on the line, by each of its commands", "[dap]")
{
    auto editor = Editor {};
    stopAt(editor, "shapes-o0-v4.wasm", atFunctions({ "sumOf" }));
    auto const before = firstFrame(editor);
    for (auto const command: { "next", "stepIn" })
    {
        auto const from = firstFrame(editor);
        CHECK(stepped(editor, command, byInstruction()) == "step");
        auto const to = firstFrame(editor);
        CHECK(to["line"] == before["line"]);
        CHECK(textAt(to, { "instructionPointerReference" })
              != textAt(from, { "instructionPointerReference" }));
    }
    CHECK(stepped(editor, "stepOut", byInstruction()) == "step");
    CHECK(textAt(firstFrame(editor), { "name" }).ends_with("calls"));
    // The other granularities are lines.
    for (auto const* const granularity: { "statement", "line" })
    {
        auto const line = lineOf(firstFrame(editor));
        CHECK(stepped(editor, "next", { { "threadId", 1 }, { "granularity", granularity } }) == "step");
        CHECK(lineOf(firstFrame(editor)) != line);
    }
}

TEST_CASE("dap.Steps: a step that cannot be is refused, and the stop stays with its references", "[dap]")
{
    auto editor = Editor {};
    stopAt(editor, "inlined-o2-v5.wasm", atFunctions({ "outer" }));
    auto const before = firstFrame(editor);
    CHECK(textAt(editor.ask("next", json::Object { { "threadId", 2 } }), { "body", "error", "format" })
          == "there is no thread 2");
    CHECK(textAt(editor.ask("next", json::Object { { "threadId", 1 }, { "granularity", "file" } }),
                 { "body", "error", "format" })
          == "there is no granularity `file`");
    CHECK(textAt(editor.ask("stackTrace", json::Object { { "threadId", 2 } }), { "message" })
          == "there is no thread 2");
    CHECK(firstFrame(editor) == before);
    CHECK(!editor.hasEvent("stopped"));
}

TEST_CASE("dap.Steps: a breakpoint within a step ends it", "[dap]")
{
    auto editor = Editor {};
    stopAt(editor, "shapes-o0-v4.wasm", atFunctions({ "calls", "sumOf" }));
    auto const caller = textAt(firstFrame(editor), { "name" });
    auto reason = std::string {};
    // The lines of `calls` before the one that calls the function.
    for (auto const step: std::views::iota(0, 20))
        if (step == 0 || reason == "step")
            reason = stepped(editor, "next");
    CHECK(reason == "function breakpoint");
    CHECK(textAt(firstFrame(editor), { "name" }).ends_with("sumOf"));
    // The step is of the function it stopped in, not the one before.
    CHECK(stepped(editor, "next") == "step");
    CHECK(textAt(firstFrame(editor), { "name" }).ends_with("sumOf"));
    CHECK(stepped(editor, "stepOut") == "step");
    CHECK(textAt(firstFrame(editor), { "name" }) == caller);
}

TEST_CASE("dap.Steps: a trap within a step is shown, or passed as the filter says, and the program ends",
          "[dap]")
{
    for (auto const stops: { true, false })
        DYNAMIC_SECTION((stops ? "shown" : "passed"))
        {
            auto editor = Editor {};
            editor.launch("traps.wat", { { "stopOnEntry", true } });
            auto const filters = stops ? json::Array { json::Value { "trap" } } : json::Array {};
            CHECK(isSuccess(editor.ask("setExceptionBreakpoints",
                                       json::Object { { "filters", json::Value { filters } } })));
            CHECK(isSuccess(editor.ask("configurationDone")));
            CHECK(textAt(editor.event("stopped"), { "reason" }) == "entry");
            CHECK(isSuccess(editor.ask("next", threadOne())));
            if (stops)
            {
                CHECK(textAt(editor.event("stopped"), { "reason" }) == "exception");
                CHECK(isSuccess(editor.ask("next", threadOne())));
            }
            CHECK(exitCode(editor) == 134);
            CHECK(!editor.hasEvent("stopped"));
        }
}

TEST_CASE("dap.Steps: a step goes on over a call that suspends the thread of a component", "[dap]")
{
    for (auto const command: { "next", "stepIn" })
    {
        INFO(command);
        auto editor = Editor {};
        editor.run("yields", { { "stopOnEntry", true } });
        CHECK(textAt(editor.event("stopped"), { "reason" }) == "entry");
        auto places = Texts {};
        for ([[maybe_unused]] auto const step: std::views::iota(0, 9))
        {
            CHECK(stepped(editor, command, byInstruction()) == "step");
            auto const frame = firstFrame(editor);
            CHECK(textAt(frame, { "name" }) == "yields");
            places.push_back(textAt(frame, { "instructionPointerReference" }));
        }
        // The loop's three instructions, round and round.
        CHECK(std::ranges::equal(places | std::views::drop(3), places | std::views::take(6)));
        CHECK(places[0] != places[1]);
        CHECK(places[1] != places[2]);
        CHECK(isSuccess(editor.ask("disconnect")));
        CHECK(editor.join() == SessionEnd::Disconnected);
        CHECK(!editor.hasEvent("stopped"));
    }
}

TEST_CASE("dap.Steps: a step that the person has continued from stops nothing", "[dap]")
{
    auto const all = walksOfAClient();
    auto const walk =
        std::ranges::find(all, std::string_view { "overInlinedCallsWithoutOptimisation" }, &Walk::name);
    REQUIRE(walk != all.end());
    // It may be continued while the guest waits for the host in the middle of a step, which the engine keeps.
    auto handlers = ParkedEverywhere { *walk, Continued::BehindTheFirstStep };
    CHECK(handlers.walked() == Texts { walk->seen.front() });
    CHECK(handlers.dropped() == ResumeKind::Continue);
}

TEST_CASE("dap.Steps: a pause ends a step, and no later stop is of it", "[dap]")
{
    auto editor = Editor {};
    editor.run("works.wat", { { "stopOnEntry", true } });
    CHECK(textAt(editor.event("stopped"), { "reason" }) == "entry");
    CHECK(isSuccess(editor.ask("next", threadOne())));
    CHECK(isSuccess(editor.ask("pause", threadOne())));
    CHECK(textAt(editor.event("stopped"), { "reason" }) == "pause");
    CHECK(isSuccess(editor.ask("continue", threadOne())));
    editor.finishWork();
    CHECK(exitCode(editor) == 0);
    CHECK(!editor.hasEvent("stopped"));
}

TEST_CASE("dap.Steps: a long step in which breakpoints are set ends behind its call", "[dap]")
{
    auto editor = Editor {};
    editor.run("works.wat", { { "stopOnEntry", true } });
    static_cast<void>(editor.event("stopped"));
    auto const before = textAt(firstFrame(editor), { "instructionPointerReference" });
    CHECK(isSuccess(editor.ask("next", threadOne())));
    // The answer comes from a park in the function that works.
    static_cast<void>(
        editor.ask("setBreakpoints", json::Object { { "source", json::Object { { "path", "/a.c" } } } }));
    CHECK(!editor.hasEvent("stopped"));
    editor.finishWork();
    CHECK(textAt(editor.event("stopped"), { "reason" }) == "step");
    auto const after = firstFrame(editor);
    CHECK(textAt(after, { "name" }) == "run");
    CHECK(textAt(after, { "instructionPointerReference" }) != before);
}

TEST_CASE("dap.Steps: a step that finds no line in its turns is shown, and says so", "[dap]")
{
    auto editor = Editor { Editor::Options { .limits = Limits { .stepTurns = 0 } } };
    // Before the function comes what adjusts its `this`, which is of no line.
    stopAt(editor, "shapes-o0-v4.wasm", atLine("shapes.cpp", "animal.noise() == 1106"));
    CHECK(isSuccess(editor.ask("stepIn", threadOne())));
    auto const stop = editor.event("stopped");
    CHECK(textAt(stop, { "reason" }) == "step");
    CHECK(textAt(stop, { "description" }) == "The step came to no line of the source");
    // Of the next stop it says nothing.
    CHECK(isSuccess(editor.ask("stepIn", byInstruction())));
    CHECK(textAt(editor.event("stopped"), { "description" }) == "?");
}

TEST_CASE("dap.Steps: a position is counted as the client counts, and its file where the client has it",
          "[dap]")
{
    auto editor = Editor {};
    CHECK(isSuccess(editor.ask("initialize",
                               json::Object { { "adapterID", "isoline" },
                                              { "linesStartAt1", false },
                                              { "columnsStartAt1", false } })));
    static_cast<void>(
        editor.send("launch",
                    json::Object { { "program", "shapes-o0-v4.wasm" },
                                   { "sourceMap", json::Object { { "/guest", "/home/me/shapes" } } } }));
    static_cast<void>(editor.event("initialized"));
    auto const request = atFunctions({ "calls" });
    CHECK(isSuccess(editor.ask(request.command, request.arguments)));
    CHECK(isSuccess(editor.ask("configurationDone")));
    static_cast<void>(editor.event("stopped"));
    CHECK(json::write(firstFrame(editor))
          == frameText(R"("id":1,"name":"(anonymous namespace)::calls","line":220,"column":20)",
                       "/home/me/shapes/shapes.cpp",
                       "0x100000c63"));
}
