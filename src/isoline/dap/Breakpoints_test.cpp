// SPDX-License-Identifier: Apache-2.0
//
// Breakpoints: what becomes of those a client asks for, over the debug guests and without running them, and
// what a client sees of them in whole sessions on the real engine.
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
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
#include <isoline/dap/detail/ClientFiles.hpp>
#include <isoline/dap/detail/HitCondition.hpp>
#include <isoline/dap/detail/HitFrame.hpp>
#include <isoline/dap/detail/LogMessage.hpp>
#include <isoline/dap/detail/ModuleView.hpp>
#include <isoline/dap/testing/BreakpointsRequest.hpp>
#include <isoline/dap/testing/Editor.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/json/Value.hpp>
#include <isoline/json/Writer.hpp>
#include <isoline/symbols/DwarfSymbols.hpp>
#include <isoline/symbols/Expression.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/WasmSymbols.hpp>
#include <isoline/symbols/testing/EmptySource.hpp>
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

/// A debug guest as a module of a program.
struct RigModule
{
    std::string_view guest;                ///< Its name.
    std::string_view directory = "/guest"; ///< Where the client has its sources.
};

/// A frame of which nothing is known but numbers.
class UnknownFrame final: public detail::IHitFrame
{
  public:
    [[nodiscard]] std::expected<isoline::symbols::ExpressionResult, std::string> evaluate(
        isoline::symbols::Expression const& expression,
        isoline::symbols::SourcePosition const& /*line*/) override
    {
        auto const text = expression.text();
        if (text != "0" && text != "1")
            return std::unexpected { std::format("no `{}` #{}", text, ++_asked) };
        return isoline::symbols::ExpressionResult { std::nullopt, std::string { text }, text == "1", "" };
    }

  private:
    int _asked = 0; ///< How often there was no answer; each is another reason.
};

/// The breakpoints of a session over debug guests, which do not run.
class Rig
{
  public:
    explicit Rig(std::string_view guest, Limits const& limits = {}):
        Rig { std::vector<RigModule> { { .guest = guest } }, limits }
    {
    }
    explicit Rig(std::vector<RigModule> const& modules, Limits const& limits = {}):
        _guests { guestsOf(modules) },
        _modules { viewsOf(modules, _guests) },
        files { _modules },
        breakpoints { _guests.front()->debugger(), _modules, files, limits }
    {
    }

    /// The guest comes to an instruction.
    [[nodiscard]] detail::BreakpointHit hit(CodeAddress const& where)
    {
        return breakpoints.hit(where, _frame);
    }

    /// Sets breakpoints on lines of a file of the guests.
    [[nodiscard]] std::vector<BreakpointState> setLines(std::string_view file,
                                                        std::vector<AskedBreakpoint> const& asked)
    {
        return setLinesOf(std::format("/guest/{}", file), asked);
    }

    /// Sets breakpoints on lines of the file of a path.
    [[nodiscard]] std::vector<BreakpointState> setLinesOf(std::string_view path,
                                                          std::vector<AskedBreakpoint> const& asked)
    {
        return breakpoints.replace({ .kind = BreakpointKind::Line, .file = std::string { path } }, asked);
    }

    /// Sets breakpoints of another kind.
    [[nodiscard]] std::vector<BreakpointState> set(BreakpointKind kind,
                                                   std::vector<AskedBreakpoint> const& asked)
    {
        return breakpoints.replace({ .kind = kind }, asked);
    }

  private:
    using Guests = std::vector<std::unique_ptr<isoline::symbols::testing::LiveGuest>>;

    [[nodiscard]] static Guests guestsOf(std::vector<RigModule> const& modules)
    {
        auto guests = Guests {};
        for (auto const& each: modules)
            guests.push_back(std::make_unique<isoline::symbols::testing::LiveGuest>(each.guest));
        return guests;
    }

    [[nodiscard]] static std::vector<detail::ModuleView> viewsOf(std::vector<RigModule> const& modules,
                                                                 Guests const& guests)
    {
        auto views = std::vector<detail::ModuleView> {};
        for (auto const index: std::views::iota(std::size_t { 0 }, modules.size()))
        {
            auto const map = isoline::debug::CodeMap::of(guests[index]->module()).value();
            auto options = isoline::symbols::SymbolOptions {};
            options.prefixes.push_back(
                { .debugInformation = "/guest", .client = std::string { modules[index].directory } });
            views.push_back({ .name = std::string { modules[index].guest },
                              .module = guests[index]->module(),
                              .map = map,
                              .symbols = isoline::symbols::DwarfSymbols::create(map, options).value() });
        }
        return views;
    }

    Guests _guests;
    std::vector<detail::ModuleView> _modules;
    UnknownFrame _frame {};

  public:
    detail::ClientFiles files;
    detail::Breakpoints breakpoints;
};

/// The two modules of loops.c, compiled in two directories, in either order: the person's own, whose line 15
/// has no code before 17, and another's, whose has.
[[nodiscard]] std::vector<std::vector<RigModule>> ownAndOther()
{
    auto const own = RigModule { .guest = "loops-o2-v5", .directory = "/home/me/app" };
    auto const other = RigModule { .guest = "loops-o0-v4", .directory = "/home/me/dep" };
    return { { own, other }, { other, own } };
}

/// The number of a module of a program (CodeAddress::module).
[[nodiscard]] uint32_t numberOf(std::vector<RigModule> const& modules, std::string_view guest)
{
    return static_cast<uint32_t>(std::ranges::find(modules, guest, &RigModule::guest) - modules.begin()) + 1;
}

/// A source of one file that answers the first line alone, and with no place.
class CurtSource final: public isoline::symbols::testing::EmptySource
{
  public:
    [[nodiscard]] std::vector<std::string> files() override { return { "/a.c" }; }
    [[nodiscard]] std::vector<
        std::expected<isoline::symbols::BreakpointPlaces, isoline::symbols::SymbolError>>
    placesOf(std::string_view /*path*/, std::span<uint32_t const> /*lines*/) override
    {
        return { isoline::symbols::BreakpointPlaces { .position = { .path = "/a.c", .line = 1 } } };
    }
};

/// A source that has a file it does not list, as one whose list is too large.
class UnlistedSource final: public isoline::symbols::testing::EmptySource
{
  public:
    explicit UnlistedSource(isoline::debug::CodeLocation const& where) noexcept: _where { where } {}

    [[nodiscard]] std::vector<
        std::expected<isoline::symbols::BreakpointPlaces, isoline::symbols::SymbolError>>
    placesOf(std::string_view path, std::span<uint32_t const> lines) override
    {
        auto const position =
            isoline::symbols::SourcePosition { .path = std::string { path }, .line = lines.front() };
        return { lines.size(),
                 isoline::symbols::BreakpointPlaces {
                     .position = position, .places = { { .location = _where, .position = position } } } };
    }

