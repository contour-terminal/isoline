// SPDX-License-Identifier: Apache-2.0
//
// Breakpoints: what becomes of those a client asks for, over the debug guests and without running them, and
// what a client sees of them in whole sessions on the real engine.
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/dap/Address.hpp>
#include <isoline/dap/Limits.hpp>
#include <isoline/dap/Session.hpp>
#include <isoline/dap/detail/Breakpoints.hpp>
#include <isoline/dap/detail/HitCondition.hpp>
#include <isoline/dap/detail/ModuleView.hpp>
#include <isoline/dap/testing/BreakpointsRequest.hpp>
#include <isoline/dap/testing/Editor.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/json/Value.hpp>
#include <isoline/json/Writer.hpp>
#include <isoline/symbols/DwarfSymbols.hpp>
#include <isoline/symbols/testing/LiveGuest.hpp>
#include <isoline/symbols/testing/TestModule.hpp>

using namespace isoline::dap;
using detail::AskedBreakpoint;
using detail::BreakpointGroup;
using detail::BreakpointKind;
using detail::BreakpointState;
using detail::HitCondition;
using isoline::dap::testing::atFunctions;
using isoline::dap::testing::atLine;
using isoline::dap::testing::BreakpointsRequest;
using isoline::dap::testing::Editor;
using isoline::dap::testing::isSuccess;
using isoline::dap::testing::stopAt;
using isoline::dap::testing::textAt;
using isoline::dap::testing::threadOne;
using isoline::symbols::testing::lineWith;
namespace json = isoline::json;

namespace
{

using Texts = std::vector<std::string>;

/// The breakpoints of a session over one debug guest, which does not run.
class Rig
{
  public:
    explicit Rig(std::string_view guest, Limits const& limits = {}):
        _guest { guest }, _modules { viewsOf(_guest) }, breakpoints { _guest.debugger(), _modules, limits }
    {
    }

    /// Sets breakpoints on lines of a file of the guests.
    [[nodiscard]] std::vector<BreakpointState> setLines(std::string_view file,
                                                        std::vector<AskedBreakpoint> const& asked)
    {
        return breakpoints.replace({ .kind = BreakpointKind::Line, .file = std::format("/guest/{}", file) },
                                   asked);
    }

    /// Sets breakpoints of another kind.
    [[nodiscard]] std::vector<BreakpointState> set(BreakpointKind kind,
                                                   std::vector<AskedBreakpoint> const& asked)
    {
        return breakpoints.replace({ .kind = kind }, asked);
    }

  private:
    [[nodiscard]] static std::vector<detail::ModuleView> viewsOf(isoline::symbols::testing::LiveGuest& guest)
    {
        auto map = isoline::debug::CodeMap::of(guest.module()).value();
        auto views = std::vector<detail::ModuleView> {};
        views.push_back({ .name = "guest",
                          .module = guest.module(),
                          .map = map,
                          .symbols = isoline::symbols::DwarfSymbols::create(map).value() });
        return views;
    }

    isoline::symbols::testing::LiveGuest _guest;
    std::vector<detail::ModuleView> _modules;

  public:
    detail::Breakpoints breakpoints;
};

[[nodiscard]] bool isSet(BreakpointState const& state)
{
    return state.set == BreakpointState::Set::Yes;
}

/// A request for breakpoints that are written out.
[[nodiscard]] json::Object listOf(json::Array breakpoints)
{
    return { { "breakpoints", std::move(breakpoints) } };
}

/// The answer to a request for breakpoints, one text for each.
[[nodiscard]] Texts answered(Editor& editor, BreakpointsRequest const& request)
{
    auto const answer = editor.ask(request.command, request.arguments);
    INFO(json::write(answer));
    CHECK(isSuccess(answer));
    auto texts = Texts {};
    auto const* const list = answer["body"]["breakpoints"].asArray();
    REQUIRE(list != nullptr);
    for (auto const& each: *list)
        texts.push_back(json::write(each));
    return texts;
}

/// The answer for a breakpoint of inlined.cpp that is set.
/// @param line Its line; empty where its places are on several.
[[nodiscard]] std::string setText(int id, std::string_view line, std::string_view address)
{
    return std::format(
        R"({{"verified":true,"id":{},"source":{{"name":"inlined.cpp","path":"/guest/inlined.cpp"}},)"
        R"({}"instructionReference":"{}"}})",
        id,
        line.empty() ? std::string {} : std::format(R"("line":{},)", line),
        address);
}

/// The answer for a breakpoint that is not set.
[[nodiscard]] std::string failedText(int id, std::string_view message)
{
    return std::format(R"({{"verified":false,"id":{},"message":"{}","reason":"failed"}})", id, message);
}

/// Continues until the program ends.
/// @return How often it stopped.
[[nodiscard]] int stopsToTheEnd(Editor& editor)
{
    auto stops = 0;
    while (true)
    {
        CHECK(isSuccess(editor.ask("continue", threadOne())));
        auto const message = editor.await("the end or a stop", [](json::Value const& each) {
            return each["event"].asString() == "terminated" || each["event"].asString() == "stopped";
        });
        if (message["event"].asString() == "terminated")
            return stops;
        ++stops;
    }
}

} // namespace

