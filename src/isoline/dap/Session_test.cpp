// SPDX-License-Identifier: Apache-2.0
//
// Whole sessions on the real engine and with real threads: a client in this process, and the guests of
// testing/Programs.cpp. While the guest is parked or ended, the order of messages is one; else a test waits
// for the message it expects, whatever comes between.
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <ranges>
#include <semaphore>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/dap/Address.hpp>
#include <isoline/dap/ByteStream.hpp>
#include <isoline/dap/Session.hpp>
#include <isoline/dap/testing/Editor.hpp>
#include <isoline/dap/testing/Programs.hpp>
#include <isoline/json/Value.hpp>
#include <isoline/json/Writer.hpp>
#include <isoline/testing/JoiningThread.hpp>

using namespace isoline::dap;
using isoline::dap::testing::Editor;
using isoline::dap::testing::isSuccess;
using isoline::dap::testing::textAt;
using isoline::dap::testing::threadOne;
namespace json = isoline::json;

namespace
{

/// The frames of a thread of the paused guest, each as its name.
std::vector<std::string> frameNames(Editor& editor, int64_t thread = 1)
{
    auto const answer = editor.ask("stackTrace", json::Object { { "threadId", thread } });
    auto names = std::vector<std::string> {};
    auto const* const frames = answer["body"]["stackFrames"].asArray();
    REQUIRE(frames != nullptr);
    for (auto const& frame: *frames)
        names.push_back(textAt(frame, { "name" }));
    return names;
}

/// The threads there are, each as its number and its name.
std::vector<std::string> threadNames(Editor& editor)
{
    auto const answer = editor.ask("threads");
    auto names = std::vector<std::string> {};
    auto const* const threads = answer["body"]["threads"].asArray();
    REQUIRE(threads != nullptr);
    for (auto const& thread: *threads)
        names.push_back(
            std::format("{} {}", thread["id"].asInteger().value_or(0), textAt(thread, { "name" })));
    return names;
}

/// The frame called @p name of a thread: its id; 0 where there is none.
int64_t frameCalled(Editor& editor, int64_t thread, std::string_view name)
{
    auto const answer = editor.ask("stackTrace", json::Object { { "threadId", thread } });
    auto const* const frames = answer["body"]["stackFrames"].asArray();
    REQUIRE(frames != nullptr);
    for (auto const& frame: *frames)
        if (textAt(frame, { "name" }) == name)
            return frame["id"].asInteger().value_or(0);
    return 0;
}

/// What an expression is in a frame, or why it is not.
std::string evaluated(Editor& editor, int64_t frame, std::string_view expression)
{
    auto const answer =
        editor.ask("evaluate", json::Object { { "expression", expression }, { "frameId", frame } });
    return isSuccess(answer) ? textAt(answer, { "body", "result" }) : textAt(answer, { "message" });
}

/// Has the guest stop at functions, and lets it run.
void runTo(Editor& editor, std::vector<std::string_view> const& functions)
{
    auto breakpoints = json::Array {};
    for (auto const name: functions)
        breakpoints.emplace_back(json::Object { { "name", name } });
    auto const set =
        editor.ask("setFunctionBreakpoints", json::Object { { "breakpoints", std::move(breakpoints) } });
    CHECK(isSuccess(set));
    CHECK(isSuccess(editor.ask("configurationDone")));
}

/// Why the guest stopped, once it has.
std::string stopReason(Editor& editor)
{
    return textAt(editor.event("stopped"), { "reason" });
}

/// Pauses the running program of @p editor until its newest frame is @p frame: it may be on its way there
/// yet.
void pauseIn(Editor& editor, std::string_view frame)
{
    while (true)
    {
        CHECK(isSuccess(editor.ask("pause", threadOne())));
        CHECK(stopReason(editor) == "pause");
        if (frameNames(editor).front() == frame)
            return;
        CHECK(isSuccess(editor.ask("continue", threadOne())));
    }
}

/// Waits for the program's end.
/// @return Its exit code.
int64_t exitCode(Editor& editor)
{
    auto const exited = editor.event("exited");
    static_cast<void>(editor.event("terminated"));
    return exited["exitCode"].asInteger().value_or(-1);
}

/// The ways a client ends a session.
enum class Leaving : uint8_t
{
    Terminate, ///< `terminate`, and `disconnect` once the program has ended.
    Disconnect,
    HangUp,
};

constexpr auto WaysToLeave = std::to_array({ Leaving::Terminate, Leaving::Disconnect, Leaving::HangUp });

/// Ends the session of @p editor, whose program runs or is stopped, and checks that it does end, and the
/// program with it, without another stop.
/// @param code The exit code it is told to have: 1, wherever it was, but for one that had trapped before.
void leave(Editor& editor, Leaving how, int64_t code = 1)
{
    switch (how)
    {
        case Leaving::Terminate:
            CHECK(isSuccess(editor.ask("terminate")));
            CHECK(exitCode(editor) == code);
            CHECK(isSuccess(editor.ask("disconnect")));
            CHECK(editor.join() == SessionEnd::Disconnected);
            break;
        case Leaving::Disconnect:
            CHECK(isSuccess(editor.ask("disconnect")));
            CHECK(exitCode(editor) == code);
            CHECK(editor.join() == SessionEnd::Disconnected);
            break;
        case Leaving::HangUp:
            editor.hangUp();
            CHECK(exitCode(editor) == code);
            CHECK(editor.join() == SessionEnd::StreamClosed);
            break;
    }
    CHECK(!editor.hasEvent("stopped"));
}

} // namespace