  private:
    isoline::debug::CodeLocation _where;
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

/// Breakpoints on a line of loops.c.
[[nodiscard]] BreakpointsRequest onLoopLine(std::string_view text, std::vector<json::Object> all)
{
    auto list = json::Array {};
    for (auto& each: all)
    {
        each.set("line", int64_t { lineWith("loops.c", text) });
        list.emplace_back(std::move(each));
    }
    return { .command = "setBreakpoints",
             .arguments = { { "source", json::Object { { "path", "/guest/loops.c" } } },
                            { "breakpoints", std::move(list) } } };
}

/// Launches a program with breakpoints, and lets it run.
void runWith(Editor& editor, std::string_view program, BreakpointsRequest const& request)
{
    editor.launch(program);
    for (auto const& state: answered(editor, request))
        CHECK(state.contains(R"("verified":true)"));
    CHECK(isSuccess(editor.ask("configurationDone")));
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
             { { .kind = BreakpointKind::Function },
               { .name = "nobody" },
               "no function `nobody` has code: there is none of that name, or the compiler left nothing of "
               "it; "
               "set a breakpoint on a line that calls it instead" },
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
    CHECK(rig.hit(where).ids.empty());
    CHECK(rig.hit(where).ids.empty());

    // Among others, in another order, and twice, of which one is new.
    auto const again = rig.setLines("inlined.cpp", { { .line = line + 1 }, third, third });
    CHECK(again[1].id == first[0].id);
    CHECK(again[0].id != first[0].id);
    CHECK(again[2].id != first[0].id);
    CHECK(again[2].id != again[0].id);
    auto const hit = rig.hit(where);
    CHECK(hit.ids == std::vector { first[0].id.value() });

    // Another condition is another breakpoint, whose count begins; and one that went is not the same again.
    auto const changed = rig.setLines("inlined.cpp", { { .line = line, .hitCondition = "== 1" } });
    CHECK(changed[0].id != first[0].id);
    CHECK(rig.hit(where).ids == std::vector { changed[0].id.value() });
    CHECK(rig.setLines("inlined.cpp", { third })[0].id != first[0].id);

    // Another file's are not touched, and none is left where all are cleared.
    CHECK(rig.setLines("other.cpp", {}).empty());
    CHECK(rig.hit(where).ids.empty());
    CHECK(rig.hit(where).ids.empty());
    CHECK(rig.hit(where).ids.size() == 1);
    CHECK(rig.setLines("inlined.cpp", {}).empty());
    CHECK(rig.hit(where).ids.empty());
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

    auto const first = rig.hit(where);
    CHECK(first.ids
          == std::vector { function[0].id.value(), lines[1].id.value(), instruction[0].id.value() });
    CHECK(first.kind == BreakpointKind::Function);
    CHECK(rig.hit(where).ids.size() == 4);

    // The debugger's own goes with the last of them.
    CHECK(rig.set(BreakpointKind::Function, {}).empty());
    CHECK(rig.set(BreakpointKind::Instruction, {}).empty());
    auto const rest = rig.hit(where);
    CHECK(rest.ids.size() == 2);
    CHECK(rest.kind == BreakpointKind::Line);
    CHECK(rig.setLines("shapes.cpp", {}).empty());
    CHECK(rig.hit(where).ids.empty());
}

TEST_CASE("dap.Breakpoints: a condition, then the hits, then the log message of each breakpoint are asked",
          "[dap]")
{
    auto rig = Rig { "shapes-o0-v4" };
    auto const states = rig.set(BreakpointKind::Function,
                                { { .name = "sumOf", .condition = "0", .logMessage = "never" },
                                  { .name = "sumOf", .condition = "1" },
                                  { .name = "sumOf", .hitCondition = "2", .logMessage = "x is {1}" },
                                  { .name = "sumOf", .condition = "0", .hitCondition = "1" } });
    auto const where = states[0].address.value();
    auto const first = rig.hit(where);
    CHECK(first.ids == std::vector { states[1].id.value() });
    CHECK(first.notes.empty());
    CHECK(first.description.empty());
    auto const second = rig.hit(where);
    CHECK(second.ids == first.ids);
    REQUIRE(second.notes.size() == 1);
    CHECK(second.notes[0].text == "x is 1");
    CHECK(second.notes[0].position.line == states[2].position.line);
}

TEST_CASE("dap.Breakpoints: a condition that is not known to hold stops the guest, but at a log point, and "
          "is told once",
          "[dap]")
{
    auto rig = Rig { "shapes-o0-v4" };
    auto const states = rig.set(BreakpointKind::Function,
                                { { .name = "sumOf", .condition = "x", .hitCondition = "> 99" },
                                  { .name = "sumOf", .condition = "y", .logMessage = "never" },
                                  { .name = "sumOf", .condition = "1" } });
    auto const where = states[0].address.value();
    auto const textOf = [](int id, std::string_view what, std::string_view name, int asked) {
        return std::format("breakpoint {} {} here: whether `{}` holds is not known: no `{}` #{}",
                           id,
                           what,
                           name,
                           name,
                           asked);
    };
    auto told = std::size_t { 0 };
    for (auto const count: std::views::iota(0, 20))
    {
        auto const hit = rig.hit(where);
        CHECK(hit.ids == std::vector { states[0].id.value(), states[2].id.value() });
        auto const why = textOf(1, "stops", "x", (2 * count) + 1);
        CHECK(hit.description == why);
        if (!hit.notes.empty())
        {
            REQUIRE(hit.notes.size() == 2);
            CHECK(hit.notes[0].text == why);
            CHECK(hit.notes[1].text == textOf(2, "logs nothing", "y", (2 * count) + 2));
        }
        told += hit.notes.size();
    }
    // Each time there was another reason, and the console is not flooded with them.
    CHECK(told == 32);
}

TEST_CASE("dap.Breakpoints: a hit does not count where its condition is not known to hold", "[dap]")
{
    /// Knows nothing at first, and then that everything holds.
    class LateFrame final: public detail::IHitFrame
    {
      public:
        [[nodiscard]] std::expected<isoline::symbols::ExpressionResult, std::string> evaluate(
            isoline::symbols::Expression const& /*expression*/,
            isoline::symbols::SourcePosition const& /*line*/) override
        {
            if (_asked++ < 2)
                return std::unexpected { std::string { "not yet" } };
            return isoline::symbols::ExpressionResult { std::nullopt, "1", true, "" };
        }

      private:
        int _asked = 0;
    };
    auto rig = Rig { "shapes-o0-v4" };
    auto const where = rig.set(BreakpointKind::Function,
                               { { .name = "sumOf", .condition = "x", .hitCondition = "== 2" } })[0]
                           .address.value();
    auto frame = LateFrame {};
    auto stops = std::vector<bool> {};
    for ([[maybe_unused]] auto const turn: std::views::iota(0, 5))
        stops.push_back(!rig.breakpoints.hit(where, frame).ids.empty());
    CHECK(stops == std::vector { true, true, false, true, false });
}

TEST_CASE("dap.Breakpoints: a function that the compiler left nothing of is not said not to be there",
          "[dap]")
{
    auto rig = Rig { "inlined-o2-v5" };
    auto const states = rig.set(BreakpointKind::Function,
                                { { .name = "dropped" }, { .name = "innermost" }, { .name = "func[999]" } });
    CHECK(!isSet(states[0]));
    CHECK(states[0].message.starts_with("no function `dropped` has code: there is none of that name, or the "
                                        "compiler left nothing of it"));
    // One that is inlined everywhere has places in its copies.
    CHECK(isSet(states[1]));
    CHECK(states[2].message == "there is no function `func[999]`");
}

TEST_CASE("dap.Breakpoints: what cannot be read is refused when it is set", "[dap]")
{
    auto rig = Rig { "shapes-o0-v4" };
    struct Row
    {
        AskedBreakpoint asked;
        std::string_view message;
    };
    for (auto const& row:
         std::vector<Row> { { { .name = "sumOf", .condition = "factor = 1" },
                              "the condition cannot be read: column 8: assignments are not supported" },
                            { { .name = "sumOf", .condition = "a b", .hitCondition = "x", .logMessage = "{" },
                              "the condition cannot be read: column 3: an operator is missing here: before "
                              "`b`; `x` is no condition "
                              "on hits, which is one of N, >= N, > N, == N, < N, <= N or % N; the log "
                              "message cannot be read: "
                              "column 2: there is no expression" },
                            { { .name = "sumOf", .logMessage = "f is {factor} or {f(1)}" },
                              "the log message cannot be read: column 19: calls are not supported" },
                            { { .name = "sumOf", .logMessage = "f is {factor" },
                              "the log message cannot be read: column 13: the closing `}` is missing" } })
    {
        auto const state = rig.set(BreakpointKind::Function, { row.asked })[0];
        CHECK(!isSet(state));
        CAPTURE(state.message);
        CHECK(state.message.starts_with(row.message));
    }
    // Blanks are nothing.
    auto const plain = AskedBreakpoint { .name = "sumOf", .condition = " ", .hitCondition = "\t" };
    auto const state = rig.set(BreakpointKind::Function, { plain })[0];
    CHECK(isSet(state));
    CHECK(rig.hit(state.address.value()).ids.size() == 1);
}

TEST_CASE("dap.LogMessage: values stand where the braces were, cleaned and cut", "[dap]")
{
    /// Has a value for each expression: its text behind a control character.
    class Echo final: public detail::IHitFrame
    {
      public:
        [[nodiscard]] std::expected<isoline::symbols::ExpressionResult, std::string> evaluate(
            isoline::symbols::Expression const& expression,
            isoline::symbols::SourcePosition const& /*line*/) override
        {
            auto const text = std::string { expression.text() };
            if (text == "none")
                return std::unexpected { std::string { "no such name" } };
            return isoline::symbols::ExpressionResult {
                std::nullopt, "\n" + text, true, text == "two" ? "there are two" : ""
            };
        }
    };
    struct Row
    {
        std::string_view text;
        std::string_view written;
    };
    for (auto const& row:
         std::vector<Row> { { "plain", "plain" },
                            { "{a}", "?a" },
                            { "a={a}, b={b}.", "a=?a, b=?b." },
                            { R"(\{a} } \x {m["}"]})", R"({a} } \x ?m["}"])" },
                            { "{none}!", "{no such name}!" },
                            { "{two}!", "?two {there are two}!" },
                            { "123456789012345678901234", "123456789012345678901234" },
                            { "1234567890123456789012345", "123456789012345678901234..." },
                            { "12345678901234567890123\u00fc", "12345678901234567890123..." },
                            { "{long_long_long_long_long_long}", "?long_long_long_long_lon..." } })
    {
        INFO(row.text);
        auto const message = detail::LogMessage::read(row.text);
        REQUIRE(message.has_value());
        auto frame = Echo {};
        CHECK(message->written(frame, {}, 24) == row.written);
    }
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
    CHECK(rig.hit(*moved[0].address).ids.size() == 1);
}

