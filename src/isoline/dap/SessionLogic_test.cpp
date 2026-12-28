// SPDX-License-Identifier: Apache-2.0
//
// The rules of a session, without threads: the real events, rules of the gate and logic, step by step. The
// cases of tests/dap/gate_model.py that a review once found, or that the design names, are each a test here;
// every other order of the same steps is GateWalk_test.cpp's.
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
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/dap/Limits.hpp>
#include <isoline/dap/Protocol.hpp>
#include <isoline/dap/detail/SessionLogic.hpp>
#include <isoline/dap/testing/World.hpp>
#include <isoline/json/Value.hpp>
#include <isoline/json/Writer.hpp>

using namespace isoline::dap;
using namespace isoline::dap::testing;
using isoline::debug::Resume;
using isoline::debug::ResumeKind;
using isoline::debug::StopReason;
namespace json = isoline::json;

namespace
{

using Summary = std::vector<std::string>;

/// Asks for @p command and serves everything that waits.
/// @return What was sent.
Summary ask(World& world, std::string_view command, std::optional<json::Value> arguments = {})
{
    static_cast<void>(world.request(command, std::move(arguments)));
    world.serveAll();
    return world.takeSummary();
}

/// The one message @p world has sent.
json::Value onlyMessage(World& world)
{
    auto sent = world.takeSent();
    REQUIRE(sent.size() == 1);
    return std::move(sent.front());
}

/// The body of the one message @p world has sent, as JSON.
std::string bodyOf(World& world)
{
    auto const message = onlyMessage(world);
    return json::write(message["body"]);
}

/// What a person is told by the error @p message.
std::string sentenceOf(json::Value const& message)
{
    return std::string { message["message"].asString().value_or("") };
}

/// A world whose guest runs.
World running(ScriptedHandlers& handlers, Limits const& limits = {})
{
    auto world = World { handlers, limits };
    world.run();
    return world;
}

/// A world whose guest is stopped at a breakpoint, which the client was told.
World stopped(ScriptedHandlers& handlers)
{
    auto world = running(handlers);
    world.stop(StopReason::Breakpoint);
    world.serveAll();
    REQUIRE(world.takeSummary() == Summary { "event:stopped:breakpoint" });
    return world;
}

/// The end of a program that ran.
Summary endOfProgram()
{
    return { "event:exited", "event:terminated" };
}

Summary operator+(Summary left, Summary const& right)
{
    left.insert(left.end(), right.begin(), right.end());
    return left;
}

} // namespace

// ---------------------------------------------------------------------------------------------------------------
// The life of a session.

TEST_CASE("dap.SessionLogic: a session from initialize to disconnect", "[dap]")
{
    auto handlers = ScriptedHandlers {};
    handlers.atLoad.push_back({ { "type", "event" }, { "event", "module" } });
    auto world = World { handlers };

    CHECK(ask(world,
              "initialize",
              json::Object { { "adapterID", "isoline" },
                             { "linesStartAt1", false },
                             { "supportsVariableType", true },
                             { "supportsVariablePaging", nullptr } })
          == Summary { "response:initialize" });
    CHECK(world.logic().phase() == Phase::BeforeLaunch);

    // The launch is answered after the configuration.
    CHECK(ask(world, "launch", json::Object { { "program", "a.wasm" }, { "stopOnEntry", true } }).empty());
    REQUIRE(world.others.size() == 1);
    auto const& load = std::get<detail::LoadProgram>(world.others.front());
    CHECK(load.arguments["program"].asString() == "a.wasm");
    CHECK(load.entry == Stops::Yes);
    CHECK(load.debugging == detail::Debugging::On);
    CHECK(world.logic().phase() == Phase::Loading);

    world.load(detail::LoadedProgram { .name = "a.wasm", .usedKeys = { "program" } });
    world.serveAll();
    CHECK(world.takeSummary() == Summary { "event:module", "event:initialized" });
    CHECK(
        handlers.client
        == ClientFeatures { Support::No, Support::Yes, Support::No, Support::Yes, Support::No, Support::No });

    // The debugger is free: breakpoints are set at once.
    CHECK(ask(world, "setBreakpoints") == Summary { "response:setBreakpoints" });
    CHECK(handlers.served == Summary { "setBreakpoints" });

    static_cast<void>(world.request("configurationDone"));
    world.serveAll();
    auto const sent = world.takeSent();
    REQUIRE(sent.size() == 3);
    CHECK(sent[0]["command"].asString() == "configurationDone");
    CHECK(sent[1]["command"].asString() == "launch");
    CHECK(json::write(sent[2]["body"]) == R"({"name":"a.wasm","startMethod":"launch"})");
    CHECK(world.gate().state() == detail::GateState::Running);

    world.end({ .exitCode = 3 });
    world.serveAll();
    auto const ended = world.takeSent();
    REQUIRE(ended.size() == 2);
    CHECK(json::write(ended[0]) == R"({"type":"event","event":"exited","body":{"exitCode":3}})");
    CHECK(json::write(ended[1]) == R"({"type":"event","event":"terminated"})");
    CHECK(world.logic().phase() == Phase::Ended);
    CHECK(!world.logic().ended().has_value());

    CHECK(ask(world, "terminate") == Summary { "response:terminate" });
    CHECK(ask(world, "disconnect") == Summary { "response:disconnect" });
    CHECK(world.logic().ended() == SessionEnd::Disconnected);
    CHECK(!world.isStreamOpen());
}

TEST_CASE("dap.SessionLogic: a program that cannot be loaded fails the launch, and nothing runs", "[dap]")
{
    auto handlers = ScriptedHandlers {};
    auto world = World { handlers };
    static_cast<void>(ask(world, "initialize"));
    static_cast<void>(ask(world, "launch"));
    world.load(std::unexpected { "there is no {file} a.wasm" });
    world.serveAll();
    auto const sent = world.takeSent();
    REQUIRE(sent.size() == 2);
    auto const& failure = sent[0];
    CHECK(failure["command"].asString() == "launch");
    CHECK(failure["message"].asString() == "there is no {file} a.wasm");
    CHECK(failure["body"]["error"]["showUser"].isTrue());
    CHECK(sent[1]["event"].asString() == "terminated");
    CHECK(world.gate().state() == detail::GateState::Ended);
    CHECK(ask(world, "disconnect") == Summary { "response:disconnect" });
    CHECK(world.logic().ended() == SessionEnd::Disconnected);
}