TEST_CASE("dap.Session: a core module runs from its launch to its end", "[dap]")
{
    auto editor = Editor {};
    auto const initialized = editor.ask("initialize", json::Object { { "adapterID", "isoline" } });
    CHECK(initialized["body"]["supportsConfigurationDoneRequest"].isTrue());
    auto const launch = editor.send(
        "launch", json::Object { { "program", "returns.wat" }, { "typo", 1 }, { "type", "isoline" } });
    CHECK(json::write(editor.event("module"))
          == R"({"reason":"new","module":{"id":1,"name":"returns.wat",)"
             R"("symbolStatus":"the module has no debug information"}})");
    editor.awaitOutput("console", "`typo`");
    static_cast<void>(editor.event("initialized"));
    CHECK(editor.rest().empty());

    CHECK(isSuccess(editor.ask("configurationDone")));
    CHECK(isSuccess(editor.response(launch)));
    CHECK(json::write(editor.event("process")) == R"({"name":"returns.wat","startMethod":"launch"})");
    editor.awaitOutput("stdout", "hi");
    CHECK(exitCode(editor) == 0);
    // It waits for the client all the same, and so does the program's thread, as whoever called run() takes
    // its return for the session's end.
    CHECK(isSuccess(editor.ask("threads")));
    CHECK(!editor.isRunOver());
    CHECK(isSuccess(editor.ask("disconnect")));
    CHECK(editor.rest().empty());
    CHECK(editor.join() == SessionEnd::Disconnected);
}

TEST_CASE("dap.Session: a program that does not load is told, and the session waits for the client", "[dap]")
{
    for (auto const& [program, text]:
         { std::pair { "none.wat", "there is no program `none.wat`" },
           std::pair { "throws in load", "the launcher threw" },
           std::pair { "throws a number in load", "it failed for a reason it does not name" } })
    {
        auto editor = Editor {};
        static_cast<void>(editor.ask("initialize", json::Object { { "adapterID", "isoline" } }));
        auto const refused = editor.ask("launch", json::Object { { "program", program } });
        CHECK(textAt(refused, { "message" }) == text);
        static_cast<void>(editor.event("terminated"));
        CHECK(isSuccess(editor.ask("disconnect")));
        CHECK(editor.join() == SessionEnd::Disconnected);
    }
}

TEST_CASE("dap.Session: a program whose running fails by an exception ends, and says why", "[dap]")
{
    for (auto const& [program, text]:
         { std::pair { "nothing-to-run.wat", "there is no `run`" },
           std::pair { "throws a number", "it failed for a reason it does not name" } })
    {
        auto editor = Editor {};
        editor.run(program);
        editor.awaitOutput("stderr", text);
        CHECK(exitCode(editor) == 1);
    }
}

TEST_CASE("dap.Session: a stream that throws ends the session on every thread, and is told to its own",
          "[dap]")
{
    /// Reads what it was given, and then throws; or throws as it is written to.
    struct ThrowingStream final: IByteStream
    {
        explicit ThrowingStream(std::string sent): text { std::move(sent) } {}

        [[nodiscard]] std::expected<std::size_t, StreamError> read(std::span<std::byte> into) override
        {
            if (text.empty())
                throw std::runtime_error { "read" };
            auto const count = std::min(into.size(), text.size());
            std::ranges::copy(std::as_bytes(std::span { text }.first(count)), into.begin());
            text.erase(0, count);
            return count;
        }
        [[nodiscard]] std::expected<void, StreamError> write(std::span<std::byte const> /*from*/) override
        {
            throw std::runtime_error { "write" };
        }
        void close() noexcept override {}

        std::string text;
    };
    auto const messageOf = [](auto const& job) -> std::string {
        try
        {
            job();
        }
        catch (std::runtime_error const& failure)
        {
            return failure.what();
        }
        return "none";
    };
    auto const body =
        std::string { R"({"seq":1,"type":"request","command":"initialize","arguments":{"adapterID":"x"}})" };
    for (auto const& [sent, served]:
         { std::pair { std::string {}, "none" },
           std::pair { std::format("Content-Length: {}\r\n\r\n{}", body.size(), body), "write" } })
    {
        auto stream = ThrowingStream { sent };
        auto launcher = isoline::dap::testing::ProgramLauncher {};
        auto clock = SteadyWaitClock {};
        auto session = Session { stream, launcher, clock };
        auto read = std::string {};
        auto serve = std::string {};
        auto end = SessionEnd::Disconnected;
        {
            auto const guest = isoline::testing::JoiningThread { [&] { end = session.run().end; } };
            auto const server =
                isoline::testing::JoiningThread { [&] { serve = messageOf([&] { session.serve(); }); } };
            read = messageOf([&] { session.read(); });
        }
        CHECK(read == "read");
        CHECK(serve == served);
        CHECK(end == SessionEnd::StreamFailed);
    }
}