// ---------------------------------------------------------------------------------------------------------------
// Files of several modules.

TEST_CASE("dap.Breakpoints: of several modules those count whose file has the path, whatever the lines",
          "[dap]")
{
    for (auto const& modules: ownAndOther())
    {
        INFO("first " << modules.front().guest);
        auto rig = Rig { modules };
        // Line 15 has code in the other's file alone, and is not meant there.
        for (auto const line: { 15, 17 })
        {
            auto const state = rig.setLinesOf("/home/me/app/loops.c", { { .line = line } })[0];
            CHECK(isSet(state));
            CHECK(state.address.value().module == numberOf(modules, "loops-o2-v5"));
            CHECK(state.position.path == "/home/me/app/loops.c");
            CHECK(state.position.line == 17);
            CHECK(state.message.empty());
        }
        // Nothing of it is in the other module, where the other file's line is.
        auto elsewhere = Rig { modules };
        auto const theirs =
            elsewhere.setLinesOf("/home/me/dep/loops.c", { { .line = 17 } })[0].address.value();
        CHECK(theirs.module == numberOf(modules, "loops-o0-v4"));
        CHECK(rig.hit(theirs).ids.empty());
        CHECK(elsewhere.hit(theirs).ids.size() == 1);
    }
}

TEST_CASE("dap.Breakpoints: a file that no module has by its path is the one that shares the most of its end",
          "[dap]")
{
    for (auto const& modules: ownAndOther())
    {
        INFO("first " << modules.front().guest);
        auto rig = Rig { modules };
        auto const state = rig.setLinesOf("/mnt/app/loops.c", { { .line = 15 } })[0];
        CHECK(isSet(state));
        CHECK(state.address.value().module == numberOf(modules, "loops-o2-v5"));
        // The answer is of the client's file, which an editor has open, and says which one was taken.
        CHECK(state.position.path == "/mnt/app/loops.c");
        CHECK(state.message
              == "taken for /home/me/app/loops.c, as the ends of the paths are alike: `sourceMap` of the "
                 "launch can "
                 "say where the files are");
        CHECK(rig.files.shown("/home/me/app/loops.c") == "/mnt/app/loops.c");
        CHECK(rig.files.shown("/home/me/dep/loops.c") == "/home/me/dep/loops.c");
    }
}

TEST_CASE("dap.Breakpoints: a path that fits two files alike is refused, but a mere name means both", "[dap]")
{
    for (auto const& modules: ownAndOther())
    {
        INFO("first " << modules.front().guest);
        auto rig = Rig { modules };
        auto const refused = rig.setLinesOf("/mnt/loops.c", { { .line = 17 } })[0];
        CHECK(!isSet(refused));
        CHECK(refused.message
              == "several files have such a path: /home/me/app/loops.c, /home/me/dep/loops.c; `sourceMap` of "
                 "the "
                 "launch can say which directory is meant");

        auto const state = rig.setLinesOf("loops.c", { { .line = 17 } })[0];
        CHECK(isSet(state));
        CHECK(state.message.starts_with("taken for /home/me/app/loops.c, /home/me/dep/loops.c, as"));
        for (auto const path: { "/home/me/app/loops.c", "/home/me/dep/loops.c" })
        {
            auto single = Rig { modules };
            auto const where = single.setLinesOf(path, { { .line = 17 } })[0].address.value();
            CHECK(rig.hit(where).ids == std::vector { state.id.value() });
        }
        // Neither file is called by a name that opens nothing.
        CHECK(rig.files.shown("/home/me/app/loops.c") == "/home/me/app/loops.c");
    }
}

TEST_CASE("dap.Breakpoints: of the modules that share a file those with the nearest line count", "[dap]")
{
    for (auto const& modules:
         std::vector<std::vector<RigModule>> { { { .guest = "loops-o2-v5" }, { .guest = "loops-o0-v4" } },
                                               { { .guest = "loops-o0-v4" }, { .guest = "loops-o2-v5" } } })
    {
        INFO("first " << modules.front().guest);
        auto rig = Rig { modules };
        auto const states = rig.setLines("loops.c", { { .line = 15 }, { .line = 17 } });
        CHECK(states[0].position.line == 15);
        CHECK(states[0].address.value().module == numberOf(modules, "loops-o0-v4"));
        // Line 17 is in both, and the breakpoint of 15 is not there.
        for (auto const& each: modules)
        {
            auto single = Rig { each.guest };
            auto where = single.setLines("loops.c", { { .line = 17 } })[0].address.value();
            where.module = numberOf(modules, each.guest);
            CHECK(rig.hit(where).ids == std::vector { states[1].id.value() });
        }
    }
}