// ---------------------------------------------------------------------------------------------------------------
// Conditions on hits, and addresses.

TEST_CASE("dap.HitCondition: a number behind an operator, or alone", "[dap]")
{
    struct Row
    {
        std::string_view text;
        std::vector<uint64_t> holds; ///< Of the hits 1 to 6.
    };
    for (auto const& row: std::vector<Row> { { "3", { 3, 4, 5, 6 } },
                                             { ">= 3", { 3, 4, 5, 6 } },
                                             { "> 3", { 4, 5, 6 } },
                                             { " ==3 ", { 3 } },
                                             { "<3", { 1, 2 } },
                                             { "<= 3", { 1, 2, 3 } },
                                             { "%3", { 3, 6 } },
                                             { "% 1", { 1, 2, 3, 4, 5, 6 } },
                                             { "0", { 1, 2, 3, 4, 5, 6 } } })
    {
        INFO(row.text);
        auto const condition = HitCondition::read(row.text);
        REQUIRE(condition.has_value());
        auto held = std::vector<uint64_t> {};
        for (auto const hit: std::views::iota(uint64_t { 1 }, uint64_t { 7 }))
            if (condition->holds(hit))
                held.push_back(hit);
        CHECK(held == row.holds);
    }
    for (auto const text:
         { "", " ", "%", "% 0", "x", "3 x", "-1", "= 3", "=> 3", "3.5", "99999999999999999999" })
    {
        INFO(text);
        CHECK(!HitCondition::read(text).has_value());
    }
}