TEST_CASE("dap.Session: a loop is paused, shows its frames, goes on and is paused again", "[dap]")
{
    auto editor = Editor {};
    editor.run("loops.wat");
    CHECK(json::write(editor.ask("threads")).contains(R"("threads":[{"id":1,"name":"main"}])"));
    CHECK(isSuccess(editor.ask("pause", threadOne())));
    CHECK(json::write(editor.event("stopped"))
          == R"({"reason":"pause","threadId":1,"allThreadsStopped":true})");
    CHECK(isSuccess(editor.ask("continue", threadOne())));
    pauseIn(editor, "spin");

    auto const trace = editor.ask("stackTrace", threadOne());
    auto const* const frames = trace["body"]["stackFrames"].asArray();
    REQUIRE(frames != nullptr);
    REQUIRE(frames->size() == 2);
    CHECK(trace["body"]["totalFrames"].asInteger() == 2);
    auto const& inner = frames->front();
    CHECK(textAt(inner, { "name" }) == "spin");
    CHECK(textAt(inner, { "presentationHint" }) == "subtle");
    CHECK(textAt(inner, { "instructionPointerReference" }).starts_with("0x1000000"));
    CHECK(inner["moduleId"].asInteger() == 1);
    CHECK(textAt(frames->back(), { "name" }) == "run");

    // A page has the same frames, by the same ids.
    auto const page =
        editor.ask("stackTrace", json::Object { { "threadId", 1 }, { "startFrame", 1 }, { "levels", 1 } });
    auto const* const second = page["body"]["stackFrames"].asArray();
    REQUIRE(second != nullptr);
    CHECK(*second == json::Array { frames->back() });
    CHECK(page["body"]["totalFrames"].asInteger() == 2);
    auto const past =
        editor.ask("stackTrace", json::Object { { "threadId", 1 }, { "startFrame", 7 }, { "levels", -1 } });
    CHECK(past["body"]["stackFrames"].asArray()->empty());

    CHECK(isSuccess(editor.ask("continue", threadOne())));
    auto const refused = editor.ask("stackTrace", threadOne());
    CHECK(textAt(refused, { "message" }) == "notStopped");
    CHECK(isSuccess(editor.ask("pause", threadOne())));
    CHECK(stopReason(editor) == "pause");
    // The frames of another stop have other ids.
    auto const again = editor.ask("stackTrace", threadOne());
    CHECK(again["body"]["stackFrames"].asArray()->front()["id"].asInteger().value()
          > frames->back()["id"].asInteger().value());
    leave(editor, Leaving::Terminate);
}

TEST_CASE("dap.Session: no answer has more frames than the limit", "[dap]")
{
    auto editor = Editor { { .limits = { .framesOfAnswer = 1 } } };
    editor.run("loops.wat");
    pauseIn(editor, "spin");
    auto const trace = editor.ask("stackTrace", threadOne());
    CHECK(trace["body"]["stackFrames"].asArray()->size() == 1);
    CHECK(trace["body"]["totalFrames"].asInteger() == 2);
}

TEST_CASE("dap.Session: a trap is a stop, and then the program's end", "[dap]")
{
    auto editor = Editor {};
    editor.run("traps.wat");
    CHECK(json::write(editor.event("stopped"))
          == R"({"reason":"exception","threadId":1,"allThreadsStopped":true,"text":"unreachable"})");
    CHECK(frameNames(editor) == std::vector<std::string> { "inner", "run" });
    CHECK(isSuccess(editor.ask("continue", threadOne())));
    editor.awaitOutput("stderr", "unreachable");
    CHECK(exitCode(editor) == 134);
}

TEST_CASE("dap.Session: a trap nobody asked for, and any without debugging, is no stop", "[dap]")
{
    auto editor = Editor {};
    editor.launch("traps.wat");
    CHECK(isSuccess(editor.ask("setExceptionBreakpoints", json::Object { { "filters", json::Array {} } })));
    CHECK(isSuccess(editor.ask("configurationDone")));
    CHECK(exitCode(editor) == 134);
    CHECK(!editor.hasEvent("stopped"));

    auto plain = Editor {};
    plain.run("traps.wat", { { "noDebug", true }, { "stopOnEntry", true } });
    CHECK(exitCode(plain) == 134);
    CHECK(!plain.hasEvent("stopped"));
}

TEST_CASE("dap.Session: a throw is a stop where it is asked for, and passing it on is none", "[dap]")
{
    auto editor = Editor {};
    editor.launch("throws.wat");
    CHECK(isSuccess(editor.ask("setExceptionBreakpoints",
                               json::Object { { "filters", json::Array { "throw", "trap" } } })));
    CHECK(isSuccess(editor.ask("configurationDone")));
    auto const stop = editor.event("stopped");
    CHECK(textAt(stop, { "reason" }) == "exception");
    CHECK(textAt(stop, { "text" }) == "an exception is thrown: tag[0]");
    CHECK(frameNames(editor).front() == "clean-up");
    CHECK(isSuccess(editor.ask("continue", threadOne())));
    CHECK(exitCode(editor) == 0);
    CHECK(!editor.hasEvent("stopped"));

    auto unasked = Editor {};
    unasked.run("throws.wat");
    CHECK(exitCode(unasked) == 0);
    CHECK(!unasked.hasEvent("stopped"));
}

TEST_CASE("dap.Session: what is thrown is told by the tag's export and its values", "[dap]")
{
    auto editor = Editor {};
    editor.launch("throws-values.wat");
    CHECK(isSuccess(
        editor.ask("setExceptionBreakpoints", json::Object { { "filters", json::Array { "throw" } } })));
    CHECK(isSuccess(editor.ask("configurationDone")));
    CHECK(textAt(editor.event("stopped"), { "text" }) == "an exception is thrown: tag[0]");
    CHECK(isSuccess(editor.ask("continue", threadOne())));
    auto const stop = editor.event("stopped");
    CHECK(textAt(stop, { "text" }).starts_with("an exception is thrown: refused"));
    auto const told = editor.ask("exceptionInfo", threadOne());
    CHECK(textAt(told, { "body", "description" })
          == "an exception is thrown: refused (null, a reference, an exception)");
}

TEST_CASE("dap.Session: the first instruction is a stop where it is asked for, in a start function too",
          "[dap]")
{
    auto editor = Editor {};
    editor.run("starts.wat", { { "stopOnEntry", true } });
    CHECK(stopReason(editor) == "entry");
    CHECK(frameNames(editor) == std::vector<std::string> { "start" });
    CHECK(isSuccess(editor.ask("continue", threadOne())));
    CHECK(isSuccess(editor.ask("pause", threadOne())));
    CHECK(stopReason(editor) == "pause");
    leave(editor, Leaving::Disconnect);
}