TEST_CASE("dap.Breakpoints: every spelling of a client's path is of one group", "[dap]")
{
    auto rig = Rig { ownAndOther().front() };
    auto const first = rig.setLinesOf("/home/me/app/loops.c", { { .line = 17 } })[0];
    auto const again = rig.setLinesOf("/home/me/./dep//../app/loops.c", { { .line = 17 } })[0];
    CHECK(again.id == first.id);
    CHECK(again.position.path == "/home/me/./dep//../app/loops.c");
    CHECK(rig.setLinesOf("/home/me/app/./loops.c", {}).empty());
    CHECK(rig.hit(first.address.value()).ids.empty());

    // The letters of a path count, but not on Windows.
    auto const key = [](std::string_view path) {
        return detail::ClientFiles::keyOf(path);
    };
    CHECK(key("/Home/a.c") != key("/home/a.c"));
    CHECK(key(R"(c:\Work\A.c)") == key("C:/work/a.c"));
    CHECK(key(R"(\\server\Share\A.c)") == key(R"(\\SERVER\share\a.c)"));
}

TEST_CASE("dap.Breakpoints: two files of the client that lead to one of the program keep their breakpoints",
          "[dap]")
{
    struct Row
    {
        std::string_view one;
        std::string_view other;
        std::string_view shown; ///< How the program's file is called while both have breakpoints.
        std::vector<std::string_view>
            changes {}; ///< What it is called as both are set, and the other is cleared.
    };
    constexpr auto Program = std::string_view { "/guest/shapes.cpp" };
    constexpr auto Mine = std::string_view { "/home/me/guest/shapes.cpp" };
    for (auto const& row:
         std::vector<Row> { // The program's own file, and that of another program: in either order.
                            { Program, "/home/me/other/shapes.cpp", Program, {} },
                            { "/home/me/other/shapes.cpp", Program, Program, {} },
                            // Another program's beside the person's own copy, which fits better.
                            { Mine, "/home/me/other/shapes.cpp", Mine, { Mine } },
                            { "/home/me/other/shapes.cpp", Mine, Mine, { Mine, Program } },
                            // The program's own beside a copy.
                            { Mine, Program, Program, { Mine, Program, Mine } },
                            // Two checkouts of the program, none of which is where it was compiled.
                            { Mine, "/home/you/guest/shapes.cpp", Program, { Mine, Program, Mine } } })
    {
        INFO(row.one << " and " << row.other);
        auto rig = Rig { "shapes-o0-v4" };
        auto const line = int64_t { lineWith("shapes.cpp", "return sum * factor;") };
        auto const one = rig.setLinesOf(row.one, { { .line = line } })[0];
        auto const alone = rig.files.shown(std::string { Program });
        auto const other = rig.setLinesOf(row.other, { { .line = line } })[0];
        CHECK(isSet(one));
        CHECK(isSet(other));
        auto const where = one.address.value();
        CHECK(other.address == where);
        CHECK(rig.hit(where).ids == std::vector { one.id.value(), other.id.value() });
        CHECK(rig.files.shown(std::string { Program }) == row.shown);
        // Each is cleared by its own requests, and names nothing any more.
        CHECK(rig.setLinesOf(row.other, {}).empty());
        CHECK(rig.hit(where).ids == std::vector { one.id.value() });
        CHECK(rig.files.shown(std::string { Program }) == alone);
        CHECK(rig.setLinesOf(row.other, {}).empty());
        auto changes = Texts {};
        for (auto const name: row.changes)
            changes.push_back(std::format("{} is shown as {} from now on", Program, name));
        CHECK(rig.files.takeChanges() == changes);
        CHECK(rig.files.takeChanges().empty());
    }
}

TEST_CASE("dap.Breakpoints: a file is called by the client's path if that is more than a name alike", "[dap]")
{
    struct Row
    {
        std::string_view path;
        std::string_view shown;
    };
    for (auto const& row: std::vector<Row> { { "/home/me/guest/shapes.cpp", "/home/me/guest/shapes.cpp" },
                                             { "/home/me/shapes.cpp", "/guest/shapes.cpp" },
                                             { "shapes.cpp", "/guest/shapes.cpp" },
                                             { "/guest/./shapes.cpp", "/guest/./shapes.cpp" } })
    {
        INFO(row.path);
        auto rig = Rig { "shapes-o0-v4" };
        // A question names nothing.
        CHECK(rig.files.choose(row.path).files.size() == 1);
        CHECK(rig.files.shown("/guest/shapes.cpp") == "/guest/shapes.cpp");
        CHECK(isSet(rig.setLinesOf(row.path, { { .line = 189 } })[0]));
        CHECK(rig.files.shown("/guest/shapes.cpp") == row.shown);
    }
}

TEST_CASE("dap.Breakpoints: a source that cannot tell its files is asked for the path", "[dap]")
{
    auto guest = isoline::symbols::testing::LiveGuest { "shapes-o0-v4" };
    auto const map = isoline::debug::CodeMap::of(guest.module()).value();
    auto const where = guest.symbols().placesOfFunction("sumOf").value().places.front().location;
    auto views = std::vector<detail::ModuleView> {};
    views.push_back({ .name = "guest",
                      .module = guest.module(),
                      .map = map,
                      .symbols = std::make_unique<UnlistedSource>(where) });
    auto files = detail::ClientFiles { views };
    auto breakpoints = detail::Breakpoints { guest.debugger(), views, files, Limits {} };
    auto const asked = AskedBreakpoint { .line = 7 };
    auto const state =
        breakpoints.replace({ .kind = BreakpointKind::Line, .file = "/x/y.c" }, std::span { &asked, 1 })[0];
    CHECK(isSet(state));
    CHECK(state.message.empty());
    CHECK(state.position == isoline::symbols::SourcePosition { .path = "/x/y.c", .line = 7 });

    // Beside a module that is sure of the file it is not asked, but named.
    auto other = isoline::symbols::testing::LiveGuest { "loops-o0-v4" };
    auto const otherMap = isoline::debug::CodeMap::of(other.module()).value();
    views.push_back({ .name = "other",
                      .module = other.module(),
                      .map = otherMap,
                      .symbols = isoline::symbols::DwarfSymbols::create(otherMap).value() });
    for (auto const path: { "/guest/loops.c", "/home/me/guest/loops.c" })
    {
        auto const both = detail::ClientFiles { views }.choose(path);
        REQUIRE(both.files.size() == 1);
        CHECK(both.files.front().modules == std::vector { std::size_t { 1 } });
        CHECK(both.remark.starts_with("guest cannot tell whether it has the file"));
    }
}