TEST_CASE("dap.Address: a reference is read back, and what is none is refused", "[dap]")
{
    CHECK(codeAddressOf("0x100000012") == CodeAddress { .module = 1, .offset = 0x12 });
    CHECK(codeAddressOf("0X2FFFFFFFF") == CodeAddress { .module = 2, .offset = 0xFFFF'FFFF });
    CHECK(codeAddressOf("4294967314") == CodeAddress { .module = 1, .offset = 0x12 });
    // No module, a data address, and no numbers.
    for (auto const text:
         { "0x12", "0x10000000000012", "0x", "", "main", "0x1000000g0", "-1", " 0x100000012" })
    {
        INFO(text);
        CHECK(!codeAddressOf(text).has_value());
    }
}

// ---------------------------------------------------------------------------------------------------------------
// What becomes of a breakpoint.

TEST_CASE("dap.Breakpoints: one that cannot be set says why", "[dap]")
{
    struct Row
    {
        BreakpointGroup group;
        AskedBreakpoint asked;
        std::string_view message;
    };
    auto const inFile = [](std::string_view file) {
        return BreakpointGroup { .kind = BreakpointKind::Line, .file = std::string { file } };
    };
    auto rig = Rig { "inlined-o2-v5" };
    for (auto const& row: std::vector<Row> {
             { inFile("/guest/nowhere.cpp"), { .line = 1 }, "the debug information has no such file" },
             { inFile("/guest/inlined.cpp"), { .line = 9'999 }, "there is no code at this line or below it" },
             { inFile("/guest/inlined.cpp"), { .line = 0 }, "there is no line 0" },
             { inFile("/guest/inlined.cpp"), { .line = int64_t { 1 } << 32 }, "there is no line 4294967296" },
             { inFile("/guest/inlined.cpp"),
               { .line = 41, .hitCondition = "often" },
               "`often` is no condition on hits, which is one of N, >= N, > N, == N, < N, <= N or % N" },
             { { .kind = BreakpointKind::Function }, { .name = "nobody" }, "there is no function `nobody`" },
             { { .kind = BreakpointKind::Instruction }, {}, "it is not the address of an instruction" },
             { { .kind = BreakpointKind::Instruction },
               { .address = CodeAddress { .module = 2, .offset = 1 } },
               "no module of the program has this address" },
             { { .kind = BreakpointKind::Instruction },
               { .address = CodeAddress { .module = 1, .offset = 1 } },
               "there is no code at this address" } })
    {
        INFO(row.message);
        auto const states = rig.breakpoints.replace(row.group, std::span { &row.asked, 1 });
        REQUIRE(states.size() == 1);
        CHECK(!isSet(states.front()));
        CHECK(states.front().message == row.message);
        CHECK(states.front().id.has_value());
        CHECK(!states.front().address.has_value());
    }
}

TEST_CASE("dap.Breakpoints: those beyond the limits are not set, and say so", "[dap]")
{
    auto rig = Rig { "inlined-o2-v5", { .breakpointsOfRequest = 2, .breakpoints = 3 } };
    auto const line = int64_t { lineWith("inlined.cpp", "// stop: outer") };
    auto const three =
        std::vector<AskedBreakpoint> { { .line = line }, { .line = line + 1 }, { .line = line } };
    auto const states = rig.setLines("inlined.cpp", three);
    REQUIRE(states.size() == 3);
    CHECK(isSet(states[0]));
    CHECK(isSet(states[1]));
    CHECK(!isSet(states[2]));
    CHECK(!states[2].id.has_value());
    CHECK(states[2].message == "too many breakpoints: at most 2 are set at once, and 3 in all");
    // One more is left of all.
    auto const others = rig.set(BreakpointKind::Function, { { .name = "outer" }, { .name = "run" } });
    CHECK(isSet(others[0]));
    CHECK(!isSet(others[1]));
    // What goes makes room.
    CHECK(rig.setLines("inlined.cpp", {}).empty());
    CHECK(isSet(rig.set(BreakpointKind::Function, { { .name = "outer" }, { .name = "run" } })[1]));
}

TEST_CASE("dap.Breakpoints: one that is asked for again keeps its id and the count of its hits", "[dap]")
{
    auto rig = Rig { "inlined-o2-v5" };
    auto const line = int64_t { lineWith("inlined.cpp", "// stop: outer") };
    auto const third = AskedBreakpoint { .line = line, .hitCondition = "== 3" };
    auto const first = rig.setLines("inlined.cpp", { third });
    REQUIRE(isSet(first[0]));
    CHECK(int64_t { first[0].position.line } == line);
    auto const where = first[0].address.value();
    CHECK(rig.breakpoints.hit(where).ids.empty());
    CHECK(rig.breakpoints.hit(where).ids.empty());

    // Among others, in another order, and twice, of which one is new.
    auto const again = rig.setLines("inlined.cpp", { { .line = line + 1 }, third, third });
    CHECK(again[1].id == first[0].id);
    CHECK(again[0].id != first[0].id);
    CHECK(again[2].id != first[0].id);
    CHECK(again[2].id != again[0].id);
    auto const hit = rig.breakpoints.hit(where);
    CHECK(hit.ids == std::vector { first[0].id.value() });

    // Another condition is another breakpoint, whose count begins; and one that went is not the same again.
    auto const changed = rig.setLines("inlined.cpp", { { .line = line, .hitCondition = "== 1" } });
    CHECK(changed[0].id != first[0].id);
    CHECK(rig.breakpoints.hit(where).ids == std::vector { changed[0].id.value() });
    CHECK(rig.setLines("inlined.cpp", { third })[0].id != first[0].id);

    // Another file's are not touched, and none is left where all are cleared.
    CHECK(rig.setLines("other.cpp", {}).empty());
    CHECK(rig.breakpoints.hit(where).ids.empty());
    CHECK(rig.breakpoints.hit(where).ids.empty());
    CHECK(rig.breakpoints.hit(where).ids.size() == 1);
    CHECK(rig.setLines("inlined.cpp", {}).empty());
    CHECK(rig.breakpoints.hit(where).ids.empty());
}

TEST_CASE("dap.Breakpoints: all that are at an instruction are asked, and those that hold are named", "[dap]")
{
    auto rig = Rig { "shapes-o0-v4" };
    auto const function = rig.set(BreakpointKind::Function, { { .name = "sumOf" } });
    REQUIRE(isSet(function[0]));
    auto const where = function[0].address.value();
    auto const line = int64_t { function[0].position.line };
    auto const lines =
        rig.setLines("shapes.cpp", { { .line = line, .hitCondition = "2" }, { .line = line } });
    CHECK(lines[0].address == where);
    auto const instruction = rig.set(BreakpointKind::Instruction, { { .address = where } });
    CHECK(instruction[0].address == where);
    CHECK(int64_t { instruction[0].position.line } == line);

    auto const first = rig.breakpoints.hit(where);
    CHECK(first.ids
          == std::vector { function[0].id.value(), lines[1].id.value(), instruction[0].id.value() });
    CHECK(first.kind == BreakpointKind::Function);
    CHECK(rig.breakpoints.hit(where).ids.size() == 4);

    // The debugger's own goes with the last of them.
    CHECK(rig.set(BreakpointKind::Function, {}).empty());
    CHECK(rig.set(BreakpointKind::Instruction, {}).empty());
    auto const rest = rig.breakpoints.hit(where);
    CHECK(rest.ids.size() == 2);
    CHECK(rest.kind == BreakpointKind::Line);
    CHECK(rig.setLines("shapes.cpp", {}).empty());
    CHECK(rig.breakpoints.hit(where).ids.empty());
}

TEST_CASE("dap.Breakpoints: what is not known of a breakpoint stops the guest and is told", "[dap]")
{
    auto rig = Rig { "shapes-o0-v4" };
    auto const states = rig.set(BreakpointKind::Function,
                                { { .name = "sumOf", .condition = "factor > 1" },
                                  { .name = "sumOf", .logMessage = "here" },
                                  { .name = "sumOf", .hitCondition = "2", .logMessage = "here" } });
    auto const hit = rig.breakpoints.hit(states[0].address.value());
    CHECK(hit.ids == std::vector { states[0].id.value(), states[1].id.value() });
    REQUIRE(hit.notes.size() == 2);
    CHECK(hit.notes[0]
          == "breakpoint 1 stops here: whether `factor > 1` holds is not known, as conditions are not "
             "evaluated yet");
    CHECK(hit.notes[1] == "breakpoint 2 stops here: log messages are not written yet");
}

TEST_CASE("dap.Breakpoints: an address between instructions moves to the next one", "[dap]")
{
    auto rig = Rig { "shapes-o0-v4" };
    auto const where = rig.set(BreakpointKind::Function, { { .name = "sumOf" } })[0].address.value();
    auto const moved =
        rig.set(BreakpointKind::Instruction,
                { { .address = CodeAddress { .module = where.module, .offset = where.offset + 1 } } });
    REQUIRE(isSet(moved[0]));
    CHECK(moved[0].address->offset > where.offset);
    CHECK(rig.breakpoints.hit(*moved[0].address).ids.size() == 1);
}

// ---------------------------------------------------------------------------------------------------------------
// Sessions.

TEST_CASE("dap.Session: what is answered to breakpoints of each kind, word for word", "[dap]")
{
    auto editor = Editor {};
    editor.launch("inlined-o2-v5.wasm");
    CHECK(answered(editor, atLine("inlined.cpp", "// stop: innermost"))
          == Texts { setText(1, "30", "0x1000000a0") });
    CHECK(answered(editor, atFunctions({ "outer", "scaled", "nobody" }))
          == Texts { setText(2, "64", "0x1000000a0"),
                     setText(3, "", "0x100000190"),
                     failedText(4, "there is no function `nobody`") });
    CHECK(answered(editor,
                   { .command = "setInstructionBreakpoints",
                     .arguments =
                         listOf({ json::Object { { "instructionReference", "0x1000000a0" } },
                                  json::Object { { "instructionReference", "0x1000000a0" }, { "offset", 1 } },
                                  json::Object { { "instructionReference", "main" } } }) })
          == Texts { setText(5, "30", "0x1000000a0"),
                     setText(6, "29", "0x1000000a2"),
                     failedText(7, "it is not the address of an instruction") });
    // A comment, and behind it a line of nothing but an inlined call: the line used is the next with code of
    // its own.
    CHECK(answered(editor, atLine("inlined.cpp", "// shows: argument = 5"))
          == Texts { setText(8, "65", "0x1000000c7") });
}

TEST_CASE("dap.Session: a breakpoint on a line stops at every place of it, and as often as it is asked to",
          "[dap]")
{
    struct Row
    {
        std::string_view hitCondition;
        int stops;
    };
    auto const line = int64_t { lineWith("inlined.cpp", "// stop: looped") };
    for (auto const& row: std::vector<Row> { { "", 3 }, { "2", 2 }, { "% 2", 1 }, { "== 1", 1 } })
    {
        INFO(row.hitCondition);
        auto editor = Editor {};
        editor.run("inlined-o2-v5.wasm", { { "stopOnEntry", true } });
        CHECK(textAt(editor.event("stopped"), { "reason" }) == "entry");
        CHECK(isSuccess(
            editor.ask("setBreakpoints",
                       json::Object { { "source", json::Object { { "path", "/guest/inlined.cpp" } } },
                                      { "breakpoints",
                                        json::Array { json::Object {
                                            { "line", line }, { "hitCondition", row.hitCondition } } } } })));
        CHECK(stopsToTheEnd(editor) == row.stops);
    }
}

TEST_CASE("dap.Session: a stop names the breakpoints that hold there", "[dap]")
{
    auto editor = Editor {};
    editor.launch("shapes-o0-v4.wasm");
    auto const functions = editor.ask("setFunctionBreakpoints", atFunctions({ "sumOf" }).arguments);
    auto const* const list = functions["body"]["breakpoints"].asArray();
    REQUIRE(list != nullptr);
    CHECK(answered(editor,
                   { .command = "setInstructionBreakpoints",
                     .arguments = listOf({ json::Object {
                         { "instructionReference", textAt(list->front(), { "instructionReference" }) } } }) })
              .size()
          == 1);
    CHECK(isSuccess(editor.ask("configurationDone")));
    CHECK(
        json::write(editor.event("stopped"))
        == R"({"reason":"function breakpoint","threadId":1,"allThreadsStopped":true,"hitBreakpointIds":[1,2]})");
}

TEST_CASE("dap.Session: a step that ends at a breakpoint that does not hold is a step's stop", "[dap]")
{
    auto editor = Editor {};
    stopAt(editor, "shapes-o0-v4.wasm", atFunctions({ "sumOf" }));
    auto const next = int64_t { lineWith("shapes.cpp", "return sum * factor;") };
    CHECK(isSuccess(editor.ask("setBreakpoints",
                               json::Object { { "source", json::Object { { "path", "/guest/shapes.cpp" } } },
                                              { "breakpoints",
                                                json::Array { json::Object {
                                                    { "line", next }, { "hitCondition", "> 100" } } } } })));
    CHECK(isSuccess(editor.ask("next", threadOne())));
    CHECK(textAt(editor.event("stopped"), { "reason" }) == "step");
    auto const stack = editor.ask("stackTrace", threadOne());
    CHECK(json::write(stack["body"]).contains(std::format(R"("line":{})", next)));
}

TEST_CASE("dap.Session: a breakpoint is set and cleared while the program runs", "[dap]")
{
    for (auto const isCleared: { false, true })
    {
        INFO(isCleared);
        auto editor = Editor {};
        editor.run("works.wat", { { "stopOnEntry", true } });
        static_cast<void>(editor.event("stopped"));
        auto const stack = editor.ask("stackTrace", threadOne());
        auto const* const frames = stack["body"]["stackFrames"].asArray();
        REQUIRE(frames != nullptr);
        auto const call = textAt(frames->front(), { "instructionPointerReference" });
        CHECK(isSuccess(editor.ask("continue", threadOne())));
        // Behind the call that works on.
        auto const set = answered(
            editor,
            { .command = "setInstructionBreakpoints",
              .arguments = listOf({ json::Object { { "instructionReference", call }, { "offset", 2 } } }) });
        REQUIRE(set.size() == 1);
        CHECK(set.front().starts_with(R"({"verified":true)"));
        if (isCleared)
            CHECK(answered(editor, { .command = "setInstructionBreakpoints", .arguments = listOf({}) })
                      .empty());
        editor.finishWork();
        if (!isCleared)
        {
            CHECK(textAt(editor.event("stopped"), { "reason" }) == "instruction breakpoint");
            CHECK(isSuccess(editor.ask("continue", threadOne())));
        }
        static_cast<void>(editor.event("terminated"));
        CHECK(!editor.hasEvent("stopped"));
    }
}

TEST_CASE("dap.Session: a function without debug information is found by the module's names", "[dap]")
{
    auto editor = Editor {};
    editor.launch("returns.wat");
    CHECK(answered(editor, atFunctions({ "print", "run", "func[1]", "func[9]" }))
          == Texts { failedText(1, "returns.wat: the function is imported: its code is not in this module"),
                     R"({"verified":true,"id":2,"instructionReference":"0x100000034"})",
                     R"({"verified":true,"id":3,"instructionReference":"0x100000034"})",
                     failedText(4, "there is no function `func[9]`") });
    CHECK(answered(editor, atLine("shapes.cpp", "return sum * factor;"))
          == Texts { failedText(5, "no module of the program has debug information") });
    CHECK(isSuccess(editor.ask("configurationDone")));
    auto const stop = editor.event("stopped");
    CHECK(json::write(stop["hitBreakpointIds"]) == "[2,3]");
}

TEST_CASE("dap.Session: a request for breakpoints that is wrong changes none", "[dap]")
{
    auto editor = Editor {};
    editor.launch("shapes-o0-v4.wasm");
    CHECK(answered(editor, atFunctions({ "sumOf" })).size() == 1);
    struct Row
    {
        std::string_view command;
        json::Object arguments;
        std::string_view message;
    };
    auto const source = json::Object { { "path", "/guest/shapes.cpp" } };
    for (auto const& row: std::vector<Row> {
             { "setFunctionBreakpoints", listOf({ json::Object {} }), "a breakpoint has no `name`" },
             { "setFunctionBreakpoints",
               listOf({ json::Object { { "name", "x" }, { "condition", 1 } } }),
               "the `condition` of a breakpoint is no text" },
             { "setInstructionBreakpoints",
               listOf({ json::Object {} }),
               "a breakpoint has no `instructionReference`" },
             { "setBreakpoints",
               { { "source", source }, { "breakpoints", json::Array { json::Object {} } } },
               "a breakpoint has no `line`" },
             { "setBreakpoints",
               { { "source", source }, { "lines", json::Array { "x" } } },
               "one of the `lines` is no number" },
             { "setBreakpoints",
               { { "source", json::Object { { "name", "shapes.cpp" } } } },
               "the source has no `path`, and files are known by that alone" } })
        CHECK(textAt(editor.ask(row.command, row.arguments), { "message" }) == row.message);
    CHECK(isSuccess(editor.ask("configurationDone")));
    CHECK(textAt(editor.event("stopped"), { "reason" }) == "function breakpoint");
}

TEST_CASE("dap.Session: lines alone, as clients of old send them, are breakpoints too", "[dap]")
{
    auto editor = Editor {};
    editor.launch("shapes-o0-v4.wasm");
    auto const line = int64_t { lineWith("shapes.cpp", "return sum * factor;") };
    CHECK(answered(editor,
                   { .command = "setBreakpoints",
                     .arguments = { { "source", json::Object { { "path", "/guest/shapes.cpp" } } },
                                    { "lines", json::Array { json::Value { line } } } } })
              .front()
              .starts_with(R"({"verified":true)"));
}

TEST_CASE("dap.Session: the lines that can have a breakpoint", "[dap]")
{
    auto editor = Editor {};
    editor.launch("shapes-o0-v4.wasm");
    auto const line = int64_t { lineWith("shapes.cpp", "return sum * factor;") };
    auto const locations = [&](std::string_view path, int64_t first, int64_t last) {
        auto const answer = editor.ask("breakpointLocations",
                                       json::Object { { "source", json::Object { { "path", path } } },
                                                      { "line", first },
                                                      { "endLine", last } });
        CHECK(isSuccess(answer));
        return json::write(answer["body"]);
    };
    CHECK(locations("/guest/shapes.cpp", line - 1, line + 2)
          == std::format(R"({{"breakpoints":[{{"line":{}}},{{"line":{}}}]}})", line - 1, line));
    CHECK(locations("/guest/shapes.cpp", line, line - 1) == R"({"breakpoints":[]})");
    CHECK(locations("/guest/nowhere.cpp", 1, 100) == R"({"breakpoints":[]})");
}

TEST_CASE("dap.Session: a condition that is not evaluated stops the program and says so", "[dap]")
{
    auto editor = Editor {};
    editor.launch("shapes-o0-v4.wasm");
    CHECK(answered(editor,
                   { .command = "setFunctionBreakpoints",
                     .arguments =
                         listOf({ json::Object { { "name", "sumOf" }, { "condition", "factor == 0" } } }) })
              .size()
          == 1);
    CHECK(isSuccess(editor.ask("configurationDone")));
    editor.awaitOutput("console", "whether `factor == 0` holds is not known");
    CHECK(textAt(editor.event("stopped"), { "reason" }) == "function breakpoint");
}

TEST_CASE("dap.Session: what an exception is, at a trap and at a throw", "[dap]")
{
    auto trapped = Editor {};
    trapped.run("traps.wat");
    static_cast<void>(trapped.event("stopped"));
    auto const trap = trapped.ask("exceptionInfo", threadOne());
    CHECK(json::write(trap["body"])
          == R"({"exceptionId":"trap","description":"unreachable","breakMode":"always"})");

    auto thrown = Editor {};
    thrown.launch("catching-o0-v5.wasm");
    CHECK(isSuccess(thrown.ask("setExceptionBreakpoints",
                               json::Object { { "filters", json::Array { json::Value { "throw" } } } })));
    CHECK(isSuccess(thrown.ask("configurationDone")));
    static_cast<void>(thrown.event("stopped"));
    auto const exception = thrown.ask("exceptionInfo", threadOne());
    CHECK(json::write(exception["body"])
          == R"-({"exceptionId":"tag[0]","description":"an exception is thrown: tag[0] (0)",)-"
             R"("breakMode":"always"})");
    CHECK(isSuccess(thrown.ask("next", threadOne())));
    CHECK(textAt(thrown.event("stopped"), { "reason" }) == "step");
    CHECK(textAt(thrown.ask("exceptionInfo", threadOne()), { "message" })
          == "the program did not stop for an exception");
}

TEST_CASE("dap.Session: a component stops at a breakpoint, and a step continued from in its wait is over",
          "[dap]")
{
    auto editor = Editor {};
    stopAt(editor, "command sleep", atFunctions({ "main" }));
    CHECK(isSuccess(editor.ask("setFunctionBreakpoints", atFunctions({}).arguments)));
    // Steps until one is in the wait. The pause may come before it is there: then it ends that step.
    auto isInWait = false;
    for ([[maybe_unused]] auto const step: std::views::iota(0, 100))
        if (!isInWait)
        {
            CHECK(isSuccess(editor.ask("next", threadOne())));
            CHECK(isSuccess(editor.ask("pause", threadOne())));
            static_cast<void>(editor.event("stopped"));
            auto const stack = editor.ask("stackTrace", threadOne());
            isInWait = json::write(stack["body"]).contains("waits for the host");
        }
    CHECK(isInWait);
    // The step is still the engine's, and ends behind the sleep.
    editor.endSleep();
    CHECK(isSuccess(editor.ask("continue", threadOne())));
    static_cast<void>(editor.event("terminated"));
    CHECK(!editor.hasEvent("stopped"));
}