TEST_CASE("dap.Session: a host function that calls the guest is a frame of its own", "[dap]")
{
    auto editor = Editor {};
    editor.run("calls-back.wat");
    static_cast<void>(editor.event("stopped"));
    CHECK(frameNames(editor) == std::vector<std::string> { "func[2]", "[host]", "func[1]" });
}

TEST_CASE("dap.Session: a frame of a module the launcher does not list is shown by its number", "[dap]")
{
    auto editor = Editor {};
    editor.run("unlisted.wat");
    static_cast<void>(editor.event("stopped"));
    CHECK(frameNames(editor) == std::vector<std::string> { "func[0]" });
    CHECK(!editor.hasEvent("module"));
}

TEST_CASE("dap.Session: what this version does not do yet is refused, and the session lives", "[dap]")
{
    auto editor = Editor {};
    editor.run("loops.wat");
    CHECK(isSuccess(editor.ask("pause", threadOne())));
    static_cast<void>(editor.event("stopped"));
    auto const refused =
        editor.ask("setExpression", json::Object { { "expression", "a" }, { "value", "1" } });
    CHECK(textAt(refused, { "message" }) == "the request `setExpression` is not supported");
    CHECK(isSuccess(editor.ask("continue", threadOne())));
}

// ---------------------------------------------------------------------------------------------------------------
// Ending, wherever the program is.

TEST_CASE("dap.Session: a program ends with its session, whatever it does and however the client leaves",
          "[dap]")
{
    for (auto const program:
         { "loops.wat", "starts.wat", "waits.wat", "sleeps", "yields", "busy", "command sleep" })
        for (auto const how: WaysToLeave)
        {
            INFO(program << " " << static_cast<int>(how));
            auto editor = Editor {};
            editor.run(program);
            leave(editor, how);
        }
}

TEST_CASE("dap.Session: a program ends with its session in the middle of a step", "[dap]")
{
    for (auto const how: WaysToLeave)
    {
        INFO(static_cast<int>(how));
        auto editor = Editor {};
        editor.run("works.wat", { { "stopOnEntry", true } });
        static_cast<void>(editor.event("stopped"));
        CHECK(isSuccess(editor.ask("next", threadOne())));
        leave(editor, how);
    }
}

TEST_CASE("dap.Session: a program that is stopped ends with its session", "[dap]")
{
    for (auto const program: { "loops.wat", "sleeps", "yields", "command sleep" })
        for (auto const how: WaysToLeave)
        {
            INFO(program << " " << static_cast<int>(how));
            auto editor = Editor {};
            editor.run(program);
            CHECK(isSuccess(editor.ask("pause", threadOne())));
            static_cast<void>(editor.event("stopped"));
            leave(editor, how);
        }
}

TEST_CASE("dap.Session: a client that leaves before the program runs ends the session", "[dap]")
{
    auto const isGone = [](Editor& editor) {
        editor.hangUp();
        return editor.join() == SessionEnd::StreamClosed;
    };
    auto silent = Editor {};
    CHECK(isGone(silent));

    auto initialized = Editor {};
    static_cast<void>(initialized.ask("initialize", json::Object { { "adapterID", "isoline" } }));
    CHECK(isGone(initialized));

    auto configured = Editor {};
    configured.launch("loops.wat");
    CHECK(isGone(configured));

    auto ended = Editor {};
    ended.run("returns.wat");
    CHECK(exitCode(ended) == 0);
    CHECK(isGone(ended));
}

TEST_CASE("dap.Session: a client that leaves while the program is loaded ends the session after that",
          "[dap]")
{
    auto isLoading = std::binary_semaphore { 0 };
    auto mayGoOn = std::binary_semaphore { 0 };
    auto editor = Editor { { .whileLoading = [&] {
        isLoading.release();
        mayGoOn.acquire();
    } } };
    static_cast<void>(editor.ask("initialize", json::Object { { "adapterID", "isoline" } }));
    auto const launch = editor.send("launch", json::Object { { "program", "loops.wat" } });
    isLoading.acquire();
    CHECK(isSuccess(editor.ask("disconnect")));
    CHECK(textAt(editor.response(launch), { "message" }) == "the program is being ended");
    static_cast<void>(editor.event("terminated"));
    mayGoOn.release();
    CHECK(editor.join() == SessionEnd::Disconnected);
}

TEST_CASE("dap.Session: a launch that is given up before its thread runs leaves nothing to ask about",
          "[dap]")
{
    auto mayRun = std::binary_semaphore { 0 };
    auto editor = Editor { { .beforeRun = [&] { mayRun.acquire(); } } };
    static_cast<void>(editor.ask("initialize", json::Object { { "adapterID", "isoline" } }));
    auto const launch = editor.send("launch", json::Object { { "program", "returns.wat" } });
    CHECK(isSuccess(editor.ask("terminate")));
    CHECK(textAt(editor.response(launch), { "message" }) == "the program is being ended");
    static_cast<void>(editor.event("terminated"));
    for (auto const command: { "setExceptionBreakpoints", "setBreakpoints", "threads" })
        CHECK(textAt(editor.ask(command, json::Object { { "filters", json::Array {} } }), { "message" })
                  .ends_with("without a program"));
    mayRun.release();
    CHECK(isSuccess(editor.ask("disconnect")));
    CHECK(editor.join() == SessionEnd::Disconnected);
}

TEST_CASE("dap.Session: a launcher that gives no program fails the launch", "[dap]")
{
    auto editor = Editor {};
    static_cast<void>(editor.ask("initialize", json::Object { { "adapterID", "isoline" } }));
    CHECK(textAt(editor.ask("launch", json::Object { { "program", "gives nothing" } }), { "message" })
          == "the launcher gave no program");
    CHECK(isSuccess(editor.ask("disconnect")));
    CHECK(editor.join() == SessionEnd::Disconnected);
}