TEST_CASE("dap.Breakpoints: what a source or the debugger refuses is told", "[dap]")
{
    using isoline::symbols::BreakpointPlaces;
    using isoline::symbols::SymbolError;
    using isoline::symbols::SymbolErrorCode;
    /// Answers every question alike.
    class OneAnswer final: public isoline::symbols::testing::EmptySource
    {
      public:
        explicit OneAnswer(std::expected<BreakpointPlaces, SymbolError> answer): _answer { std::move(answer) }
        {
        }
        [[nodiscard]] std::expected<isoline::symbols::FileFit, SymbolError> fitOf(
            std::string_view path) override
        {
            if (path == "/unread.c")
                return std::unexpected { SymbolError { .code = SymbolErrorCode::TooLarge } };
            return isoline::symbols::FileFit { .sharedParts = isoline::symbols::FileFit::SamePath,
                                               .files = { std::string { path } } };
        }
        [[nodiscard]] std::vector<std::expected<BreakpointPlaces, SymbolError>> placesOf(
            std::string_view /*path*/, std::span<uint32_t const> lines) override
        {
            return { lines.size(), _answer };
        }
        [[nodiscard]] std::expected<BreakpointPlaces, SymbolError> placesOfFunction(
            std::string_view /*name*/) override
        {
            return _answer;
        }

      private:
        std::expected<BreakpointPlaces, SymbolError> _answer;
    };
    auto guest = isoline::symbols::testing::LiveGuest { "shapes-o0-v4" };
    auto const good = guest.symbols().placesOfFunction("sumOf").value().places.front();
    auto const nowhere =
        isoline::symbols::BreakpointPlace { .location = { .function = 99'999, .offset = 1 } };
    auto const asked = [&](std::expected<BreakpointPlaces, SymbolError> answer,
                           BreakpointKind kind,
                           std::string const& file) {
        auto views = std::vector<detail::ModuleView> {};
        views.push_back({ .name = "guest",
                          .module = guest.module(),
                          .map = isoline::debug::CodeMap::of(guest.module()).value(),
                          .symbols = std::make_unique<OneAnswer>(std::move(answer)) });
        auto files = detail::ClientFiles { views };
        auto breakpoints = detail::Breakpoints { guest.debugger(), views, files, Limits {} };
        auto const one = AskedBreakpoint { .line = 1, .name = "f" };
        auto state = breakpoints.replace({ .kind = kind, .file = file }, std::span { &one, 1 })[0];
        static_cast<void>(breakpoints.replace({ .kind = kind, .file = file }, {}));
        return state;
    };
    for (auto const kind: { BreakpointKind::Line, BreakpointKind::Function })
    {
        CAPTURE(static_cast<int>(kind));
        auto const tooLarge =
            asked(std::unexpected { SymbolError { .code = SymbolErrorCode::TooLarge } }, kind, "/a.c");
        CHECK(!isSet(tooLarge));
        CHECK(tooLarge.message == isoline::symbols::describe({ .code = SymbolErrorCode::TooLarge }));
        auto const partly =
            asked(BreakpointPlaces { .places = { good, nowhere }, .detail = "a unit is lost" }, kind, "/a.c");
        CHECK(isSet(partly));
        CHECK(partly.message == "a unit is lost; 1 of its 2 places cannot be set: there is no such function");
        auto const none = asked(BreakpointPlaces { .places = { nowhere } }, kind, "/a.c");
        CHECK(!isSet(none));
        CHECK(none.message == "there is no such function");
    }
    CHECK(asked(BreakpointPlaces { .places = { good } }, BreakpointKind::Line, "/unread.c").message
          == "guest: " + isoline::symbols::describe({ .code = SymbolErrorCode::TooLarge }));
}

TEST_CASE("dap.Breakpoints: an address in a module without debug code says so", "[dap]")
{
    auto guest = isoline::symbols::testing::LiveGuest { "loops-o0-v4" };
    auto views = std::vector<detail::ModuleView> {};
    views.push_back({ .name = "guest", .module = guest.module() });
    auto files = detail::ClientFiles { views };
    auto breakpoints = detail::Breakpoints { guest.debugger(), views, files, Limits {} };
    auto const asked = AskedBreakpoint { .address = CodeAddress { .module = 1, .offset = 100 } };
    auto const state =
        breakpoints.replace({ .kind = BreakpointKind::Instruction }, std::span { &asked, 1 })[0];
    CHECK(state.message == "the module was made without debug code, so nothing in it stops");
}

TEST_CASE("dap.HitFrame: where the source knows no function nothing is known", "[dap]")
{
    /// A client that stays or has left.
    struct Client final: public detail::IRequestWatch
    {
        [[nodiscard]] bool isCancelled(int64_t /*seq*/) override { return hasLeft; }
        [[nodiscard]] bool isClientGone() override { return hasLeft; }
        bool hasLeft = false;
    };
    auto client = Client {};
    auto guest = isoline::symbols::testing::LiveGuest { "shapes-o0-v4" };
    guest.breakAt(guest.symbols().placesOfFunction("sumOf").value());
    auto said = Texts {};
    guest.onStopped = [&](isoline::debug::PausedGuest& paused) {
        auto nothing = isoline::symbols::testing::EmptySource {};
        auto machine = isoline::symbols::WasmSymbols { isoline::debug::CodeMap::of(guest.module()).value() };
        auto const ask = [&](detail::HitFrame frame, std::string_view text) {
            auto const result = frame.evaluate(isoline::symbols::Expression::parse(text).value(), {});
            said.push_back(result.has_value() ? result->text() : result.error());
        };
        ask({ paused, guest.module(), &nothing, nothing, client }, "1");
        // The machine has the names that a source knows nothing of.
        ask({ paused, guest.module(), &nothing, machine, client }, "local0 == local0");
        ask({ paused, guest.module(), nullptr, machine, client }, "local0 == local0");
        ask({ paused, guest.module(), nullptr, machine, client }, "shape");
        client.hasLeft = true;
        ask({ paused, guest.module(), nullptr, machine, client }, "local0 == local0");
        client.hasLeft = false;
        return isoline::debug::Resume {};
    };
    CHECK(guest.call("run").has_value());
    REQUIRE(said.size() >= 5);
    said.resize(5);
    CHECK(said
          == Texts { "no function is known there",
                     "true",
                     "true",
                     "column 1: no such name was found: the module has no debug information that can be read",
                     "column 1: the evaluation was given up" });
}

TEST_CASE("dap.Breakpoints: a mere name of more files than are listed says so", "[dap]")
{
    /// Lists files of one name.
    class ManyFiles final: public isoline::symbols::testing::EmptySource
    {
      public:
        explicit ManyFiles(int count): _count { count } {}
        [[nodiscard]] std::vector<std::string> files() override
        {
            auto files = std::vector<std::string> {};
            for (auto const index: std::views::iota(0, _count))
                files.push_back(std::format("/{}/main.c", index));
            return files;
        }

      private:
        int _count;
    };
    for (auto const count: { 99, 101 })
    {
        CAPTURE(count);
        auto views = std::vector<detail::ModuleView> {};
        auto guest = isoline::symbols::testing::LiveGuest { "loops-o0-v4" };
        views.push_back({ .name = "many",
                          .module = guest.module(),
                          .map = isoline::debug::CodeMap::of(guest.module()).value(),
                          .symbols = std::make_unique<ManyFiles>(count) });
        auto const choice = detail::ClientFiles { views }.choose("main.c");
        CHECK(choice.files.size() == static_cast<std::size_t>(std::min(count, 100)));
        CHECK(choice.remark.contains(" and maybe more, as the ends") == (count > 100));
    }
}

TEST_CASE("dap.Breakpoints: a module that is listed twice stops as one", "[dap]")
{
    auto guest = isoline::symbols::testing::LiveGuest { "shapes-o0-v4" };
    auto const map = isoline::debug::CodeMap::of(guest.module()).value();
    auto views = std::vector<detail::ModuleView> {};
    views.push_back({ .name = "first",
                      .module = guest.module(),
                      .map = map,
                      .symbols = isoline::symbols::DwarfSymbols::create(map).value() });
    views.push_back({ .name = "again", .module = guest.module(), .map = map });
    auto files = detail::ClientFiles { views };
    auto breakpoints = detail::Breakpoints { guest.debugger(), views, files, Limits {} };
    auto const function = AskedBreakpoint { .name = "sumOf", .hitCondition = "2" };
    auto const state =
        breakpoints.replace({ .kind = BreakpointKind::Function }, std::span { &function, 1 })[0];
    auto const where = state.address.value();
    CHECK(where.module == 1);

    // By an address in the second entry, which is where a listing of that one has it.
    auto const instruction =
        AskedBreakpoint { .address = CodeAddress { .module = 2, .offset = where.offset } };
    auto const second =
        breakpoints.replace({ .kind = BreakpointKind::Instruction }, std::span { &instruction, 1 })[0];
    CHECK(isSet(second));
    CHECK(second.address == where);
    auto frame = UnknownFrame {};
    CHECK(breakpoints.hit(where, frame).ids == std::vector { second.id.value() });
    CHECK(breakpoints.hit(where, frame).ids.size() == 2);
}

TEST_CASE("dap.Breakpoints: an instruction that begins an inlined call is of the call's line", "[dap]")
{
    auto rig = Rig { "inlined-o2-v5" };
    auto const where = rig.set(BreakpointKind::Function, { { .name = "outer" } })[0].address.value();
    CHECK(rig.set(BreakpointKind::Function, {}).empty());
    auto const state = rig.set(BreakpointKind::Instruction, { { .address = where } })[0];
    CHECK(state.position.line == 30);
    auto const hit = rig.hit(where);
    REQUIRE(hit.lines.size() == 1);
    CHECK(hit.lines.front().line == 30);
}

TEST_CASE("dap.Breakpoints: a line that a source has no answer for has no code", "[dap]")
{
    auto guest = isoline::symbols::testing::LiveGuest { "shapes-o0-v4" };
    auto views = std::vector<detail::ModuleView> {};
    views.push_back({ .name = "guest",
                      .module = guest.module(),
                      .map = isoline::debug::CodeMap::of(guest.module()).value(),
                      .symbols = std::make_unique<CurtSource>() });
    auto files = detail::ClientFiles { views };
    auto breakpoints = detail::Breakpoints { guest.debugger(), views, files, Limits {} };
    auto const asked = std::vector<AskedBreakpoint> { { .line = 1 }, { .line = 2 } };
    auto const states = breakpoints.replace({ .kind = BreakpointKind::Line, .file = "/a.c" }, asked);
    for (auto const& state: states)
        CHECK(state.message == "there is no code at this line or below it");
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
                     failedText(4,
                                "no function `nobody` has code: there is none of that name, or the compiler "
                                "left nothing of it; "
                                "set a breakpoint on a line that calls it instead") });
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
    auto const nameless =
        editor.ask("breakpointLocations", json::Object { { "source", json::Object {} }, { "line", 1 } });
    CHECK(textAt(nameless, { "message" }).contains("the source has no `path`"));
}