TEST_CASE("dap.SessionLogic: the launch's keys that nobody read are named", "[dap]")
{
    auto handlers = ScriptedHandlers {};
    auto world = World { handlers };
    static_cast<void>(ask(world, "initialize"));
    static_cast<void>(ask(world,
                          "launch",
                          json::Object { { "type", "isoline" },
                                         { "request", "launch" },
                                         { "name", "x" },
                                         { "__sessionId", "y" },
                                         { "noDebug", true },
                                         { "stopOnEntry", false },
                                         { "program", "a.wasm" },
                                         { "porgram", "a.wasm" } }));
    auto const& load = std::get<detail::LoadProgram>(world.others.front());
    CHECK(load.debugging == detail::Debugging::Off);
    CHECK(load.entry == Stops::No);
    world.load(detail::LoadedProgram { .usedKeys = { "program" } });
    world.serveAll();
    auto const sent = world.takeSent();
    REQUIRE(sent.size() == 2);
    auto const& note = sent[0];
    CHECK(note["body"]["category"].asString() == "console");
    CHECK(note["body"]["output"].asString() == "the launch has a key nobody knows: `porgram`\n");
}

TEST_CASE("dap.SessionLogic: a launch without arguments loads as one with none that matter", "[dap]")
{
    auto handlers = ScriptedHandlers {};
    auto world = World { handlers };
    world.configure(json::Value {});
    CHECK(world.logic().phase() == Phase::Configuring);
    // There is no key to be told of.
    CHECK(world.takeSummary() == Summary { "response:initialize", "event:initialized" });
    CHECK(ask(world, "configurationDone")
          == Summary { "response:configurationDone", "response:launch", "event:process" });
}

TEST_CASE("dap.SessionLogic: a program's last output and its trap come before its end", "[dap]")
{
    auto handlers = ScriptedHandlers {};
    auto world = running(handlers);
    world.print("bye");
    world.end({ .exitCode = 134, .error = "unreachable" });
    world.serveAll();
    auto const sent = world.takeSent();
    REQUIRE(sent.size() == 4);
    CHECK(json::write(sent[0]["body"]) == R"({"category":"stdout","output":"bye"})");
    CHECK(json::write(sent[1]["body"]) == R"({"category":"stderr","output":"unreachable\n"})");
    CHECK(json::write(sent[2]["body"]) == R"({"exitCode":134})");

    // One that trapped and is ended then says so, too.
    auto terminated = running(handlers);
    CHECK(ask(terminated, "terminate") == Summary { "response:terminate" });
    terminated.end({ .exitCode = 134, .error = "unreachable" });
    terminated.serveAll();
    CHECK(terminated.takeSummary() == Summary { "event:output", "event:exited", "event:terminated" });
}

// ---------------------------------------------------------------------------------------------------------------
// The request table.

TEST_CASE("dap.SessionLogic: a request outside its phases is refused, and the session lives", "[dap]")
{
    auto handlers = ScriptedHandlers {};
    auto world = World { handlers };
    auto const refuseAll = [&](Phase phase) {
        REQUIRE(world.logic().phase() == phase);
        for (auto const& row: CommandTable)
        {
            if (row.phases.contains(phase))
                continue;
            INFO(row.name << " " << PhaseTable[static_cast<std::size_t>(phase)].words);
            CHECK(ask(world, row.name) == Summary { std::format("error:{}:wrongPhase", row.name) });
        }
        REQUIRE(world.logic().phase() == phase);
    };
    refuseAll(Phase::BeforeInitialize);
    static_cast<void>(ask(world, "initialize"));
    refuseAll(Phase::BeforeLaunch);
    static_cast<void>(ask(world, "launch"));
    refuseAll(Phase::Loading);
    world.load();
    world.serveAll();
    static_cast<void>(world.takeSent());
    refuseAll(Phase::Configuring);
    static_cast<void>(ask(world, "configurationDone"));
    refuseAll(Phase::Running);
    world.end();
    world.serveAll();
    static_cast<void>(world.takeSent());
    refuseAll(Phase::Ended);
    CHECK(handlers.served.empty());

    // A program that was not loaded, or was given up while it was, has no phase in which it is asked about.
    for (auto const how: { "the load fails", "terminate" })
    {
        INFO(how);
        auto unloaded = World { handlers };
        static_cast<void>(ask(unloaded, "initialize"));
        static_cast<void>(ask(unloaded, "launch"));
        if (how == std::string_view { "terminate" })
            static_cast<void>(unloaded.request("terminate"));
        else
            unloaded.load(std::unexpected { "no such file" });
        unloaded.serveAll();
        static_cast<void>(unloaded.takeSent());
        REQUIRE(unloaded.logic().phase() == Phase::NoProgram);
        for (auto const& row: CommandTable)
        {
            INFO(row.name);
            auto const isTaken = row.command == Command::Terminate || row.command == Command::Cancel
                                 || row.command == Command::Disconnect;
            CHECK(row.phases.contains(Phase::NoProgram) == isTaken);
            // It comes last, as it ends the session.
            if (row.command == Command::Disconnect)
                continue;
            CHECK(ask(unloaded, row.name)
                  == Summary { isTaken ? std::format("response:{}", row.name)
                                       : std::format("error:{}:wrongPhase", row.name) });
        }
        CHECK(ask(unloaded, "disconnect") == Summary { "response:disconnect" });
        CHECK(unloaded.logic().ended() == SessionEnd::Disconnected);
        CHECK(handlers.served.empty());
    }

    // The words name the phase.
    static_cast<void>(world.request("launch"));
    world.serveAll();
    CHECK(sentenceOf(onlyMessage(world))
          == "`launch` is taken between `initialize` and `launch`, not after the program ended");
}