TEST_CASE("dap.Session: a client that disconnects and hangs up at once still reads the answer", "[dap]")
{
    auto editor = Editor {};
    editor.run("loops.wat");
    auto const last = editor.send("disconnect");
    editor.hangUp();
    CHECK(isSuccess(editor.response(last)));
    static_cast<void>(exitCode(editor));
    CHECK(editor.join() == SessionEnd::Disconnected);
}

TEST_CASE("dap.Session: a client that hangs up and reads no more does not hold the session", "[dap]")
{
    auto editor = Editor { { .capacity = 1 } };
    // Nothing is read: the answer to the first request fills the stream, and the second's waits.
    static_cast<void>(editor.send("initialize", json::Object { { "adapterID", "isoline" } }));
    static_cast<void>(editor.send("threads"));
    editor.hangUp();
    CHECK(!editor.stream.awaitClosed(std::chrono::seconds { 0 }));
    // The time runs from when the reader saw the end, which this thread cannot know.
    while (!editor.stream.awaitClosed(std::chrono::seconds { 0 }))
        editor.clock.advance(std::chrono::milliseconds { 100 });
    CHECK(editor.join() == SessionEnd::StreamClosed);
}

TEST_CASE("dap.Session: what is no message ends the session", "[dap]")
{
    auto editor = Editor {};
    editor.run("loops.wat");
    editor.stream.send("GET / HTTP/1.1\r\n\r\n");
    static_cast<void>(exitCode(editor));
    CHECK(editor.join() == SessionEnd::StreamFailed);
    editor.awaitOutput("console", "the session ends: a line of a message's header is no field");

    // One that has said nothing right yet is told nothing; whoever runs the session is.
    auto stranger = Editor {};
    stranger.stream.send("GET / HTTP/1.1\r\n\r\n");
    CHECK(stranger.join() == SessionEnd::StreamFailed);
    CHECK(stranger.reason() == "a line of a message's header is no field");
    CHECK(stranger.rest().empty());
}

// ---------------------------------------------------------------------------------------------------------------
// Waiting.

TEST_CASE("dap.Session: a pause in a wait shows a thread that waits, which only continue lets go on", "[dap]")
{
    for (auto const& [program, wait]: { std::pair { "sleeps", "waits for another thread to resume it" },
                                        std::pair { "command sleep", "waits for an event" } })
    {
        INFO(program);
        auto editor = Editor {};
        editor.run(program);
        pauseIn(editor, std::format("[{}]", wait));
        CHECK(json::write(editor.ask("threads")).contains(std::format("main ({})", wait)));
        CHECK(textAt(editor.ask("next", threadOne()), { "message" })
              == "the program waits for the host and can only be continued");
        CHECK(isSuccess(editor.ask("continue", threadOne())));
        CHECK(textAt(editor.ask("stackTrace", threadOne()), { "message" }) == "notStopped");
        CHECK(!editor.hasEvent("stopped"));
        leave(editor, Leaving::Terminate);
    }
}

TEST_CASE("dap.Session: a pause that was shown in a wait stops nothing once the wait is over", "[dap]")
{
    auto editor = Editor {};
    editor.run("command sleep");
    pauseIn(editor, "[waits for an event]");
    // The debugger's request still stands, and meets the first instruction behind the sleep.
    editor.endSleep();
    CHECK(isSuccess(editor.ask("continue", threadOne())));
    CHECK(exitCode(editor) == 0);
    CHECK(!editor.hasEvent("stopped"));
}

TEST_CASE("dap.Session: a pause of a thread that yields stops it with a stack", "[dap]")
{
    auto editor = Editor {};
    editor.run("yields");
    // At once: a thread that is ready is not shown as one that waits.
    CHECK(isSuccess(editor.ask("pause", threadOne())));
    CHECK(stopReason(editor) == "pause");
    CHECK(frameNames(editor) == std::vector<std::string> { "yields" });
    leave(editor, Leaving::Terminate);
}

TEST_CASE("dap.Session: a pause that cannot come is explained, and the program can be ended", "[dap]")
{
    auto editor = Editor {};
    editor.run("waits.wat");
    editor.awaitOutput("console", "without its source");
    // A pause may stop it before the wait: then the next is tried, until one finds it there.
    CHECK(isSuccess(editor.ask("pause", threadOne())));
    while (!editor.hasEvent("output"))
    {
        CHECK(isSuccess(editor.ask("threads")));
        editor.clock.advance(std::chrono::seconds { 1 });
        if (!editor.hasEvent("stopped"))
            continue;
        static_cast<void>(editor.event("stopped"));
        CHECK(isSuccess(editor.ask("continue", threadOne())));
        CHECK(isSuccess(editor.ask("pause", threadOne())));
    }
    editor.awaitOutput("console", "has not stopped yet");
    CHECK(isSuccess(editor.ask("terminate")));
    static_cast<void>(exitCode(editor));
}

// ---------------------------------------------------------------------------------------------------------------
// Several threads.