namespace
{
/// What the log messages wrote that nobody read yet, of a session that is over.
[[nodiscard]] std::string linesLogged(Editor& editor)
{
    auto lines = std::string {};
    while (editor.hasEvent("output"))
        // They alone name a line of the source.
        if (auto const output = editor.event("output"); !output["source"].isNull())
            lines += textAt(output, { "output" });
    return lines;
}
} // namespace

TEST_CASE("dap.Session: conditions, hit conditions and log messages of one line, in a loop", "[dap]")
{
    // In the component a second thread calls run() once more, after the first. It comes to the line 3 times
    // and no more: the first call left `source` at 2, so that the sum of the first loop is not the one run()
    // wants, and it returns.
    struct Row
    {
        std::string_view program;
        std::string_view writer; ///< What stands before a message of the first thread.
        std::string_view rest;   ///< What is logged behind the first line awaited.
    };
    for (auto const& [program, writer, rest]:
         { Row { "loops-o0-v4.wasm", "", "at 6\nat 7\nat 8\n" },
           Row { "loops beside a thread",
                 "main: ",
                 "main: at 6\nmain: at 7\nmain: at 8\n"
                 "threaded, thread 3: at 0\nthreaded, thread 3: at 1\nthreaded, thread 3: at 2\n" } })
    {
        INFO(program);
        auto editor = Editor {};
        runWith(editor,
                program,
                onLoopLine("// stop: unrolled",
                           { { { "condition", "index == 2 && count == 3" } },
                             { { "condition", "count == 3" }, { "logMessage", "{index} of {count}" } },
                             { { "condition", "index % 2 == 1" }, { "hitCondition", "== 3" } } }));
        for (auto const index: std::views::iota(0, 3))
        {
            auto output = editor.event("output");
            // Before them comes what the console has to say of the program.
            while (output["source"].isNull())
                output = editor.event("output");
            CHECK(textAt(output, { "output" }) == std::format("{}{} of 3\n", writer, index));
            CHECK(textAt(output, { "source", "path" }) == "/guest/loops.c");
            CHECK(output["line"].asInteger() == int64_t { lineWith("loops.c", "// stop: unrolled") });
        }
        auto const first = editor.event("stopped");
        CHECK(json::write(first["hitBreakpointIds"]) == "[1]");
        CHECK(first["description"].isNull());
        auto const stack = editor.ask("stackTrace", threadOne());
        CHECK(json::write(stack["body"]).contains("unrolled"));
        CHECK(isSuccess(editor.ask("continue", threadOne())));
        // At 1 of 3, 1 of 9 and 3 of 9.
        auto const second = editor.event("stopped");
        CHECK(json::write(second["hitBreakpointIds"]) == "[3]");
        CHECK(isSuccess(
            editor.ask("setBreakpoints",
                       onLoopLine("// stop: unrolled",
                                  { { { "condition", "index != 4" }, { "logMessage", "at {index}" } } })
                           .arguments)));
        CHECK(isSuccess(editor.ask("continue", threadOne())));
        editor.awaitOutput("console", "at 5\n");
        static_cast<void>(editor.event("terminated"));
        CHECK(linesLogged(editor) == rest);
        CHECK(!editor.hasEvent("stopped"));
    }
}

TEST_CASE("dap.Session: conditions, hit conditions and log messages in a second thread", "[dap]")
{
    // The first thread comes to the line 3 times and then 9 times, and the second one 3 times after that.
    auto editor = Editor {};
    runWith(editor,
            "loops beside a thread",
            onLoopLine("// stop: unrolled",
                       { { { "hitCondition", "== 13" } },
                         { { "condition", "index == 2 && count == 3" }, { "hitCondition", "== 2" } },
                         { { "hitCondition", "> 12" }, { "logMessage", "at {index}" } } }));
    auto const stoppedFor = [&](std::string_view ids, std::string_view index) {
        auto const stop = editor.event("stopped");
        CHECK(json::write(stop["hitBreakpointIds"]) == ids);
        auto const stack = editor.ask(
            "stackTrace", json::Object { { "threadId", stop["threadId"].asInteger().value_or(0) } });
        auto const frame = stack["body"]["stackFrames"].asArray()->front();
        CHECK(textAt(frame, { "name" }) == "unrolled");
        auto const value =
            editor.ask("evaluate", json::Object { { "expression", "index" }, { "frameId", frame["id"] } });
        CHECK(textAt(value, { "body", "result" }) == index);
        CHECK(isSuccess(editor.ask("continue", json::Object { { "threadId", stop["threadId"] } })));
    };
    // The hits of both threads count together: these two are the second one's first and third.
    stoppedFor("[1]", "0");
    stoppedFor("[2]", "2");
    static_cast<void>(editor.event("terminated"));
    CHECK(linesLogged(editor)
          == "threaded, thread 3: at 0\nthreaded, thread 3: at 1\nthreaded, thread 3: at 2\n");
    CHECK(!editor.hasEvent("stopped"));
}