TEST_CASE("dap.SessionLogic: a request the server does not know is refused by its name", "[dap]")
{
    auto handlers = ScriptedHandlers {};
    auto world = running(handlers);
    for (auto const command: { "attach", "restart", "source", "", "Next" })
        CHECK(ask(world, command) == Summary { std::format("error:{}:unsupported", command) });
}

TEST_CASE("dap.SessionLogic: a member that is missing or of a wrong kind is named, and the session lives",
          "[dap]")
{
    auto handlers = ScriptedHandlers {};
    auto const worldFor = [&](CommandRow const& row) {
        auto world = World { handlers };
        if (row.command == Command::Initialize)
            return world;
        static_cast<void>(ask(world, "initialize"));
        if (row.command == Command::Launch)
            return world;
        return stopped(handlers);
    };
    auto const sentence = [](World& world) {
        world.serveAll();
        auto const message = onlyMessage(world);
        CHECK(!message["success"].isTrue());
        return std::string { message["message"].asString().value() };
    };
    for (auto const& row: CommandTable)
    {
        if (row.command == Command::ConfigurationDone)
            continue;
        auto world = worldFor(row);
        INFO(row.name);
        static_cast<void>(world.request(row.name, json::Array {}));
        CHECK(sentence(world) == "the argument `arguments` must be an object");
        for (auto const& member: row.members)
        {
            INFO(member.name);
            // Every other member is as it must be.
            auto arguments = fittingArguments(row.name);
            arguments.asObject()->set(std::string { member.name }, nullptr);
            if (member.presence == Presence::Required)
            {
                static_cast<void>(world.request(row.name, arguments));
                CHECK(sentence(world) == std::format("the argument `{}` is missing", member.name));
            }
            // A real number is of no kind a member may be.
            arguments.asObject()->set(std::string { member.name }, 1.5);
            static_cast<void>(world.request(row.name, arguments));
            CHECK(sentence(world)
                  == std::format("the argument `{}` must be {}",
                                 member.name,
                                 MemberKindTable[static_cast<std::size_t>(member.kind)].words));
        }
        CHECK(!world.logic().ended().has_value());
    }
    CHECK(handlers.served.empty());
}

TEST_CASE("dap.SessionLogic: a message that is no request is answered by its number, or noted", "[dap]")
{
    auto handlers = ScriptedHandlers {};
    auto world = running(handlers);
    world.serve(detail::BadMessage { .seq = 7, .command = "next", .why = "text too large" });
    auto const answer = onlyMessage(world);
    CHECK(answer["request_seq"].asInteger() == 7);
    CHECK(answer["command"].asString() == "next");
    CHECK(answer["message"].asString() == "the message is no request: text too large");
    world.serve(detail::BadMessage { .why = "it is no object" });
    CHECK(bodyOf(world)
          == R"({"category":"console","output":"a message of the client was dropped: it is no object\n"})");
}

TEST_CASE("dap.SessionLogic: paths are paths", "[dap]")
{
    auto handlers = ScriptedHandlers {};
    auto world = World { handlers };
    auto const arguments = [](std::string_view format) {
        return json::Object { { "adapterID", "x" }, { "pathFormat", format } };
    };
    CHECK(ask(world, "initialize", arguments("uri")) == Summary { "error:initialize:wrongArgument" });
    CHECK(ask(world, "initialize", arguments("path")) == Summary { "response:initialize" });
}

TEST_CASE("dap.SessionLogic: the filters of exceptions are set together, or refused by name", "[dap]")
{
    auto handlers = ScriptedHandlers {};
    auto world = running(handlers);
    world.others.clear();
    CHECK(ask(world, "setExceptionBreakpoints", json::Object { { "filters", json::Array { "throw" } } })
          == Summary { "response:setExceptionBreakpoints" });
    REQUIRE(world.others.size() == 2);
    auto const trap = std::get<detail::SetFilter>(world.others[0]);
    CHECK(trap.filter == ExceptionFilter::Trap);
    CHECK(trap.stops == Stops::No);
    auto const thrown = std::get<detail::SetFilter>(world.others[1]);
    CHECK(thrown.filter == ExceptionFilter::Throw);
    CHECK(thrown.stops == Stops::Yes);
    // Flags need no park.
    CHECK(!world.isPauseRequested());

    world.others.clear();
    for (auto const& filter: { json::Value { "uncaught" }, json::Value { 1 } })
        CHECK(ask(world, "setExceptionBreakpoints", json::Object { { "filters", json::Array { filter } } })
              == Summary { "error:setExceptionBreakpoints:wrongArgument" });
    CHECK(world.others.empty());
}

// ---------------------------------------------------------------------------------------------------------------
// Stops.

TEST_CASE("dap.SessionLogic: a stop is shown with what is known of it, and continue ends it", "[dap]")
{
    auto handlers = ScriptedHandlers {};
    auto world = running(handlers);
    handlers.verdict = detail::ShownStop { .kind = StopKind::FunctionBreakpoint,
                                           .threadId = 4,
                                           .hitBreakpoints = { 2, 3 },
                                           .description = "d",
                                           .text = "t" };
    world.print("before");
    world.stop(StopReason::Breakpoint);
    world.serveAll();
    auto const sent = world.takeSent();
    REQUIRE(sent.size() == 2);
    // What was printed before the stop is read before it.
    CHECK(sent[0]["event"].asString() == "output");
    CHECK(json::write(sent[1]["body"])
          == R"({"reason":"function breakpoint","threadId":4,"allThreadsStopped":true,)"
             R"("hitBreakpointIds":[2,3],"description":"d","text":"t"})");
    CHECK(ask(world, "stackTrace") == Summary { "response:stackTrace" });
    // While a stop is shown, the guest is parked: nothing needs to be asked.
    CHECK(ask(world, "setBreakpoints") == Summary { "response:setBreakpoints" });
    CHECK(ask(world, "pause") == Summary { "response:pause" });
    CHECK(!world.isPauseRequested());

    static_cast<void>(world.request("continue"));
    world.serveAll();
    CHECK(bodyOf(world) == R"({"allThreadsContinued":true})");
    CHECK(handlers.resumes == 1);
    CHECK(handlers.continues == 1);
    CHECK(world.leave());
    CHECK(world.guest() == GuestAt::Code);
    for (auto const command: { "continue", "stackTrace", "variables", "next" })
        CHECK(ask(world, command) == Summary { std::format("error:{}:notStopped", command) });
}