TEST_CASE("dap.Session: a stop names the thread it is in, beside the others that there are", "[dap]")
{
    // Two instances of the program run beside each other. Each comes to `twice` two times and sleeps.
    auto editor = Editor {};
    editor.launch("two commands sleep");
    runTo(editor, { "twice" });
    for (auto const thread: { 1, 1, 3, 3 })
    {
        auto const stopped = editor.event("stopped");
        CHECK(stopped["reason"].asString() == "function breakpoint");
        CHECK(stopped["threadId"].asInteger() == thread);
        CHECK(threadNames(editor)
              == (thread == 1
                      ? std::vector<std::string> { "1 main" }
                      : std::vector<std::string> { "1 main (waits for an event)", "3 run, thread 3" }));
        CHECK_FALSE(isSuccess(editor.ask("exceptionInfo", json::Object { { "threadId", thread } })));
        CHECK(isSuccess(editor.ask("continue", json::Object { { "threadId", thread } })));
    }
    // Both wait soon. A pause shows the one that was shown last, as none stopped.
    auto const waiting =
        std::vector<std::string> { "1 main (waits for an event)", "3 run, thread 3 (waits for an event)" };
    while (true)
    {
        CHECK(isSuccess(editor.ask("pause", threadOne())));
        auto const paused = editor.event("stopped");
        CHECK(paused["threadId"].asInteger() == 3);
        if (threadNames(editor) == waiting)
            break;
        CHECK(isSuccess(editor.ask("continue", threadOne())));
    }
    CHECK(textAt(editor.ask("stackTrace", json::Object { { "threadId", 2 } }), { "body", "error", "format" })
              .contains("there is no thread 2"));
    editor.endSleep();
    CHECK(isSuccess(editor.ask("continue", json::Object { { "threadId", 3 } })));
    CHECK(exitCode(editor) == 0);
}

TEST_CASE("dap.Session: a thread that waits shows its stack and variables, which are read alone", "[dap]")
{
    auto editor = Editor {};
    editor.launch("two commands sleep");
    runTo(editor, { "twice" });
    for ([[maybe_unused]] auto const stop: { 1, 2 })
    {
        CHECK(stopReason(editor) == "function breakpoint");
        CHECK(isSuccess(editor.ask("continue", threadOne())));
    }
    // The second instance comes to its first `twice`, as the first one sleeps behind both of its own.
    auto const stopped = editor.event("stopped");
    REQUIRE(stopped["threadId"].asInteger() == 3);
    auto const names = frameNames(editor, 1);
    CHECK(names.front() == "[waits for an event]");
    CHECK(std::ranges::contains(names, std::string { "main" }));
    CHECK_FALSE(std::ranges::contains(names, std::string { "twice" }));
    CHECK(frameNames(editor, 3).front() == "twice");

    auto const waiting = frameCalled(editor, 1, "main");
    auto const running = frameCalled(editor, 3, "main");
    REQUIRE(waiting != 0);
    REQUIRE(running != 0);
    CHECK(waiting != running);
    // Asked again, a frame is the same one.
    CHECK(frameCalled(editor, 1, "main") == waiting);
    CHECK(evaluated(editor, waiting, "sum") == "6");
    CHECK(evaluated(editor, waiting, "argc") == "2");
    CHECK(evaluated(editor, waiting, "how").contains("sleep"));
    CHECK(evaluated(editor, running, "argc") == "2");
    CHECK(evaluated(editor, running, "sum") != "6");

    auto const scopes = editor.ask("scopes", json::Object { { "frameId", waiting } });
    auto const* const list = scopes["body"]["scopes"].asArray();
    REQUIRE(list != nullptr);
    auto reference = int64_t { 0 };
    for (auto const& scope: *list)
    {
        auto const each = scope["variablesReference"].asInteger().value_or(0);
        auto const variables = editor.ask("variables", json::Object { { "variablesReference", each } });
        if (json::write(variables).contains(R"("name":"sum","value":"6")"))
            reference = each;
    }
    REQUIRE(reference != 0);
    CHECK(textAt(editor.ask("setVariable",
                            json::Object {
                                { "variablesReference", reference }, { "name", "sum" }, { "value", "1" } }),
                 { "body", "error", "format" })
          == "the variables of a thread that waits can only be read; the thread that stopped is 3");
    CHECK(evaluated(editor, waiting, "sum") == "6");
    for (auto const step: { "next", "stepIn", "stepOut" })
        CHECK(textAt(editor.ask(step, threadOne()), { "body", "error", "format" })
              == "only the thread that stopped can step, which is 3");
    CHECK(textAt(editor.ask("exceptionInfo", threadOne()), { "message" })
          == "only the thread that stopped can have an exception, which is 3");

    // What was given goes with the stop.
    CHECK(isSuccess(editor.ask("continue", threadOne())));
    CHECK(stopReason(editor) == "function breakpoint");
    CHECK(textAt(editor.ask("scopes", json::Object { { "frameId", waiting } }), { "message" })
          == "it belongs to an earlier stop");
    CHECK(evaluated(editor, waiting, "sum") != "6");
    CHECK(evaluated(editor, frameCalled(editor, 1, "main"), "sum") == "6");
    leave(editor, Leaving::Terminate);
}

TEST_CASE("dap.Session: threads that all wait show where they stand", "[dap]")
{
    auto editor = Editor {};
    editor.run("two commands sleep");
    while (true)
    {
        CHECK(isSuccess(editor.ask("pause", threadOne())));
        CHECK(stopReason(editor) == "pause");
        if (threadNames(editor)
            == std::vector<std::string> { "1 main (waits for an event)",
                                          "3 run, thread 3 (waits for an event)" })
            break;
        CHECK(isSuccess(editor.ask("continue", threadOne())));
    }
    auto ids = std::vector<int64_t> {};
    for (auto const thread: { 1, 3 })
    {
        auto const answer = editor.ask("stackTrace", json::Object { { "threadId", thread } });
        auto const* const frames = answer["body"]["stackFrames"].asArray();
        REQUIRE(frames != nullptr);
        CHECK(textAt(frames->front(), { "name" }) == "[waits for an event]");
        auto const main = std::ranges::find_if(
            *frames, [](json::Value const& frame) { return textAt(frame, { "name" }) == "main"; });
        REQUIRE(main != frames->end());
        CHECK(textAt(*main, { "source", "path" }).ends_with("command.c"));
        CHECK((*main)["line"].asInteger().value_or(0) > 0);
        ids.push_back((*main)["id"].asInteger().value_or(0));
        // Lines alone: what is in the frames is not read between two turns.
        CHECK(textAt(editor.ask("scopes", json::Object { { "frameId", ids.back() } }), { "message" })
              == "the program waits for the host and can only be continued");
    }
    CHECK(ids.front() != ids.back());
    editor.endSleep();
    CHECK(isSuccess(editor.ask("continue", threadOne())));
    CHECK(exitCode(editor) == 0);
}