TEST_CASE("dap.Session: a log message names its thread as the thread list does, where the name is cut, too",
          "[dap]")
{
    auto editor = Editor { { .limits = { .nameBytes = 8 } } };
    runWith(editor,
            "loops beside a thread",
            onLoopLine("// stop: unrolled",
                       { { { "hitCondition", "== 13" } },
                         { { "hitCondition", "== 13" }, { "logMessage", "at {index}" } } }));
    static_cast<void>(editor.event("stopped"));
    auto const threads = editor.ask("threads");
    CHECK(json::write(threads["body"]).contains(R"("name":"threaded..., thread 3")"));
    CHECK(isSuccess(editor.ask("continue", threadOne())));
    static_cast<void>(editor.event("terminated"));
    CHECK(linesLogged(editor) == "threaded..., thread 3: at 0\n");
}

TEST_CASE("dap.Session: a condition with an unknown name stops the program each time and is told once",
          "[dap]")
{
    auto editor = Editor {};
    runWith(
        editor, "loops-o0-v4.wasm", onLoopLine("// stop: unrolled", { { { "condition", "nothing == 1" } } }));
    auto const why = std::string_view { "breakpoint 1 stops here: whether `nothing == 1` holds is not known: "
                                        "column 1: no such name was found" };
    CHECK(textAt(editor.event("output"), { "output" }).starts_with(why));
    for ([[maybe_unused]] auto const turn: std::views::iota(0, 3))
    {
        CHECK(textAt(editor.event("stopped"), { "description" }).starts_with(why));
        CHECK(isSuccess(editor.ask("continue", threadOne())));
    }
    static_cast<void>(editor.event("stopped"));
    CHECK(!editor.hasEvent("output"));
}

TEST_CASE("dap.Session: a log message sees the function of its line, be it inlined there or not", "[dap]")
{
    struct Row
    {
        std::string_view line;
        std::string_view message;
        std::string_view written;
    };
    // The inlined call begins at the instruction where the guest stops, so that one of the two is hidden.
    for (auto const& row: std::vector<Row> { { "// calls: middle", "{argument}", "5\n" },
                                             { "// stop: innermost", "{value}", "105\n" } })
    {
        INFO(row.line);
        auto editor = Editor {};
        auto request = atLine("inlined.cpp", row.line);
        auto each = json::Object { { "line", int64_t { lineWith("inlined.cpp", row.line) } },
                                   { "logMessage", row.message } };
        request.arguments.set("breakpoints", json::Array { std::move(each) });
        runWith(editor, "inlined-o2-v5.wasm", request);
        CHECK(textAt(editor.event("output"), { "output" }) == row.written);
    }
}

TEST_CASE("dap.Session: without debug information a condition is not known to hold", "[dap]")
{
    auto editor = Editor {};
    editor.launch("traps.wat");
    CHECK(
        answered(editor,
                 { .command = "setFunctionBreakpoints",
                   .arguments = listOf({ json::Object { { "name", "inner" }, { "condition", "x == 0" } } }) })
            .size()
        == 1);
    CHECK(isSuccess(editor.ask("configurationDone")));
    CHECK(
        textAt(editor.event("stopped"), { "description" })
        == "breakpoint 1 stops here: whether `x == 0` holds is not known: column 1: no such name was found: "
           "the module has no debug information that can be read");
}

TEST_CASE(
    "dap.Session: conditions and log messages know the machine's names, with debug information or without",
    "[dap]")
{
    // Without: inner() is called with 1, 2 and 3.
    auto plain = Editor {};
    plain.launch("counts.wat");
    auto const rows = answered(
        plain,
        { .command = "setFunctionBreakpoints",
          .arguments = listOf({ json::Object { { "name", "inner" }, { "logMessage", "is {local0}" } },
                                json::Object { { "name", "inner" }, { "condition", "local0 == 2" } } }) });
    CHECK(rows.size() == 2);
    CHECK(isSuccess(plain.ask("configurationDone")));
    auto const stopped = plain.event("stopped");
    CHECK(json::write(stopped["hitBreakpointIds"]) == "[2]");
    CHECK(stopped["description"].isNull());
    CHECK(isSuccess(plain.ask("continue", threadOne())));
    static_cast<void>(plain.event("terminated"));
    plain.awaitOutput("console", "is 1\nis 2\nis 3\n");
    CHECK(!plain.hasEvent("stopped"));

    // With: names of both in one condition.
    auto both = Editor {};
    runWith(both,
            "loops-o0-v4.wasm",
            onLoopLine("// stop: unrolled", { { { "condition", "index == 2 && local0 == local0" } } }));
    auto const stop = both.event("stopped");
    CHECK(json::write(stop["hitBreakpointIds"]) == "[1]");
    CHECK(stop["description"].isNull());
    CHECK(textAt(both.ask("evaluate", json::Object { { "expression", "index" } }), { "body", "result" })
          == "2");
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
            isInWait = json::write(stack["body"]).contains("[waits for an event]");
        }
    CHECK(isInWait);
    // The step is still the engine's, and ends behind the sleep.
    editor.endSleep();
    CHECK(isSuccess(editor.ask("continue", threadOne())));
    static_cast<void>(editor.event("terminated"));
    CHECK(!editor.hasEvent("stopped"));
}

TEST_CASE("dap.Session: a breakpoint in a file of two modules stops in both, also in the one that is "
          "instantiated later",
          "[dap]")
{
    for (auto const program: { "loops-o2-v5+loops-o0-v4.wasm", "loops-o0-v4+loops-o2-v5.wasm" })
    {
        INFO(program);
        auto editor = Editor {};
        stopAt(editor, program, atLine("loops.c", "sum ^= values[index] * 5;"));
        auto const moduleIn = [&] {
            auto const stack = editor.ask("stackTrace", threadOne());
            auto const* const frames = stack["body"]["stackFrames"].asArray();
            REQUIRE(frames != nullptr);
            return frames->front()["moduleId"].asInteger().value_or(0);
        };
        auto seen = std::vector<int64_t> { moduleIn() };
        // The loop runs a few times in each.
        while (seen.back() != 2 && seen.size() < 200)
        {
            CHECK(isSuccess(editor.ask("continue", threadOne())));
            CHECK(textAt(editor.event("stopped"), { "reason" }) == "breakpoint");
            seen.push_back(moduleIn());
        }
        CHECK(seen.front() == 1);
        CHECK(seen.back() == 2);
    }
}

TEST_CASE("dap.Session: a file found by the end of its path is shown by the client's", "[dap]")
{
    auto editor = Editor {};
    editor.launch("shapes-o0-v4.wasm");
    auto const line = int64_t { lineWith("shapes.cpp", "return sum * factor;") };
    auto const mine = json::Object { { "name", "shapes.cpp" }, { "path", "/home/me/guest/shapes.cpp" } };
    auto const answer =
        editor.ask("setBreakpoints",
                   json::Object { { "source", mine },
                                  { "breakpoints", json::Array { json::Object { { "line", line } } } } });
    auto const* const list = answer["body"]["breakpoints"].asArray();
    REQUIRE(list != nullptr);
    CHECK(list->front()["verified"].isTrue());
    CHECK(list->front()["source"] == json::Value { mine });
    CHECK(textAt(list->front(), { "message" }).starts_with("taken for /guest/shapes.cpp, as"));
    CHECK(textAt(editor.event("output"), { "output" })
          == "/guest/shapes.cpp is shown as /home/me/guest/shapes.cpp from now on\n");
    CHECK(isSuccess(editor.ask("configurationDone")));
    static_cast<void>(editor.event("stopped"));
    auto const stack = editor.ask("stackTrace", threadOne());
    auto const* const frames = stack["body"]["stackFrames"].asArray();
    REQUIRE(frames != nullptr);
    CHECK(frames->front()["source"] == json::Value { mine });
    CHECK(frames->front()["line"].asInteger() == line);
    // So is where a function is.
    auto const [command, arguments] = atFunctions({ "sumOf" });
    auto const functions = editor.ask(command, arguments);
    auto const* const states = functions["body"]["breakpoints"].asArray();
    REQUIRE(states != nullptr);
    CHECK(states->front()["source"] == json::Value { mine });
}