TEST_CASE("dap.SessionLogic: a step is answered and goes on as the handlers say, or fails and the stop stays",
          "[dap]")
{
    auto handlers = ScriptedHandlers {};
    auto world = stopped(handlers);
    handlers.reply = { .body = std::unexpected { RequestError { .code = RequestErrorCode::BadValue } } };
    CHECK(ask(world, "next") == Summary { "error:next:wrongArgument" });
    CHECK(world.logic().isStopShown());
    CHECK(!world.leave());

    handlers.reply = { .body = json::Value {}, .next = Resume { .kind = ResumeKind::StepOver } };
    CHECK(ask(world, "next") == Summary { "response:next" });
    CHECK(!world.logic().isStopShown());
    CHECK(handlers.resumes == 1);
    CHECK(handlers.continues == 0);
    CHECK(world.gate().state() == detail::GateState::Released);
}

TEST_CASE("dap.SessionLogic: a step that runs nothing shows its stop behind its answer", "[dap]")
{
    auto handlers = ScriptedHandlers {};
    auto world = stopped(handlers);
    handlers.reply = { .body = json::Value {},
                       .next = detail::ShownStop { .kind = StopKind::Step, .threadId = 1 } };
    CHECK(ask(world, "stepIn") == Summary { "response:stepIn", "event:stopped:step" });
    CHECK(world.logic().isStopShown());
    // What the client was given at the stop before is stale all the same.
    CHECK(handlers.resumes == 1);
    CHECK(world.guest() == GuestAt::Parked);
    CHECK(!world.leave());
}

TEST_CASE("dap.SessionLogic: a stop the handlers do not show is no stop to the client", "[dap]")
{
    auto handlers = ScriptedHandlers {};
    auto world = running(handlers);
    handlers.verdict = Resume { .kind = ResumeKind::StepOver };
    world.stop(StopReason::Step);
    world.serveAll();
    CHECK(world.takeSummary().empty());
    CHECK(handlers.resumes == 0);
    CHECK(world.leave());
    CHECK(world.guest() == GuestAt::Code);
}

TEST_CASE("dap.SessionLogic: a breakpoint change in the running guest waits for a park nobody sees", "[dap]")
{
    auto handlers = ScriptedHandlers {};
    auto world = running(handlers);
    CHECK(ask(world, "setBreakpoints").empty());
    CHECK(ask(world, "setFunctionBreakpoints").empty());
    CHECK(world.gate().isParkWanted());
    CHECK(world.isPauseRequested());
    CHECK(handlers.served.empty());
    // What needs symbols only is answered meanwhile, and what needs a stop refused.
    CHECK(ask(world, "disassemble") == Summary { "response:disassemble" });
    CHECK(ask(world, "threads") == Summary { "response:threads" });
    CHECK(ask(world, "scopes") == Summary { "error:scopes:notStopped" });

    world.stopForPause();
    world.serveAll();
    CHECK(world.takeSummary() == Summary { "response:setBreakpoints", "response:setFunctionBreakpoints" });
    CHECK(world.leave());
    CHECK(world.guest() == GuestAt::Code);
    CHECK(!world.isPauseRequested());
}

TEST_CASE("dap.SessionLogic: a breakpoint change that fails once the guest is parked is answered so", "[dap]")
{
    auto handlers = ScriptedHandlers {};
    auto world = running(handlers);
    handlers.reply = { .body = std::unexpected { RequestError { .code = RequestErrorCode::BadValue } } };
    CHECK(ask(world, "setBreakpoints").empty());
    world.stopForPause();
    world.serveAll();
    CHECK(world.takeSummary() == Summary { "error:setBreakpoints:wrongArgument" });
    CHECK(world.leave());
}

TEST_CASE("dap.SessionLogic: while the program runs its threads are listed by their names alone", "[dap]")
{
    auto handlers = ScriptedHandlers {};
    handlers.threadList = { { .id = 1, .name = "main" },
                            { .id = 3, .name = "b", .state = ThreadState::Waits },
                            { .id = 4, .name = "c", .state = ThreadState::Suspended } };
    auto world = stopped(handlers);
    static_cast<void>(world.request("threads"));
    world.serveAll();
    CHECK(bodyOf(world)
          == R"json({"threads":[{"id":1,"name":"main"},{"id":3,"name":"b (waits for the host)"},)json"
             R"json({"id":4,"name":"c (suspended)"}]})json");
    CHECK(ask(world, "continue") == Summary { "response:continue" });
    static_cast<void>(world.request("threads"));
    world.serveAll();
    CHECK(bodyOf(world) == R"({"threads":[{"id":1,"name":"main"},{"id":3,"name":"b"},{"id":4,"name":"c"}]})");
}