TEST_CASE("dap.Session: a thread that ended is none, and no other is taken for it", "[dap]")
{
    auto editor = Editor {};
    editor.launch("two commands sleep");
    runTo(editor, { "waited" });
    // Both sleep, and one after the other comes to `waited`.
    editor.endSleep();
    auto const atFirst = editor.event("stopped");
    auto const first = atFirst["threadId"].asInteger().value_or(0);
    CHECK(threadNames(editor).size() == 2);
    CHECK(isSuccess(editor.ask("continue", json::Object { { "threadId", first } })));
    auto const atSecond = editor.event("stopped");
    auto const second = atSecond["threadId"].asInteger().value_or(0);
    CHECK(first != second);
    CHECK(frameNames(editor, second).front() == "waited");
    // The first writes its line yet, and ends as the second waits for its own, in a step over printf().
    auto const frame = frameCalled(editor, first, "main");
    CHECK(frame != 0);
    auto const ofSecond = json::Object { { "threadId", second } };
    for ([[maybe_unused]] auto const step: std::views::iota(0, 8))
    {
        if (threadNames(editor).size() == 1)
            break;
        CHECK(isSuccess(editor.ask("next", ofSecond)));
        auto const stepped = editor.event("stopped");
        CHECK(stepped["reason"].asString() == "step");
        CHECK(stepped["threadId"].asInteger() == second);
    }
    CHECK(threadNames(editor).size() == 1);
    CHECK(frameNames(editor, second).front() == "main");
    for (auto const request: { "stackTrace", "next", "exceptionInfo" })
        CHECK(textAt(editor.ask(request, json::Object { { "threadId", first } }), { "message" })
              == std::format("there is no thread {}", first));
    CHECK(textAt(editor.ask("scopes", json::Object { { "frameId", frame } }), { "message" })
          == "it belongs to an earlier stop");
    CHECK(isSuccess(editor.ask("continue", ofSecond)));
    CHECK(exitCode(editor) == 0);
}

// ---------------------------------------------------------------------------------------------------------------
// Components.

TEST_CASE("dap.Session: a program of the SDK prints and exits", "[dap]")
{
    auto editor = Editor {};
    editor.run("command");
    editor.awaitOutput("stdout", "sum 6\n");
    CHECK(exitCode(editor) == 0);

    auto exits = Editor {};
    exits.run("command exit");
    CHECK(exitCode(exits) == 5);
    CHECK(!exits.hasEvent("stopped"));
}

TEST_CASE("dap.Session: a program that prints more than waits goes on as it is read", "[dap]")
{
    auto editor = Editor { { .limits = { .outputWaiting = 1, .outputEventBytes = 4 } } };
    editor.run("command");
    editor.awaitOutput("stdout", "sum 6\n");
    CHECK(exitCode(editor) == 0);
}

TEST_CASE("dap.Session: a program of the SDK that traps stops once, with its frames", "[dap]")
{
    auto editor = Editor {};
    editor.run("command trap");
    auto const stop = editor.event("stopped");
    CHECK(textAt(stop, { "reason" }) == "exception");
    CHECK(textAt(stop, { "text" }) == "unreachable");
    CHECK(frameNames(editor).front() == "trapping");
    CHECK(isSuccess(editor.ask("continue", threadOne())));
    CHECK(exitCode(editor) == 134);
    CHECK(!editor.hasEvent("stopped"));
}

TEST_CASE("dap.Session: a thread that ran no code yet has no frames, and says what it waits for", "[dap]")
{
    auto editor = Editor {};
    editor.launch("loops beside a thread");
    runTo(editor, { "run" });
    auto const stopped = editor.event("stopped");
    CHECK(stopped["threadId"].asInteger() == 1);
    CHECK(threadNames(editor) == std::vector<std::string> { "1 main", "3 threaded, thread 3" });
    auto const stack = editor.ask("stackTrace", json::Object { { "threadId", 3 } });
    CHECK(stack["body"]["totalFrames"].asInteger() == 1);
    CHECK(textAt(stack["body"]["stackFrames"].asArray()->front(), { "name" }) == "[waits for its turn]");
}

TEST_CASE("dap.Session: a trap beside a thread that waits is one stop", "[dap]")
{
    auto editor = Editor {};
    editor.run("traps");
    CHECK(stopReason(editor) == "exception");
    CHECK(frameNames(editor) == std::vector<std::string> { "traps" });
    CHECK(isSuccess(editor.ask("continue", threadOne())));
    CHECK(exitCode(editor) == 134);
    CHECK(!editor.hasEvent("stopped"));
}