TEST_CASE("dap.Session: a client that counts from 0 is answered so", "[dap]")
{
    auto editor = Editor {};
    static_cast<void>(
        editor.ask("initialize", json::Object { { "adapterID", "isoline" }, { "linesStartAt1", false } }));
    static_cast<void>(
        editor.send("launch",
                    json::Object { { "program", "shapes-o0-v4.wasm" },
                                   { "sourceMap", json::Object { { "/guest", "/home/me" } } } }));
    static_cast<void>(editor.event("initialized"));
    auto const line = int64_t { lineWith("shapes.cpp", "return sum * factor;") } - 1;
    auto const source = json::Object { { "path", "/home/me/shapes.cpp" } };
    auto const set =
        editor.ask("setBreakpoints",
                   json::Object { { "source", source },
                                  { "breakpoints", json::Array { json::Object { { "line", line } } } } });
    auto const* const list = set["body"]["breakpoints"].asArray();
    REQUIRE(list != nullptr);
    CHECK(list->front()["line"].asInteger() == line);
    CHECK(textAt(list->front(), { "source", "path" }) == "/home/me/shapes.cpp");
    CHECK(textAt(list->front(), { "message" }) == "?");
    auto const offered =
        editor.ask("breakpointLocations", json::Object { { "source", source }, { "line", line } });
    CHECK(json::write(offered["body"]) == std::format(R"({{"breakpoints":[{{"line":{}}}]}})", line));
}

TEST_CASE("dap.Session: a breakpoint at the first instruction and a stop at the entry are one stop", "[dap]")
{
    // Where that instruction is.
    auto first = Editor {};
    first.run("shapes-o0-v4.wasm", { { "stopOnEntry", true } });
    CHECK(textAt(first.event("stopped"), { "reason" }) == "entry");
    auto const stack = first.ask("stackTrace", threadOne());
    auto const* const frames = stack["body"]["stackFrames"].asArray();
    REQUIRE(frames != nullptr);
    auto const entry = textAt(frames->front(), { "instructionPointerReference" });

    auto editor = Editor {};
    editor.launch("shapes-o0-v4.wasm", { { "stopOnEntry", true } });
    CHECK(answered(editor,
                   { .command = "setInstructionBreakpoints",
                     .arguments = listOf({ json::Object { { "instructionReference", entry } } }) })
              .size()
          == 1);
    CHECK(isSuccess(editor.ask("configurationDone")));
    CHECK(
        json::write(editor.event("stopped"))
        == R"({"reason":"instruction breakpoint","threadId":1,"allThreadsStopped":true,"hitBreakpointIds":[1]})");
    // The program makes a second call from outside, whose entry is not the program's.
    CHECK(stopsToTheEnd(editor) == 0);

    // One that does not hold is no stop, and the entry is.
    auto other = Editor {};
    other.launch("shapes-o0-v4.wasm", { { "stopOnEntry", true } });
    CHECK(answered(other,
                   { .command = "setInstructionBreakpoints",
                     .arguments = listOf(
                         { json::Object { { "instructionReference", entry }, { "hitCondition", "2" } } }) })
              .size()
          == 1);
    CHECK(isSuccess(other.ask("configurationDone")));
    CHECK(textAt(other.event("stopped"), { "reason" }) == "entry");
    CHECK(stopsToTheEnd(other) == 0);
}

TEST_CASE("dap.Session: an exception is that of the thread that stopped", "[dap]")
{
    auto editor = Editor {};
    editor.run("traps.wat");
    static_cast<void>(editor.event("stopped"));
    CHECK(textAt(editor.ask("exceptionInfo", json::Object { { "threadId", 2 } }), { "message" })
          == "there is no thread 2");
}

TEST_CASE("dap.Session: a value that the optimiser overwrote is hidden everywhere, for one reason", "[dap]")
{
    // `value` was in a local that has another value by this line.
    constexpr auto Hidden = std::string_view { "not available" };
    constexpr auto Reason = std::string_view { "it may have been overwritten" };
    auto const line = int64_t { lineWith("inlined.cpp", "return both;") };
    auto editor = Editor {};
    editor.launch("inlined-o2-v5.wasm");
    auto const states = answered(
        editor,
        { .command = "setBreakpoints",
          .arguments = { { "source", json::Object { { "path", "/guest/inlined.cpp" } } },
                         { "breakpoints",
                           json::Array { json::Object { { "line", line }, { "condition", "value == 77" } },
                                         json::Object { { "line", line },
                                                        { "logMessage", "value is {value}" } } } } } });
    REQUIRE(states.size() == 2);
    CHECK(isSuccess(editor.ask("configurationDone")));

    // Whether the condition holds is not known, so the guest stops, and is said to for that.
    auto const stopped = editor.event("stopped");
    CHECK(
        textAt(stopped, { "description" })
        == "breakpoint 1 stops here: whether `value == 77` holds is not known: column 1: this is no number: "
           "`not available`");
    CHECK(linesLogged(editor) == "value is not available\n");

    auto const stack = editor.ask("stackTrace", threadOne());
    auto const* const frames = stack["body"]["stackFrames"].asArray();
    REQUIRE((frames != nullptr && !frames->empty()));
    auto const frame = frames->front()["id"];
    CHECK(textAt(frames->front(), { "name" }).contains("twoCalls"));

    auto const evaluated = [&](std::string_view expression, std::string_view context) {
        return textAt(
            editor.ask(
                "evaluate",
                json::Object { { "expression", expression }, { "frameId", frame }, { "context", context } }),
            { "body", "result" });
    };
    CHECK(evaluated("value", "watch") == Hidden);
    CHECK(evaluated(":explain value", "repl").contains(Reason));

    auto const scopes = editor.ask("scopes", json::Object { { "frameId", frame } });
    auto const* const all = scopes["body"]["scopes"].asArray();
    REQUIRE((all != nullptr && !all->empty()));
    auto const arguments = all->front()["variablesReference"];
    auto const listed = editor.ask("variables", json::Object { { "variablesReference", arguments } });
    auto const* const variables = listed["body"]["variables"].asArray();
    REQUIRE((variables != nullptr && variables->size() == 1));
    CHECK(textAt(variables->front(), { "name" }) == "value");
    CHECK(textAt(variables->front(), { "value" }) == Hidden);

    auto const written = editor.ask(
        "setVariable",
        json::Object { { "variablesReference", arguments }, { "name", "value" }, { "value", "5" } });
    CHECK(!isSuccess(written));
    CHECK(textAt(written, { "message" }).contains(Reason));
    CHECK(stopsToTheEnd(editor) == 0);
    CHECK(linesLogged(editor).empty());
}