TEST_CASE(
    "dap.SessionLogic: a thread's name is cut, without what a terminal obeys, and told apart by its number",
    "[dap]")
{
    auto handlers = ScriptedHandlers {};
    handlers.threadList = { { .id = 1, .name = "main" },
                            { .id = 3, .name = "an-export, thread 3", .state = ThreadState::Waits },
                            { .id = 4, .name = "an-export, thread 4" },
                            { .id = 5, .name = "a\x1b[2J" } };
    auto world = World { handlers, { .nameBytes = 9 } };
    world.run();
    world.stop(StopReason::Breakpoint);
    world.serveAll();
    static_cast<void>(world.takeSummary());
    static_cast<void>(world.request("threads"));
    world.serveAll();
    CHECK(bodyOf(world)
          == R"json({"threads":[{"id":1,"name":"main"},)json"
             R"json({"id":3,"name":"an-export..., thread 3 (waits for the host)"},)json"
             R"json({"id":4,"name":"an-export..., thread 4"},{"id":5,"name":"a?[2J"}]})json");
}

TEST_CASE("dap.SessionLogic: a pause is answered at once, and shown when the guest stands", "[dap]")
{
    auto handlers = ScriptedHandlers {};
    handlers.threadList = { { .id = 1, .name = "main", .state = ThreadState::Ready },
                            { .id = 5, .name = "b" } };
    auto world = running(handlers);
    CHECK(ask(world, "pause") == Summary { "response:pause" });
    world.stopForPause();
    world.serveAll();
    auto const sent = world.takeSent();
    REQUIRE(sent.size() == 1);
    CHECK(json::write(sent[0]["body"]) == R"({"reason":"pause","threadId":5,"allThreadsStopped":true})");
    // The threads are those of the park.
    static_cast<void>(world.request("threads"));
    world.serveAll();
    CHECK(bodyOf(world) == R"({"threads":[{"id":1,"name":"main"},{"id":5,"name":"b"}]})");
}

TEST_CASE("dap.SessionLogic: a pause that does not come is explained once, after a while", "[dap]")
{
    auto handlers = ScriptedHandlers {};
    auto world = running(handlers);
    world.wait(GuestAt::AtomicWait);
    CHECK(ask(world, "pause") == Summary { "response:pause" });
    world.pass(std::chrono::milliseconds { 999 });
    CHECK(!world.serveOne());
    // A second click does not begin the time anew.
    CHECK(ask(world, "pause") == Summary { "response:pause" });
    world.pass(std::chrono::milliseconds { 1 });
    world.serveAll();
    CHECK(bodyOf(world).starts_with(
        R"({"category":"console","output":"the program has not stopped yet: it may be waiting)"));
    world.pass(std::chrono::seconds { 9 });
    CHECK(!world.serveOne());

    world.wakeUp();
    world.stopForPause();
    world.serveAll();
    CHECK(world.takeSummary() == Summary { "event:stopped:pause" });

    // One that comes in time is not.
    CHECK(ask(world, "continue") == Summary { "response:continue" });
    CHECK(world.leave());
    CHECK(ask(world, "pause") == Summary { "response:pause" });
    world.stopForPause();
    world.serveAll();
    static_cast<void>(world.takeSent());
    world.pass(std::chrono::seconds { 9 });
    world.serveAll();
    CHECK(world.takeSent().empty());
}

TEST_CASE("dap.SessionLogic: a pause made while a step runs is not lost to the step's stops", "[dap]")
{
    auto handlers = ScriptedHandlers {};
    auto world = running(handlers);
    CHECK(ask(world, "pause") == Summary { "response:pause" });
    // The step is not over, and would go on by a plan of its own, which uses the debugger's request up.
    handlers.verdict = Resume { .kind = ResumeKind::StepOver };
    world.stop(StopReason::Step);
    world.serveAll();
    CHECK(handlers.decisions == 0);
    CHECK(world.takeSummary() == Summary { "event:stopped:pause" });
}

TEST_CASE("dap.SessionLogic: a breakpoint set while a step runs does not end the step", "[dap]")
{
    auto handlers = ScriptedHandlers {};
    auto world = running(handlers);
    handlers.verdict = Resume { .kind = ResumeKind::StepOver };

    // The park falls on the step's own stop: the step goes on by its plan.
    CHECK(ask(world, "setBreakpoints").empty());
    world.stop(StopReason::Step);
    world.serveAll();
    CHECK(handlers.decisions == 1);
    CHECK(world.takeSummary() == Summary { "response:setBreakpoints" });
    CHECK(world.releasedBy() == ResumeKind::StepOver);
    CHECK(world.leave());

    // It falls between two of them: the engine keeps the step.
    CHECK(ask(world, "setBreakpoints").empty());
    world.stopForPause();
    world.serveAll();
    CHECK(world.takeSummary() == Summary { "response:setBreakpoints" });
    CHECK(world.releasedBy() == ResumeKind::Proceed);
}

TEST_CASE("dap.SessionLogic: a pause that meets another stop shows that one, or its own where that is none",
          "[dap]")
{
    auto handlers = ScriptedHandlers {};
    auto world = running(handlers);
    CHECK(ask(world, "pause") == Summary { "response:pause" });
    world.stop(StopReason::Breakpoint);
    world.serveAll();
    CHECK(world.takeSummary() == Summary { "event:stopped:breakpoint" });
    CHECK(ask(world, "continue") == Summary { "response:continue" });
    CHECK(world.leave());

    handlers.verdict = Resume { .kind = ResumeKind::Proceed };
    CHECK(ask(world, "pause") == Summary { "response:pause" });
    world.stop(StopReason::Breakpoint);
    world.serveAll();
    CHECK(world.takeSummary() == Summary { "event:stopped:pause" });
}

// ---------------------------------------------------------------------------------------------------------------
// The cases of the model.

TEST_CASE("dap.SessionLogic: a park is wanted and the guest ends", "[dap]")
{
    auto handlers = ScriptedHandlers {};
    auto world = running(handlers);
    CHECK(ask(world, "setBreakpoints").empty());
    CHECK(ask(world, "pause") == Summary { "response:pause" });
    world.end();
    world.serveAll();
    // The breakpoints are set on the free debugger; there is nothing to pause.
    CHECK(world.takeSummary() == Summary { "response:setBreakpoints" } + endOfProgram());
    CHECK(handlers.served == Summary { "setBreakpoints" });
    CHECK(ask(world, "setBreakpoints") == Summary { "response:setBreakpoints" });
}

TEST_CASE("dap.SessionLogic: the output is full and two requests come", "[dap]")
{
    auto handlers = ScriptedHandlers {};
    auto world = running(handlers, Limits { .outputWaiting = 1 });
    world.print("x");
    CHECK(world.guest() == GuestAt::RoomWait);
    static_cast<void>(world.request("terminate"));
    static_cast<void>(world.request("disconnect"));
    // The guest's thread is not held by its write: it comes to a turn.
    CHECK(world.serveOne());
    world.turn();
    CHECK(world.guest() == GuestAt::Done);
    world.serveAll();
    CHECK(world.takeSummary()
          == Summary { "response:terminate",
                       "event:output",
                       "event:exited",
                       "event:terminated",
                       "response:disconnect" });
    CHECK(world.logic().ended() == SessionEnd::Disconnected);
}

TEST_CASE("dap.SessionLogic: a guest that waits for room goes on once its output is sent", "[dap]")
{
    auto handlers = ScriptedHandlers {};
    auto world = running(handlers, Limits { .outputWaiting = 1 });
    world.print("x");
    CHECK(!world.hasRoom());
    world.serveAll();
    CHECK(world.hasRoom());
    world.wakeUp();
    world.print("y");
    // Nobody reads any more: the output is dropped, and the guest goes on all the same, to its end.
    world.hangUp();
    world.serveAll();
    CHECK(world.hasRoom());
    world.wakeUp();
    world.print("z");
    CHECK(world.guest() == GuestAt::Code);
    world.stopForPause();
    CHECK(world.guest() == GuestAt::Done);
}

TEST_CASE("dap.SessionLogic: a request comes while the gate is released", "[dap]")
{
    auto handlers = ScriptedHandlers {};
    auto world = stopped(handlers);
    CHECK(ask(world, "continue") == Summary { "response:continue" });
    REQUIRE(world.gate().state() == detail::GateState::Released);
    CHECK(ask(world, "setBreakpoints").empty());
    CHECK(world.leave());
    // The park was asked for anew.
    CHECK(world.gate().isParkWanted());
    CHECK(world.isPauseRequested());
    world.stopForPause();
    world.serveAll();
    CHECK(world.takeSummary() == Summary { "response:setBreakpoints" });
}

TEST_CASE("dap.SessionLogic: the program is terminated wherever it is", "[dap]")
{
    auto handlers = ScriptedHandlers {};

    SECTION("before it is loaded")
    {
        auto world = World { handlers };
        static_cast<void>(ask(world, "initialize"));
        static_cast<void>(ask(world, "launch"));
        CHECK(ask(world, "terminate")
              == Summary { "response:terminate", "error:launch:ending", "event:terminated" });
        // The guest's thread was in the launcher, and comes late.
        world.load();
        world.serveAll();
        CHECK(world.takeSummary().empty());
    }
    SECTION("before the start")
    {
        auto world = World { handlers };
        world.configure();
        static_cast<void>(world.takeSent());
        static_cast<void>(world.request("terminate"));
        CHECK(world.serveOne());
        // It was not told of the end yet.
        static_cast<void>(world.request("configurationDone"));
        world.serveAll();
        CHECK(world.takeSummary()
              == Summary { "response:terminate",
                           "error:launch:ending",
                           "event:terminated",
                           "error:configurationDone:wrongPhase" });
        CHECK(world.gate().state() == detail::GateState::Ended);
    }
    SECTION("before the start, and the session is not told of the end yet")
    {
        auto world = World { handlers };
        world.configure();
        static_cast<void>(world.takeSent());
        static_cast<void>(world.request("terminate"));
        CHECK(world.serveOne());
        world.serve(detail::RequestCame { .request = { .seq = 9, .command = "configurationDone" } });
        CHECK(world.takeSummary() == Summary { "response:terminate", "error:configurationDone:ending" });
    }
    SECTION("at a stop")
    {
        auto world = stopped(handlers);
        CHECK(ask(world, "terminate") == Summary { "response:terminate" });
        CHECK(handlers.resumes == 1);
        CHECK(world.leave());
        CHECK(world.guest() == GuestAt::Done);
        world.serveAll();
        CHECK(world.takeSummary() == endOfProgram());
    }
    SECTION("at a stop the session has not looked at")
    {
        auto world = running(handlers);
        static_cast<void>(world.request("terminate"));
        auto event = world.takeEvent();
        world.stop(StopReason::Breakpoint);
        world.serve(*std::move(event));
        world.serveAll();
        // It is not shown any more.
        CHECK(world.takeSummary() == Summary { "response:terminate" });
        CHECK(world.leave());
        CHECK(world.guest() == GuestAt::Done);
    }
    SECTION("between turns")
    {
        auto world = running(handlers);
        world.wait(GuestAt::HostWait);
        CHECK(ask(world, "terminate") == Summary { "response:terminate" });
        world.turn();
        CHECK(world.guest() == GuestAt::Done);
        world.serveAll();
        CHECK(world.takeSummary() == endOfProgram());
    }
    SECTION("parked between turns")
    {
        handlers.threadList.front().state = ThreadState::Waits;
        auto world = running(handlers);
        world.wait(GuestAt::HostWait);
        CHECK(ask(world, "pause") == Summary { "response:pause" });
        world.turn();
        world.serveAll();
        CHECK(world.takeSummary() == Summary { "event:stopped:pause" });
        CHECK(ask(world, "terminate") == Summary { "response:terminate" });
        CHECK(world.leave());
        CHECK(world.guest() == GuestAt::Done);
    }
    SECTION("in an atomic wait")
    {
        auto world = running(handlers);
        world.wait(GuestAt::AtomicWait);
        CHECK(ask(world, "terminate") == Summary { "response:terminate" });
        CHECK(world.isInterrupted());
    }
    SECTION("in an endless loop")
    {
        auto world = running(handlers);
        CHECK(ask(world, "terminate") == Summary { "response:terminate" });
        // The request is what an instruction stops for.
        REQUIRE(world.isPauseRequested());
        world.stopForPause();
        CHECK(world.guest() == GuestAt::Done);
    }
}

TEST_CASE("dap.SessionLogic: while the program is being ended, nothing touches it", "[dap]")
{
    auto handlers = ScriptedHandlers {};
    auto world = running(handlers);
    CHECK(ask(world, "setBreakpoints").empty());
    CHECK(ask(world, "terminate") == Summary { "response:terminate" });
    CHECK(ask(world, "setBreakpoints") == Summary { "error:setBreakpoints:ending" });
    CHECK(ask(world, "pause") == Summary { "error:pause:ending" });
    CHECK(ask(world, "stackTrace") == Summary { "error:stackTrace:ending" });
    CHECK(ask(world, "terminate") == Summary { "response:terminate" });
    CHECK(handlers.served.empty());
    // What was kept aside is served when it has ended.
    world.stopForPause();
    world.serveAll();
    CHECK(world.takeSummary() == Summary { "response:setBreakpoints" } + endOfProgram());
}

TEST_CASE("dap.SessionLogic: a pause left standing by a park between turns is not shown", "[dap]")
{
    auto handlers = ScriptedHandlers {};
    handlers.threadList.front().state = ThreadState::Waits;
    handlers.threadList.front().waitsFor = "sleep";
    auto world = running(handlers);

    SECTION("after a pause was shown")
    {
        world.wait(GuestAt::HostWait);
        CHECK(ask(world, "pause") == Summary { "response:pause" });
        world.turn();
        world.serveAll();
        CHECK(world.takeSummary() == Summary { "event:stopped:pause" });
        CHECK(ask(world, "continue") == Summary { "response:continue" });
        CHECK(world.leave());
        CHECK(world.guest() == GuestAt::HostWait);
    }
    SECTION("after a breakpoint change")
    {
        world.wait(GuestAt::HostWait);
        CHECK(ask(world, "setBreakpoints").empty());
        world.turn();
        world.serveAll();
        CHECK(world.takeSummary() == Summary { "response:setBreakpoints" });
        CHECK(world.leave());
    }
    // The debugger's request stands, and stops the first instruction.
    REQUIRE(world.isPauseRequested());
    world.wakeUp();
    world.stopForPause();
    world.serveAll();
    CHECK(world.takeSummary().empty());
    CHECK(world.leave());
    CHECK(world.guest() == GuestAt::Code);
    CHECK(!world.isPauseRequested());
}

TEST_CASE("dap.SessionLogic: the stream ends in every state of the gate", "[dap]")
{
    auto handlers = ScriptedHandlers {};
    auto const hangUp = [](World& world) {
        world.hangUp();
        world.serveAll();
    };
    auto const hasEnded = [](World& world) {
        world.serveAll();
        return world.guest() == GuestAt::Done && world.logic().ended() == SessionEnd::StreamClosed;
    };

    SECTION("before anything was asked")
    {
        auto world = World { handlers };
        hangUp(world);
        CHECK(hasEnded(world));
        // There was no program.
        CHECK(world.takeSummary().empty());
    }
    SECTION("not started")
    {
        auto world = World { handlers };
        world.configure();
        hangUp(world);
        CHECK(hasEnded(world));
    }
    SECTION("running")
    {
        auto world = running(handlers);
        hangUp(world);
        CHECK(!world.logic().ended().has_value());
        world.stopForPause();
        CHECK(hasEnded(world));
    }
    SECTION("parked")
    {
        auto world = stopped(handlers);
        hangUp(world);
        CHECK(world.leave());
        CHECK(hasEnded(world));
    }
    SECTION("released")
    {
        auto world = stopped(handlers);
        static_cast<void>(ask(world, "continue"));
        hangUp(world);
        CHECK(world.leave());
        CHECK(hasEnded(world));
    }
    SECTION("ended")
    {
        auto world = running(handlers);
        world.end();
        world.serveAll();
        hangUp(world);
        CHECK(hasEnded(world));
    }
    SECTION("by a failure")
    {
        auto world = World { handlers };
        world.hangUp(StreamError::Failed);
        world.serveAll();
        CHECK(world.logic().ended() == SessionEnd::StreamFailed);
    }
}

TEST_CASE("dap.SessionLogic: a session ends once, for its first reason", "[dap]")
{
    auto handlers = ScriptedHandlers {};
    auto world = World { handlers };
    CHECK(ask(world, "disconnect") == Summary { "response:disconnect" });
    REQUIRE(world.logic().ended() == SessionEnd::Disconnected);
    // The reader tells of the stream that the session closed.
    world.serve(detail::StreamEnded { .error = StreamError::Closed });
    CHECK(world.logic().ended() == SessionEnd::Disconnected);
    CHECK(world.takeSummary().empty());
}

TEST_CASE("dap.SessionLogic: disconnect ends the program, and then the session", "[dap]")
{
    auto handlers = ScriptedHandlers {};
    auto world = running(handlers);
    world.wait(GuestAt::HostWait);
    CHECK(ask(world, "disconnect") == Summary { "response:disconnect" });
    // The stream stays open for the end of the program.
    CHECK(world.isStreamOpen());
    CHECK(!world.logic().ended().has_value());
    world.turn();
    world.serveAll();
    CHECK(world.takeSummary() == endOfProgram());
    CHECK(!world.isStreamOpen());
    CHECK(world.logic().ended() == SessionEnd::Disconnected);

    auto early = World { handlers };
    CHECK(ask(early, "disconnect") == Summary { "response:disconnect" });
    CHECK(early.logic().ended() == SessionEnd::Disconnected);
}

// ---------------------------------------------------------------------------------------------------------------
// A guest that waits for the host.

TEST_CASE("dap.SessionLogic: a pause in a wait shows a thread that waits, and only continue goes on", "[dap]")
{
    auto handlers = ScriptedHandlers {};
    handlers.threadList = { { .id = 1, .name = "main", .state = ThreadState::Waits, .waitsFor = "sleep" },
                            { .id = 2, .name = "b", .state = ThreadState::Waits },
                            { .id = 3, .name = "c", .state = ThreadState::Suspended } };
    auto world = running(handlers);
    world.wait(GuestAt::HostWait);
    CHECK(ask(world, "pause") == Summary { "response:pause" });
    world.turn();
    world.serveAll();
    auto const sent = world.takeSent();
    REQUIRE(sent.size() == 1);
    CHECK(json::write(sent[0]["body"])
          == R"({"reason":"pause","threadId":1,"allThreadsStopped":true,)"
             R"("description":"Paused while the program waits for the host"})");

    static_cast<void>(world.request("threads"));
    world.serveAll();
    CHECK(bodyOf(world)
          == R"json({"threads":[{"id":1,"name":"main (waits for sleep)"},)json"
             R"json({"id":2,"name":"b (waits for the host)"},{"id":3,"name":"c (suspended)"}]})json");
    // What a thread stands in is for the handlers to say.
    handlers.served.clear();
    CHECK(ask(world, "stackTrace") == Summary { "response:stackTrace" });
    CHECK(handlers.served == std::vector<std::string> { "stackTrace" });
    static_cast<void>(world.request("stackTrace", json::Object { { "threadId", 4 } }));
    world.serveAll();
    CHECK(world.takeSummary() == Summary { "error:stackTrace:wrongArgument" });
    for (auto const command: { "next", "scopes", "evaluate" })
        CHECK(ask(world, command) == Summary { std::format("error:{}:notStopped", command) });
    // Breakpoints can be changed.
    CHECK(ask(world, "setBreakpoints") == Summary { "response:setBreakpoints" });
    CHECK(ask(world, "continue") == Summary { "response:continue" });
    CHECK(world.leave());
}

TEST_CASE("dap.SessionLogic: a pause in a wait shows the first thread where the one shown last is gone",
          "[dap]")
{
    auto handlers = ScriptedHandlers {};
    handlers.threadList = { { .id = 5, .name = "b", .state = ThreadState::Waits },
                            { .id = 7, .name = "c", .state = ThreadState::Suspended } };
    auto world = running(handlers);
    world.wait(GuestAt::HostWait);
    auto const shownNow = [&] {
        CHECK(ask(world, "pause") == Summary { "response:pause" });
        world.turn();
        world.serveAll();
        auto const sent = world.takeSent();
        REQUIRE(sent.size() == 1);
        return sent[0]["body"]["threadId"].asInteger();
    };
    // Nobody looked at a thread yet but the main one, which is not there.
    CHECK(shownNow() == 5);
    CHECK(ask(world, "continue", json::Object { { "threadId", 5 } }) == Summary { "response:continue" });
    CHECK(world.leave());
    // The one shown is there still, and no longer the first.
    std::ranges::reverse(handlers.threadList);
    CHECK(shownNow() == 5);
    CHECK(ask(world, "continue", json::Object { { "threadId", 5 } }) == Summary { "response:continue" });
    CHECK(world.leave());
    handlers.threadList.pop_back();
    CHECK(shownNow() == 7);
}

TEST_CASE("dap.SessionLogic: a pause between turns stops a ready thread at its next instruction", "[dap]")
{
    auto handlers = ScriptedHandlers {};
    handlers.threadList = { { .id = 1, .name = "main", .state = ThreadState::Waits },
                            { .id = 2, .name = "b", .state = ThreadState::Ready } };
    auto world = running(handlers);
    world.wait(GuestAt::HostWait);
    CHECK(ask(world, "pause") == Summary { "response:pause" });
    world.turn();
    world.serveAll();
    CHECK(world.takeSummary().empty());
    CHECK(world.leave());
    // It is wanted as before, so that it is shown too where the thread waits again before it runs.
    CHECK(world.gate().isParkWanted());
    world.wakeUp();
    world.stopForPause();
    world.serveAll();
    CHECK(world.takeSummary() == Summary { "event:stopped:pause" });
}

// ---------------------------------------------------------------------------------------------------------------
// Bounds and cancellation.

TEST_CASE("dap.SessionLogic: no more requests wait for a park than may", "[dap]")
{
    auto handlers = ScriptedHandlers {};
    auto world = running(handlers);
    for (auto const count: std::views::iota(std::size_t { 1 }, std::size_t { 65 }))
    {
        CHECK(ask(world, "setBreakpoints").empty());
        CHECK(world.logic().waiting().size() == count);
    }
    CHECK(ask(world, "setBreakpoints") == Summary { "error:setBreakpoints:busy" });
    // A pause keeps no request, only the wish.
    CHECK(ask(world, "pause") == Summary { "response:pause" });
    // The end is no such request.
    CHECK(ask(world, "terminate") == Summary { "response:terminate" });
}

TEST_CASE("dap.SessionLogic: a pause that the program's end overtakes comes to nothing", "[dap]")
{
    auto handlers = ScriptedHandlers {};
    auto world = running(handlers);
    CHECK(ask(world, "pause") == Summary { "response:pause" });
    world.end();
    world.serveAll();
    CHECK(world.takeSummary() == endOfProgram());
    CHECK(!world.logic().isPauseWanted());
}

TEST_CASE("dap.SessionLogic: a request that waits is cancelled, wherever it waits", "[dap]")
{
    auto handlers = ScriptedHandlers {};
    auto world = running(handlers);
    auto const first = world.request("setFunctionBreakpoints");
    auto const change = world.request("setBreakpoints");
    world.serveAll();
    auto const cancel = [](int64_t seq) {
        return json::Object { { "requestId", seq } };
    };
    CHECK(ask(world, "cancel", cancel(first))
          == Summary { "error:setFunctionBreakpoints:cancelled", "response:cancel" });
    CHECK(ask(world, "cancel", cancel(999)) == Summary { "response:cancel" });
    CHECK(ask(world, "cancel", json::Object {}) == Summary { "response:cancel" });
    CHECK(world.logic().waiting().size() == 1);
    CHECK(world.logic().waiting().front().seq == change);

    // One the session has not taken yet.
    auto const next = world.request("threads");
    CHECK(ask(world, "cancel", cancel(next)) == Summary { "error:threads:cancelled", "response:cancel" });

    world.stopForPause();
    world.serveAll();
    CHECK(world.takeSummary() == Summary { "response:setBreakpoints" });
}