TEST_CASE("dap.Session: a thread without a stack shows a label, a frame of its own with nothing in it",
          "[dap]")
{
    // Two calls yield, and are between two calls of their callback as a thread of theirs traps.
    auto editor = Editor {};
    editor.run("polls twice");
    auto const stopped = editor.event("stopped");
    CHECK(stopped["reason"].asString() == "exception");
    auto const own = frameCalled(editor, stopped["threadId"].asInteger().value_or(0), "trapping");
    CHECK(own != 0);
    auto ids = std::set<int64_t> { own };
    auto labels = std::vector<int64_t> {};
    auto const threads = editor.ask("threads");
    for (auto const& thread: *threads["body"]["threads"].asArray())
    {
        auto const id = thread["id"].asInteger().value_or(0);
        auto const ofThread = json::Object { { "threadId", id } };
        auto const answer = editor.ask("stackTrace", ofThread);
        auto const& frame = answer["body"]["stackFrames"].asArray()->front();
        auto const isWaiting = textAt(frame, { "name" }).starts_with("[waits for ");
        if (!isWaiting || answer["body"]["stackFrames"].asArray()->size() != 1)
            continue;
        CAPTURE(json::write(answer));
        auto const label = frame["id"].asInteger().value_or(0);
        CHECK(label > 0);
        CHECK(ids.insert(label).second);
        labels.push_back(label);
        // Asked again, it is the same one.
        auto const again = editor.ask("stackTrace", ofThread);
        CHECK(json::write(again["body"]) == json::write(answer["body"]));
        auto const scopes = editor.ask("scopes", json::Object { { "frameId", label } });
        CHECK(isSuccess(scopes));
        CHECK(json::write(scopes["body"]) == R"({"scopes":[]})");
        CHECK_FALSE(isSuccess(
            editor.ask("evaluate", json::Object { { "expression", "local0" }, { "frameId", label } })));
    }
    CHECK(labels.size() == 2);
    // The frames of the thread that stopped keep theirs.
    CHECK(frameCalled(editor, stopped["threadId"].asInteger().value_or(0), "trapping") == own);
    leave(editor, Leaving::Terminate, 134);
}

// ---------------------------------------------------------------------------------------------------------------
// Races.

TEST_CASE("dap.Session: requests in any order and without waiting are each answered once", "[dap]")
{
    constexpr auto Commands =
        std::to_array<std::string_view>({ "pause", "continue", "setBreakpoints", "threads", "stackTrace" });
    for (auto const round: std::views::iota(uint32_t { 0 }, uint32_t { 40 }))
    {
        auto const program =
            std::to_array<std::string_view>({ "loops.wat", "yields", "busy", "sleeps" })[round % 4];
        INFO(program << ", round " << round);
        auto editor = Editor {};
        editor.run(program);
        // A small generator, so that a round is the same on every run.
        auto state = (round * 7919) + 1;
        auto due = std::vector<int64_t> {};
        for ([[maybe_unused]] auto const step: std::views::iota(0, 30))
        {
            state = (state * 1'103'515'245) + 12'345;
            auto const command = Commands[(state >> 16U) % Commands.size()];
            due.push_back(editor.send(
                command,
                json::Object { { "threadId", 1 }, { "source", json::Object { { "path", "/a.c" } } } }));
        }
        due.push_back(editor.send("disconnect"));
        for (auto const seq: due)
            static_cast<void>(editor.response(seq));
        static_cast<void>(editor.event("terminated"));
        CHECK(editor.join() == SessionEnd::Disconnected);
        CHECK(std::ranges::none_of(editor.rest(), [](json::Value const& message) {
            return message["type"].asString() == "response" && message["command"].asString() != "launch";
        }));
    }
}

TEST_CASE("dap.Session: requests that cross the program's own end are each answered once", "[dap]")
{
    constexpr auto Programs =
        std::to_array<std::string_view>({ "returns.wat", "traps.wat", "command", "command exit" });
    constexpr auto ExitCodes = std::to_array<int64_t>({ 0, 134, 0, 5 });
    constexpr auto Commands =
        std::to_array<std::string_view>({ "setFunctionBreakpoints", "pause", "threads", "setBreakpoints" });
    for (auto const round: std::views::iota(std::size_t { 0 }, std::size_t { 120 }))
    {
        auto const program = round % Programs.size();
        INFO(Programs[program] << ", round " << round);
        auto editor = Editor {};
        editor.launch(Programs[program]);
        // No stop for the trap: the program ends by itself, as under `run`.
        CHECK(
            isSuccess(editor.ask("setExceptionBreakpoints", json::Object { { "filters", json::Array {} } })));
        auto due = std::vector<int64_t> { editor.send("configurationDone") };
        // As many as the round says, so that they come before, beside and after the end.
        for (auto const index: std::views::iota(std::size_t { 0 }, (round / Programs.size()) % 6))
            due.push_back(editor.send(
                Commands[index % Commands.size()],
                json::Object {
                    { "threadId", 1 },
                    { "source", json::Object { { "path", "/a.c" } } },
                    // Set, be it while the store lives or once it is gone.
                    { "breakpoints", json::Array { json::Object { { "name", "run" }, { "line", 1 } } } } }));
        for (auto const seq: due)
            static_cast<void>(editor.response(seq));
        // A pause may have won: then the program is let go on until it has ended.
        auto const isStopOrEnd = [](json::Value const& each) {
            return each["event"].asString() == "terminated" || each["event"].asString() == "stopped";
        };
        auto message = editor.await("the end or a stop", isStopOrEnd);
        while (message["event"].asString() == "stopped")
        {
            CHECK(isSuccess(editor.ask("continue", threadOne())));
            message = editor.await("the end or a stop", isStopOrEnd);
        }
        auto const exited = editor.event("exited");
        CHECK(exited["exitCode"].asInteger() == ExitCodes[program]);
        CHECK(isSuccess(editor.ask("disconnect")));
        CHECK(editor.join() == SessionEnd::Disconnected);
        CHECK(std::ranges::none_of(editor.rest(), [](json::Value const& message) {
            return message["type"].asString() == "response" && message["command"].asString() != "launch";
        }));
    }
}

TEST_CASE("dap.Address: an instruction's address is a number below 2^52, and tells its module", "[dap]")
{
    CHECK(referenceTo({ .module = 1, .offset = 0x12 }) == "0x100000012");
    CHECK(referenceTo({ .module = MostAddressedModules, .offset = 0xFFFF'FFFF }) == "0x7ffffffffffff");
    CHECK(referenceTo({ .module = MostAddressedModules + 1, .offset = 0 }) == std::nullopt);
    CHECK(referenceTo({ .module = 0, .offset = 1 }) == std::nullopt);
}
