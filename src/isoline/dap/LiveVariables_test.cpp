// SPDX-License-Identifier: Apache-2.0
//
// Scopes and variables of the debug guests, as a client of a whole session on the real engine gets them.
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <isoline/dap/testing/BreakpointsRequest.hpp>
#include <isoline/dap/testing/Editor.hpp>
#include <isoline/json/Value.hpp>
#include <isoline/json/Writer.hpp>
#include <isoline/symbols/FormatterRules.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/testing/SourceComments.hpp>
#include <isoline/symbols/testing/SourceText.hpp>

using isoline::dap::testing::atLine;
using isoline::dap::testing::Editor;
using isoline::dap::testing::isSuccess;
using isoline::dap::testing::stopAt;
using isoline::dap::testing::textAt;
using isoline::dap::testing::threadOne;
using isoline::symbols::ChildCount;
using isoline::symbols::Children;
using isoline::symbols::SymbolError;
using isoline::symbols::Value;
using isoline::symbols::WalkEnd;
using isoline::symbols::testing::SourceComments;
namespace json = isoline::json;

namespace
{

/// The elements of the list @p name of a response's body.
[[nodiscard]] json::Array listOf(json::Value const& response, std::string_view name)
{
    INFO(json::write(response));
    REQUIRE(isSuccess(response));
    auto const* const list = response["body"][name].asArray();
    REQUIRE(list != nullptr);
    return *list;
}

[[nodiscard]] json::Object frameArguments(json::Value const& frame)
{
    return { { "frameId", frame["id"] } };
}

/// Everything in a scope or a value, over as many pages as there are.
/// @param indexed The count a client that pages was told, `indexedVariables`; 0 without one.
/// @return The variables, without what the server adds to them.
[[nodiscard]] json::Array allIn(Editor& editor, json::Value reference, int64_t indexed = 0)
{
    auto all = json::Array {};
    // A client that was told how many there are asks for them by their numbers, here for three at a time.
    for (auto const page: std::views::iota(int64_t { 0 }, (indexed + 2) / 3))
        for (auto& each: listOf(editor.ask("variables",
                                           json::Object { { "variablesReference", reference },
                                                          { "filter", "indexed" },
                                                          { "start", 3 * page },
                                                          { "count", 3 } }),
                                "variables"))
            all.push_back(std::move(each));
    if (indexed > 0)
        return all;
    while (reference.asInteger() != 0)
    {
        auto next = json::Value { 0 };
        for (auto& each: listOf(editor.ask("variables", json::Object { { "variablesReference", reference } }),
                                "variables"))
        {
            auto const name = textAt(each, { "name" });
            if (name == "[more]")
                next = each["variablesReference"];
            else if (name != "[raw]")
            {
                // The guests' containers are in order.
                CHECK(name != "[end]");
                all.push_back(std::move(each));
            }
        }
        reference = next;
    }
    return all;
}

/// The name a source gave a variable: without the ` (2)` that tells it from another one.
[[nodiscard]] std::string ownName(json::Value const& variable)
{
    auto const name = textAt(variable, { "name" });
    auto const number = name.rfind(" (");
    auto const isNumbered = number != std::string::npos && name.ends_with(')') && number + 2 < name.size()
                            && name.find_first_not_of("0123456789", number + 2) == name.size() - 1;
    return isNumbered ? name.substr(0, number) : name;
}

/// A variable as a client has it, for what compares values.
class Received final: public isoline::symbols::IValue
{
  public:
    Received(Editor& editor, json::Value variable): _editor { &editor }, _variable { std::move(variable) } {}

    [[nodiscard]] std::string name() const override { return ownName(_variable); }
    [[nodiscard]] std::string typeName() const override { return textAt(_variable, { "type" }); }
    [[nodiscard]] std::string text() override { return textAt(_variable, { "value" }); }
    [[nodiscard]] ChildCount childCount() override { return std::nullopt; }
    [[nodiscard]] Children children(uint64_t /*first*/, uint32_t /*count*/) override
    {
        auto children = Children {};
        for (auto& each: allIn(*_editor,
                               _variable["variablesReference"],
                               _variable["indexedVariables"].asInteger().value_or(0)))
            children.values.emplace_back(std::make_shared<Received>(*_editor, std::move(each)));
        return children;
    }
    [[nodiscard]] std::expected<void, SymbolError> write(std::string_view /*text*/) override
    {
        return std::unexpected { SymbolError {} };
    }
    [[nodiscard]] std::optional<Value> raw() override { return std::nullopt; }

  private:
    Editor* _editor;
    json::Value _variable;
};

/// A guest of one source.
struct Guest
{
    std::string_view name;
    std::string_view source;
    /// A variable stated only for a stop in the line that declares it, where it is not compared.
    std::string_view beingDeclared {};
};

/// Variables that the optimiser keeps on the operand stack, which the source view does not read, with the
/// stop (LiveValues_test.cpp).
constexpr auto OnOperandStack = std::to_array<std::pair<std::string_view, std::string_view>>({
    { "middle", "inner" },
    { "scaled", "result" },
    { "pieces", "pair" },
    { "pieces-changed", "pair" },
    { "partial", "half" },
});

/// Goes from stop to stop of a guest and compares what the client is shown with what the source states.
class Comparison
{
  public:
    explicit Comparison(Guest const& guest, Editor::Options options = {}):
        _guest { &guest }, _comments { guest.source }, _editor { std::move(options) }
    {
        auto lines = json::Array {};
        for (auto const& stop: _comments.stops())
            lines.emplace_back(json::Object { { "line", int64_t { stop.line } } });
        _editor.launch(std::format("{}.wasm", guest.name));
        auto const source = json::Object { { "path", std::format("/guest/{}", guest.source) } };
        auto const breakpoints = json::Object { { "source", source }, { "breakpoints", std::move(lines) } };
        CHECK(isSuccess(_editor.ask("setBreakpoints", breakpoints)));
        CHECK(isSuccess(_editor.ask("configurationDone")));
    }

    /// Runs the guest to its end.
    void run()
    {
        // Every stop is met once at least, and some of them more often.
        while (true)
        {
            auto const message = _editor.await("stop or end", [](json::Value const& each) {
                auto const name = each["event"].asString();
                return name == "stopped" || name == "terminated";
            });
            if (message["event"].asString() == "terminated")
                break;
            atStop();
            CHECK(isSuccess(_editor.ask("continue", threadOne())));
        }
        for (auto const& stated: _comments.variables())
        {
            CAPTURE(stated.line, stated.name);
            CHECK(_compared.contains(stated.line) == (stated.name != _guest->beingDeclared));
        }
    }

  private:
    void atStop()
    {
        auto const frames = listOf(_editor.ask("stackTrace", threadOne()), "stackFrames");
        auto const line = frames.front()["line"].asInteger();
        auto const stop = std::ranges::find_if(
            _comments.stops(), [&](auto const& each) { return int64_t { each.line } == line; });
        REQUIRE(stop != _comments.stops().end());
        CAPTURE(stop->name);
        // What is stated holds at the first time.
        if (!_met.insert(stop->name).second)
            return;
        auto addresses = std::vector<std::pair<std::string, std::string>> {};
        for (auto const& frame: frames)
            if (textAt(frame, { "source", "path" }) == std::format("/guest/{}", _guest->source))
                inFrame(frame, stop->name, addresses);
    }

    void inFrame(json::Value const& frame,
                 std::string const& stop,
                 std::vector<std::pair<std::string, std::string>>& addresses)
    {
        auto const line = static_cast<uint32_t>(frame["line"].asInteger().value_or(0));
        auto seen = std::multiset<std::string> {};
        auto scopes = listOf(_editor.ask("scopes", frameArguments(frame)), "scopes");
        auto const isOfLocals = [](json::Value const& scope) {
            return scope["presentationHint"].asString() == "locals";
        };
        // The comments of the innermost block come first, and those of the arguments behind them.
        std::ranges::stable_partition(scopes, isOfLocals);
        for (auto const& scope: scopes)
        {
            // The machine's have a test of their own.
            if (textAt(scope, { "name" }).starts_with("WebAssembly"))
                continue;
            auto const isOfStatics = scope["expensive"].isTrue();
            // They are the same in every frame.
            if (isOfStatics && !_staticsAt.insert(stop).second)
                continue;
            for (auto& variable: allIn(_editor, scope["variablesReference"]))
            {
                auto const name = isoline::symbols::testing::simpleName(ownName(variable));
                auto const all = _comments.statedAt(name, line, stop);
                auto const index = isOfStatics ? 0 : seen.count(name);
                seen.insert(name);
                CAPTURE(textAt(frame, { "name" }), textAt(scope, { "name" }), name, index);
                CHECK_FALSE(textAt(variable, { "value" }).empty());
                // A name alone is the innermost variable of that name.
                if (!isOfStatics && index == 0)
                    isEvaluatedTo(frame, ownName(variable), variable);
                // What a line declares has its value behind it.
                if (index >= all.size() || (isOfLocals(scope) && all[index].codeLine == line))
                    continue;
                _compared.insert(all[index].line);
                auto const value = Value { std::make_shared<Received>(_editor, std::move(variable)) };
                auto const difference = differenceOf(value, all[index].value, addresses);
                CAPTURE(difference);
                if (std::ranges::contains(OnOperandStack,
                                          std::pair<std::string_view, std::string_view> { stop, name }))
                    CHECK(difference.contains("is not available"));
                else
                    CHECK((difference.empty()
                           || (!all[index].isSure && difference.contains("is not available"))));
            }
        }
    }

    /// Checks that a client which evaluates @p name gets what the variable is.
    void isEvaluatedTo(json::Value const& frame, std::string const& name, json::Value const& variable)
    {
        auto const answer = _editor.ask(
            "evaluate",
            json::Object { { "expression", name }, { "frameId", frame["id"] }, { "context", "hover" } });
        INFO(json::write(answer));
        CHECK(textAt(answer, { "body", "result" }) == textAt(variable, { "value" }));
        CHECK((answer["body"]["variablesReference"].asInteger().value_or(-1) != 0)
              == (variable["variablesReference"].asInteger().value_or(-1) != 0));
    }

    Guest const* _guest;
    SourceComments _comments;
    Editor _editor;
    std::set<std::string> _met {};       ///< The stops.
    std::set<std::string> _staticsAt {}; ///< Those whose statics were compared.
    std::set<uint32_t> _compared {};     ///< The lines of the comments.
};

/// Runs a guest to the stop @p stop of its source.
void runTo(Editor& editor, Guest const& guest, std::string_view stop)
{
    stopAt(
        editor, std::format("{}.wasm", guest.name), atLine(guest.source, std::format("// stop: {}", stop)));
}

constexpr auto Containers = Guest { .name = "containers-o0-v4", .source = "containers.cpp" };

/// The body of a response as text.
[[nodiscard]] std::string bodyOf(json::Value const& response)
{
    return json::write(response["body"]);
}

/// A variable of an answer, as text.
struct Expected
{
    std::string_view name;
    std::string_view value;
    std::string_view type;
    int64_t reference;
    std::string_view expression {}; ///< Its `evaluateName`; empty for none.
};

/// The body of an answer with these variables, of which one called `[raw]` is the server's.
[[nodiscard]] std::string answerOf(std::vector<Expected> const& variables)
{
    auto all = std::string {};
    for (auto const& each: variables)
    {
        all += std::format(R"({}{{"name":"{}","value":"{}","type":"{}","variablesReference":{})",
                           all.empty() ? "" : ",",
                           each.name,
                           each.value,
                           each.type,
                           each.reference);
        if (!each.expression.empty())
            all += std::format(R"(,"evaluateName":"{}")", each.expression);
        if (each.name == "[raw]")
            all += R"(,"presentationHint":{"kind":"virtual","attributes":["readOnly"]})";
        all += "}";
    }
    return std::format(R"({{"variables":[{}]}})", all);
}

[[nodiscard]] json::Object opened(int64_t reference)
{
    return { { "variablesReference", reference } };
}

/// Opens what a path of names leads to at the innermost frame, as a person clicks it open.
class Opened
{
  public:
    explicit Opened(Editor& editor): _editor { &editor } {}

    /// The reference of what @p path leads to, from the names of the scopes on.
    [[nodiscard]] json::Value at(std::vector<std::string_view> const& path)
    {
        auto const frames = listOf(_editor->ask("stackTrace", threadOne()), "stackFrames");
        auto list = listOf(_editor->ask("scopes", frameArguments(frames.front())), "scopes");
        auto reference = json::Value {};
        for (auto const& [index, name]: core::views::enumerate(path))
        {
            if (index > 0)
                list = listOf(_editor->ask("variables", json::Object { { "variablesReference", reference } }),
                              "variables");
            CAPTURE(name);
            auto const found = std::ranges::find_if(
                list, [&](json::Value const& each) { return each["name"].asString() == name; });
            REQUIRE(found != list.end());
            reference = (*found)["variablesReference"];
        }
        return reference;
    }

    /// Changes the variable @p name of what @p path leads to.
    [[nodiscard]] json::Value set(std::vector<std::string_view> const& path,
                                  std::string_view name,
                                  std::string_view value)
    {
        auto const reference = at(path);
        // It is changed by the name the client was shown.
        static_cast<void>(allIn(*_editor, reference));
        return _editor->ask(
            "setVariable",
            json::Object { { "variablesReference", reference }, { "name", name }, { "value", value } });
    }

    /// The text of the variable @p name of what @p path leads to.
    [[nodiscard]] std::string textOf(std::vector<std::string_view> const& path, std::string_view name)
    {
        for (auto const& each: allIn(*_editor, at(path)))
            if (each["name"].asString() == name)
                return textAt(each, { "value" });
        return "?";
    }

  private:
    Editor* _editor;
};

} // namespace

TEST_CASE("dap.LiveVariables: at every stop a client is shown what the sources state", "[dap]")
{
    for (auto const& guest: std::vector<Guest> {
             Containers,
             { .name = "library-o0-v4", .source = "library.cpp" },
             { .name = "shapes-o0-v5", .source = "shapes.cpp" },
             { .name = "scalars-o0-v4", .source = "scalars.c" },
             { .name = "kinds-o0-v4", .source = "kinds.cpp" },
             // Of classes that another source file describes.
             { .name = "homed-o0-v5", .source = "homed.cpp" },
             { .name = "inlined-o2-v5", .source = "inlined.cpp", .beingDeclared = "narrow" },
         })
        DYNAMIC_SECTION(guest.name)
        {
            Comparison { guest }.run();
        }
}

TEST_CASE("dap.LiveVariables: a client that pages is shown the same", "[dap]")
{
    // No container of the guests has more elements than a page: so the pages are short.
    Comparison {
        Containers, { .limits = { .variablesOfPage = 1 }, .client = { { "supportsVariablePaging", true } } }
    }.run();
}

TEST_CASE("dap.LiveVariables: containers in containers, word for word", "[dap]")
{
    auto editor = Editor { { .client = { { "supportsVariableType", true } } } };
    runTo(editor, Containers, "nested");
    auto const frames = listOf(editor.ask("stackTrace", threadOne()), "stackFrames");
    CHECK(
        bodyOf(editor.ask("scopes", frameArguments(frames.front())))
        == R"({"scopes":[)"
           R"({"name":"Arguments","presentationHint":"arguments","variablesReference":1,"expensive":false},)"
           R"({"name":"Locals","presentationHint":"locals","variablesReference":2,"expensive":false},)"
           R"({"name":"Statics","variablesReference":3,"expensive":true},)"
           R"({"name":"WebAssembly: Locals","variablesReference":4,"expensive":true},)"
           R"({"name":"WebAssembly: Operands","variablesReference":5,"expensive":true},)"
           R"({"name":"WebAssembly: Globals","variablesReference":6,"expensive":true}]})");
    constexpr auto Items = "std::vector<(anonymous namespace)::Item> const&";
    constexpr auto Groups = "std::map<std::basic_string<char, std::char_traits<char>, std::allocator<char>>, "
                            "std::vector<int, std::allocator<int>>>";
    constexpr auto Found = "std::optional<std::pair<int, std::basic_string<char, std::char_traits<char>, "
                           "std::allocator<char>>>>";
    CHECK(bodyOf(editor.ask("variables", opened(1)))
          == answerOf({ { "items", "size 2", Items, 7, "items" } }));
    CHECK(bodyOf(editor.ask("variables", opened(2)))
          == answerOf({ { "groups", "size 2", Groups, 8, "groups" },
                        { "found", R"((1, \"one\"))", Found, 9, "found" } }));
    constexpr auto Structure = "{\u2026}";
    CHECK(bodyOf(editor.ask("variables", opened(7)))
          == answerOf({ { "[0]", Structure, "(anonymous namespace)::Item", 10, "items[0]" },
                        { "[1]", Structure, "(anonymous namespace)::Item", 11, "items[1]" },
                        { "[raw]", Structure, Items, 12 } }));
    CHECK(bodyOf(editor.ask("variables", opened(8)))
          == answerOf({ { R"([\"even\"])", "size 1", "std::vector<int>", 13, R"(groups[\"even\"])" },
                        { R"([\"odd\"])", "size 2", "std::vector<int>", 14, R"(groups[\"odd\"])" },
                        { "[raw]", Structure, Groups, 15 } }));
    CHECK(bodyOf(editor.ask("variables", opened(9)))
          == answerOf({ { "first", "1", "int", 0, "found.first" },
                        { "second", R"(\"one\")", "std::basic_string<char>", 16, "found.second" },
                        { "[raw]", Structure, Found, 17 } }));
    CHECK(bodyOf(editor.ask("variables", opened(14)))
          == answerOf({ { "[0]", "1", "int", 0, R"(groups[\"odd\"][0])" },
                        { "[1]", "3", "int", 0, R"(groups[\"odd\"][1])" },
                        { "[raw]", Structure, "std::vector<int>", 18 } }));
}

TEST_CASE("dap.LiveVariables: what was opened at a stop is stale once the program ran", "[dap]")
{
    auto editor = Editor {};
    runTo(editor, Containers, "nested");
    auto const frames = listOf(editor.ask("stackTrace", threadOne()), "stackFrames");
    auto const scopes = listOf(editor.ask("scopes", frameArguments(frames.front())), "scopes");
    auto const locals = json::Object { { "variablesReference", scopes.front()["variablesReference"] } };
    CHECK(isSuccess(editor.ask("variables", locals)));

    CHECK(isSuccess(editor.ask("next", threadOne())));
    static_cast<void>(editor.event("stopped"));
    for (auto const& answer:
         { editor.ask("variables", locals), editor.ask("scopes", frameArguments(frames.front())) })
    {
        CHECK_FALSE(isSuccess(answer));
        CHECK(textAt(answer, { "message" }) == "it belongs to an earlier stop");
    }
    // The new stop has frames and scopes of its own. A frame that was not given leads nowhere.
    auto const later = listOf(editor.ask("stackTrace", threadOne()), "stackFrames");
    CHECK(!listOf(editor.ask("scopes", frameArguments(later.front())), "scopes").empty());
    CHECK(textAt(editor.ask("scopes", json::Object { { "frameId", 9999 } }), { "message" })
          == "there is no frame 9999");
    CHECK(textAt(editor.ask("variables", opened(9999)), { "message" }) == "there is no reference 9999");
}

TEST_CASE("dap.LiveVariables: the program goes on with what a person changed", "[dap]")
{
    auto editor = Editor { { .client = { { "supportsInvalidatedEvent", true } } } };
    runTo(editor, { .name = "scalars-o0-v4", .source = "scalars.c" }, "changeable");
    auto opened = Opened { editor };
    auto const answer = opened.set({ "Arguments", "node", "*" }, "value", "104");
    INFO(json::write(answer));
    CHECK(textAt(answer, { "body", "value" }) == "104");
    auto const invalidated = editor.event("invalidated");
    CHECK(json::write(invalidated) == R"({"areas":["variables"]})");
    CHECK(opened.textOf({ "Arguments", "node", "*" }, "value") == "104");
    CHECK(textAt(opened.set({ "Locals" }, "local", "seven"), { "message" })
          == "this is no value of the variable's type");
    CHECK(opened.textOf({ "Locals" }, "local") == "3");

    CHECK(isSuccess(editor.ask("continue", threadOne())));
    // It returns 77 with a 4 there.
    auto const exited = editor.event("exited");
    CHECK(exited["exitCode"].asInteger() == 177);
}

TEST_CASE("dap.LiveVariables: elements of containers are changed where they are, one by one", "[dap]")
{
    auto editor = Editor {};
    runTo(editor, Containers, "nested");
    auto opened = Opened { editor };
    CHECK(isSuccess(opened.set({ "Locals", "groups", R"(["odd"])" }, "[1]", "33")));
    CHECK(opened.textOf({ "Locals", "groups", R"(["odd"])" }, "[1]") == "33");
    CHECK(opened.textOf({ "Locals", "groups", R"(["odd"])" }, "[0]") == "1");
    CHECK(isSuccess(opened.set({ "Locals", "found" }, "first", "-2")));
    CHECK(opened.textOf({ "Locals" }, "found") == R"((-2, "one"))");
}

TEST_CASE("dap.LiveVariables: a person is told why a variable cannot be changed", "[dap]")
{
    struct Row
    {
        Guest guest;
        std::string_view stop;
        std::string_view scope;
        std::string_view name;
        std::string_view why;
    };
    constexpr auto Inlined = Guest { .name = "inlined-o2-v5", .source = "inlined.cpp" };
    for (auto const& row: std::vector<Row> {
             { Containers,
               "nested",
               "Locals",
               "groups",
               "it is made of parts, which are changed one by one" },
             { Containers,
               "locals",
               "Locals",
               "localVector",
               "it is made of parts, which are changed one by one" },
             { Inlined,
               "constant",
               "Locals",
               "fixed",
               "the program does not keep it: it is computed, or a constant" },
             { Inlined, "outer", "Locals", "first", "not available" },
         })
    {
        CAPTURE(row.guest.name, row.name);
        auto editor = Editor {};
        runTo(editor, row.guest, row.stop);
        auto opened = Opened { editor };
        auto const before = opened.textOf({ row.scope }, row.name);
        CHECK(textAt(opened.set({ row.scope }, row.name, "1"), { "message" })
              == std::format("the value cannot be changed: {}", row.why));
        CHECK(opened.textOf({ row.scope }, row.name) == before);
    }
}

TEST_CASE("dap.LiveVariables: the user's rules show values, and a file with a mistake is told by its place",
          "[dap]")
{
    constexpr auto Good = R"({ "version": 1, "rules": [ { "type": "(anonymous namespace)::Item",
        "summary": "item {id}", "variants": [ { "fields": { "members": [ { "name": "id", "path": "id" } ] } } ] } ] })";
    constexpr auto Bad = "{ \"version\": 1,\n  \"rules\": [ { \"typ\": \"A\" } ] }";
    auto editor = Editor {};
    editor.launch(
        "containers-o0-v4.wasm",
        { { "formatters", json::Object { { "/home/me/bad.json", Bad }, { "/home/me/good.json", Good } } } });
    // The rest of what is wrong with it is the reader's to say (FormatterRules_test.cpp).
    editor.awaitOutput("console", "/home/me/bad.json:2:");
    auto const stops = atLine(Containers.source, "// stop: nested");
    CHECK(isSuccess(editor.ask(stops.command, stops.arguments)));
    CHECK(isSuccess(editor.ask("configurationDone")));
    static_cast<void>(editor.event("stopped"));
    auto opened = Opened { editor };
    CHECK(opened.textOf({ "Arguments", "items" }, "[1]") == "item 2");
    // The built-in ones are used beside them.
    CHECK(opened.textOf({ "Locals" }, "groups") == "size 2");
}

TEST_CASE("dap.LiveVariables: the embedder's rules come behind the user's and before the built-in ones",
          "[dap]")
{
    auto const rulesOf = [](std::string_view summary) {
        return std::format(
            R"({{ "version": 1, "rules": [ {{ "type": "std::vector<*, **>", "summary": "{}", "variants": [ {{ "fields": {{ "members": [] }} }} ] }} ] }})",
            summary);
    };
    struct Row
    {
        std::vector<std::string_view> embedder;
        json::Object user;
        std::string_view shown;
    };
    for (auto const& row: std::vector<Row> {
             { {}, {}, "size 2" },
             { { "embedder" }, {}, "embedder" },
             { { "embedder" }, { { "/user.json", rulesOf("user") } }, "user" },
         })
    {
        CAPTURE(row.shown);
        auto rules = std::vector<isoline::symbols::FormatterRules> {};
        for (auto const summary: row.embedder)
            rules.push_back(isoline::symbols::FormatterRules::read(rulesOf(summary)).value());
        auto editor = Editor { { .embedderRules = std::move(rules) } };
        editor.launch("containers-o0-v4.wasm", { { "formatters", row.user } });
        auto const stops = atLine(Containers.source, "// stop: nested");
        CHECK(isSuccess(editor.ask(stops.command, stops.arguments)));
        CHECK(isSuccess(editor.ask("configurationDone")));
        static_cast<void>(editor.event("stopped"));
        CHECK(Opened { editor }.textOf({ "Arguments" }, "items") == row.shown);
    }
}

TEST_CASE("dap.LiveVariables: what a rule file's mistake quotes is cut, and has nothing a terminal obeys",
          "[dap]")
{
    auto editor = Editor { { .limits = { .nameBytes = 60 } } };
    auto const bad = std::format(R"({{ "version": 1, "\u001b[2J{}": 1 }})", std::string(100'000, 'x'));
    editor.launch("containers-o0-v4.wasm", { { "formatters", json::Object { { "/bad\x1b.json", bad } } } });
    auto const told = textAt(editor.event("output"), { "output" });
    CAPTURE(told.substr(0, 300));
    CHECK(told.starts_with("/bad?.json:"));
    CHECK(told.size() < 200);
    CHECK(!told.contains('\x1b'));
}

namespace
{
/// A client that writes to variables by their names, and is not told when others change by that.
class Writer
{
  public:
    /// @param limits The session's.
    /// @param stop Where the guest is stopped.
    explicit Writer(std::string_view stop, isoline::dap::Limits const& limits = {}):
        _editor { { .limits = limits } }
    {
        runTo(_editor, Containers, stop);
    }

    /// The reference of what an expression leads to, whose children the client is shown.
    [[nodiscard]] json::Value listed(std::string_view expression)
    {
        auto const answer = evaluate(expression);
        INFO(json::write(answer));
        auto const reference = answer["body"]["variablesReference"];
        REQUIRE(reference.asInteger().value_or(0) != 0);
        CHECK(!allIn(_editor, reference).empty());
        return reference;
    }

    /// The names and the texts of what is in a container now.
    [[nodiscard]] std::map<std::string, std::string> contentOf(json::Value const& reference)
    {
        auto all = std::map<std::string, std::string> {};
        for (auto const& each: allIn(_editor, reference))
            all.emplace(textAt(each, { "name" }), textAt(each, { "value" }));
        return all;
    }

    [[nodiscard]] std::string textOf(std::string_view expression)
    {
        return textAt(evaluate(expression), { "body", "result" });
    }

    /// Writes, and gives the new text, or why it was refused.
    [[nodiscard]] std::string write(json::Value const& reference,
                                    std::string_view name,
                                    std::string_view value)
    {
        auto const answer = _editor.ask(
            "setVariable",
            json::Object { { "variablesReference", reference }, { "name", name }, { "value", value } });
        return isSuccess(answer) ? textAt(answer, { "body", "value" })
                                 : "refused: " + textAt(answer, { "message" });
    }

    /// The one that has a member of a name, of what an expression leads to and the bases in it.
    [[nodiscard]] json::Value baseWith(std::string_view expression, std::string_view member)
    {
        auto waiting = std::vector<json::Value> { listed(expression) };
        while (!waiting.empty())
        {
            auto const reference = waiting.back();
            waiting.pop_back();
            for (auto const& each: allIn(_editor, reference))
            {
                if (textAt(each, { "name" }) == member)
                    return reference;
                if (each["variablesReference"].asInteger().value_or(0) != 0)
                    waiting.push_back(each["variablesReference"]);
            }
        }
        FAIL("no base has it");
        return {};
    }

    /// The scope the client is shown the arguments or locals in.
    [[nodiscard]] json::Value scope(std::string_view name)
    {
        auto const reference = Opened { _editor }.at({ name });
        CHECK(!allIn(_editor, reference).empty());
        return reference;
    }

  private:
    [[nodiscard]] json::Value evaluate(std::string_view expression)
    {
        return _editor.ask("evaluate", json::Object { { "expression", expression } });
    }

    Editor _editor;
};

/// The address in a pointer's text.
[[nodiscard]] uint64_t addressIn(std::string const& text)
{
    CAPTURE(text);
    auto const begin = text.find("0x");
    REQUIRE(begin != std::string::npos);
    return std::stoull(text.substr(begin), nullptr, 16);
}

} // namespace

TEST_CASE("dap.LiveVariables: an element that moved is not taken for the one that was shown", "[dap]")
{
    auto writer = Writer { "nested" };
    auto const odd = writer.listed(R"(groups["odd"])");
    // The vector is made to begin at its second element.
    auto const layout = writer.listed(R"(groups["odd"].__layout_)");
    auto const begin = addressIn(writer.contentOf(layout)["__begin_"]);
    CHECK(addressIn(writer.write(layout, "__begin_", std::format("{}", begin + 4))) == begin + 4);
    CHECK(writer.write(odd, "[0]", "99") == "refused: `[0]` is another element now; open the list again");
    CHECK(writer.textOf(R"(groups["odd"][0])") == "3");
    // Once the client has seen it, it is the one that is meant.
    CHECK(writer.contentOf(odd)["[0]"] == "3");
    CHECK(writer.write(odd, "[0]", "99") == "99");
    CHECK(writer.textOf(R"(groups["odd"][0])") == "99");
}

TEST_CASE("dap.LiveVariables: an element that a list has no more is not written", "[dap]")
{
    auto writer = Writer { "nested" };
    auto const odd = writer.listed(R"(groups["odd"])");
    auto const layout = writer.listed(R"(groups["odd"].__layout_)");
    // It ends behind its first element, by a pointer or by a size.
    auto const members = writer.contentOf(layout);
    auto const begin = addressIn(members.at("__begin_"));
    auto const changed = members.contains("__size_")
                             ? writer.write(layout, "__size_", "1")
                             : writer.write(layout, "__end_", std::format("{}", begin + 4));
    INFO(changed);
    CHECK(!changed.starts_with("refused"));
    CHECK(writer.textOf(R"(groups["odd"])") == "size 1");
    CHECK(writer.write(odd, "[1]", "99") == "refused: `[1]` is no longer there");
    CHECK(writer.write(odd, "[0]", "7") == "7");
    CHECK(writer.contentOf(odd) == std::map<std::string, std::string> { { "[0]", "7" } });
    // What was behind it has its value still.
    auto const again = members.contains("__size_")
                           ? writer.write(layout, "__size_", "2")
                           : writer.write(layout, "__end_", std::format("{}", begin + 8));
    CHECK(!again.starts_with("refused"));
    CHECK(writer.contentOf(odd) == std::map<std::string, std::string> { { "[0]", "7" }, { "[1]", "3" } });
}

TEST_CASE("dap.LiveVariables: a variant that holds another alternative now is not written as the one shown",
          "[dap]")
{
    auto writer = Writer { "locals" };
    auto const locals = writer.scope("Locals");
    CHECK(writer.contentOf(locals)["localFirstVariant"] == "13");
    CHECK(writer.write(locals, "localFirstVariant", "14") == "14");
    auto const implementation = writer.baseWith("localFirstVariant.__impl_", "__index");
    auto const other = writer.write(implementation, "__index", "1");
    CAPTURE(other);
    CHECK(!other.starts_with("refused"));
    // The string that is there now begins where the number did.
    CHECK(writer.write(locals, "localFirstVariant", "15")
          == "refused: `localFirstVariant` is another element now; open the list again");
    CHECK(!writer.write(implementation, "__index", "0").starts_with("refused"));
    CHECK(writer.textOf("localFirstVariant") == "14");
}

TEST_CASE("dap.LiveVariables: a variable is written by the name it was shown by, cut or numbered", "[dap]")
{
    auto writer = Writer { "locals", { .nameBytes = 5 } };
    auto const locals = writer.scope("Local...");
    auto const texts = writer.contentOf(locals);
    // Many begin alike: the one that is 13 is found by its text.
    auto const variant = std::ranges::find(
        texts, std::string_view { "13" }, &std::pair<std::string const, std::string>::second);
    REQUIRE(variant != texts.end());
    CAPTURE(variant->first);
    CHECK(variant->first.starts_with("local... ("));
    CHECK(writer.write(locals, variant->first, "15") == "15");
    CHECK(writer.textOf("localFirstVariant") == "15");
    // No other has changed.
    auto expected = texts;
    expected[variant->first] = "15";
    CHECK(writer.contentOf(locals) == expected);

    // Two pairs of one key.
    auto const map = writer.listed("localMultiMap");
    CHECK(writer.contentOf(map)
          == std::map<std::string, std::string> { { "[4]", "40" }, { "[4] (2)", "41" } });
    CHECK(writer.write(map, "[4] (2)", "99") == "99");
    CHECK(writer.contentOf(map)
          == std::map<std::string, std::string> { { "[4]", "40" }, { "[4] (2)", "99" } });
}

TEST_CASE("dap.LiveVariables: without the built-in rules values are as the language has them", "[dap]")
{
    auto editor = Editor {};
    editor.launch("containers-o0-v4.wasm", { { "builtInFormatters", false } });
    auto const stops = atLine(Containers.source, "// stop: nested");
    CHECK(isSuccess(editor.ask(stops.command, stops.arguments)));
    CHECK(isSuccess(editor.ask("configurationDone")));
    static_cast<void>(editor.event("stopped"));
    auto opened = Opened { editor };
    CHECK(opened.textOf({ "Locals" }, "groups") == "{\u2026}");
    CHECK(opened.textOf({ "Locals", "groups" }, "__tree_") == "{\u2026}");
    CHECK_FALSE(editor.hasEvent("output"));
}

TEST_CASE("dap.LiveVariables: an expression is evaluated in the frame it is asked for", "[dap]")
{
    auto editor = Editor { { .client = { { "supportsVariableType", true } } } };
    runTo(editor, Containers, "nested");
    auto const frames = listOf(editor.ask("stackTrace", threadOne()), "stackFrames");
    auto const answerTo =
        [&](std::string_view expression, std::string_view context, json::Value const& frame) {
            auto arguments = json::Object { { "expression", expression }, { "context", context } };
            if (!frame.isNull())
                arguments.set("frameId", frame);
            return editor.ask("evaluate", std::move(arguments));
        };
    auto const resultOf = [&](std::string_view expression) {
        auto const answer = answerTo(expression, "repl", frames.front()["id"]);
        return isSuccess(answer) ? textAt(answer, { "body", "result" }) : textAt(answer, { "message" });
    };
    CHECK(resultOf(R"(groups["odd"][1])") == "3");
    CHECK(resultOf(R"(groups["odd"][1] == 3 && found.first < 2)") == "true");
    CHECK(resultOf("items") == "size 2");
    CHECK(resultOf(":raw items") == "{\u2026}");
    CHECK(resultOf(":explain items").contains("std::vector"));
    CHECK(resultOf(":help").contains(":explain EXPRESSION"));
    CHECK(resultOf("groups.").starts_with("column 8: "));
    // The newest frame where none is named, and the one that is named else, which does not know the name.
    CHECK(textAt(answerTo("found.first", "watch", {}), { "body", "result" }) == "1");
    CHECK(textAt(answerTo("found.first", "watch", frames[1]["id"]), { "body", "result" })
              .starts_with("column 1: no such name was found"));
    CHECK(textAt(answerTo("found", "watch", 9999), { "message" }) == "there is no frame 9999");

    // What is in a result opens like a variable, and a change of it is seen by both.
    auto const answer = answerTo(R"(groups["odd"])", "watch", frames.front()["id"]);
    auto const& odd = answer["body"];
    CHECK(textAt(odd, { "type" }) == "std::vector<int>");
    CHECK(allIn(editor, odd["variablesReference"]).size() == 2);
    CHECK(isSuccess(editor.ask("setVariable",
                               json::Object { { "variablesReference", odd["variablesReference"] },
                                              { "name", "[1]" },
                                              { "value", "33" } })));
    CHECK(Opened { editor }.textOf({ "Locals", "groups", R"(["odd"])" }, "[1]") == "33");
    CHECK(resultOf(R"(groups["odd"][1])") == "33");
}

TEST_CASE("dap.LiveVariables: a value says where it is in memory, and a write there is seen", "[dap]")
{
    auto editor = Editor { { .client = { { "supportsMemoryReferences", true } } } };
    runTo(editor, { .name = "scalars-o0-v4", .source = "scalars.c" }, "changeable");
    auto opened = Opened { editor };
    auto const node = opened.at({ "Arguments", "node", "*" });
    auto const valueOf = [&] {
        auto const all = allIn(editor, node);
        REQUIRE(!all.empty());
        return all.front();
    };
    auto const before = valueOf();
    auto const& reference = before["memoryReference"];
    REQUIRE(reference.asString().has_value());
    // 104 in little endian.
    auto const answer =
        editor.ask("writeMemory", json::Object { { "memoryReference", reference }, { "data", "aAAAAA==" } });
    INFO(json::write(answer));
    CHECK(isSuccess(answer));
    CHECK(textAt(valueOf(), { "value" }) == "104");
    CHECK(textAt(editor.ask("readMemory", json::Object { { "memoryReference", reference }, { "count", 4 } }),
                 { "body", "data" })
          == "aAAAAA==");
}

TEST_CASE("dap.LiveVariables: the machine's locals are shown beside the program's, and known by name",
          "[dap]")
{
    auto editor = Editor { { .client = { { "supportsVariableType", true } } } };
    runTo(editor, Containers, "nested");
    auto const frames = listOf(editor.ask("stackTrace", threadOne()), "stackFrames");
    auto compared = 0;
    for (auto const& frame: frames)
    {
        CAPTURE(textAt(frame, { "name" }));
        for (auto const& scope: listOf(editor.ask("scopes", frameArguments(frame)), "scopes"))
        {
            if (textAt(scope, { "name" }) != "WebAssembly: Locals")
                continue;
            ++compared;
            auto const locals = allIn(editor, scope["variablesReference"]);
            REQUIRE(!locals.empty());
            CHECK(textAt(locals.front(), { "name" }) == "local0");
            CHECK(textAt(locals.front(), { "type" }) == "i32");
            CHECK(textAt(editor.ask("evaluate",
                                    json::Object { { "expression", "local0" }, { "frameId", frame["id"] } }),
                         { "body", "result" })
                  == textAt(locals.front(), { "value" }));
        }
    }
    CHECK(compared >= 2);
}

TEST_CASE("dap.LiveVariables: the expression given for a variable leads to it, however deep it is", "[dap]")
{
    struct Row
    {
        Guest guest;
        std::string_view stop;
        std::vector<std::string_view> among; ///< Some that must be there.
    };
    constexpr auto MostOpened = 50;
    for (auto const& row: std::vector<Row> {
             { Containers,
               "locals",
               { "localVector", "localVector[1]", "localMultiMap[4]", "localFirstVariant" } },
             { Containers, "nested", { "items[0].name", R"(groups["odd"][1])", "found.first" } },
             { { .name = "scalars-o0-v4", .source = "scalars.c" },
               "changeable",
               { "node", "*node", "node->value", "node->next", "local" } },
         })
    {
        CAPTURE(row.guest.name, row.stop);
        auto editor = Editor { { .client = { { "supportsVariableType", true },
                                             { "supportsMemoryReferences", true } } } };
        runTo(editor, row.guest, row.stop);
        auto const frame = listOf(editor.ask("stackTrace", threadOne()), "stackFrames").front();
        auto waiting = std::deque<json::Value> {};
        for (auto const& scope: listOf(editor.ask("scopes", frameArguments(frame)), "scopes"))
            // The statics are many, and take the place of what is deep.
            if (!scope["expensive"].isTrue())
                waiting.push_back(scope["variablesReference"]);
        auto given = std::set<std::string> {};
        for ([[maybe_unused]] auto const turn: std::views::iota(0, MostOpened))
        {
            if (waiting.empty())
                break;
            auto const reference = waiting.front();
            waiting.pop_front();
            for (auto const& each:
                 listOf(editor.ask("variables", opened(reference.asInteger().value())), "variables"))
            {
                if (each["variablesReference"].asInteger().value_or(0) != 0)
                    waiting.push_back(each["variablesReference"]);
                auto const name = each["evaluateName"].asString();
                if (!name.has_value())
                    continue;
                CAPTURE(*name);
                given.emplace(*name);
                auto const answer = editor.ask("evaluate",
                                               json::Object { { "expression", *name },
                                                              { "frameId", frame["id"] },
                                                              { "context", "watch" } });
                CHECK(textAt(answer, { "body", "result" }) == textAt(each, { "value" }));
                CHECK(textAt(answer, { "body", "type" }) == textAt(each, { "type" }));
                CHECK(textAt(answer, { "body", "memoryReference" }) == textAt(each, { "memoryReference" }));
            }
        }
        for (auto const name: row.among)
        {
            CAPTURE(name);
            CHECK(given.contains(std::string { name }));
        }
    }
}

TEST_CASE("dap.LiveVariables: names of the machine and of the program go together in one expression", "[dap]")
{
    auto editor = Editor {};
    runTo(editor, Containers, "nested");
    auto const resultOf = [&](std::string_view expression) {
        auto const answer = editor.ask("evaluate", json::Object { { "expression", expression } });
        INFO(json::write(answer));
        CHECK(isSuccess(answer));
        return textAt(answer, { "body", "result" });
    };
    auto const local = std::stoll(resultOf("local0"));
    CHECK(resultOf("local0 + found.first") == std::format("{}", local + 1));
    CHECK(resultOf(std::format("local0 == {}", local)) == "true");
}

TEST_CASE("dap.LiveVariables: a request is cancelled while it is answered, and the session goes on", "[dap]")
{
    // The statics of the guest, each a container of its own, take long to show.
    auto editor = Editor {};
    runTo(editor, Containers, "globals");
    auto const statics = Opened { editor }.at({ "Statics" });
    auto const arguments = json::Object { { "variablesReference", statics }, { "count", 1000 } };
    auto cancelled = 0;
    for (auto const turn: std::views::iota(0, 200))
    {
        auto const asked = editor.send("variables", arguments);
        // The session has nothing else to do, and takes it soon. How long the answer takes depends on the
        // build, so each turn tries another moment of it.
        std::this_thread::sleep_for(std::chrono::milliseconds { turn % 6 });
        auto const cancel = editor.send("cancel", json::Object { { "requestId", asked } });
        auto const answer = editor.response(asked);
        CHECK(isSuccess(editor.response(cancel)));
        if (isSuccess(answer))
            continue;
        CHECK(textAt(answer, { "message" }) == "cancelled");
        ++cancelled;
        break;
    }
    CHECK(cancelled == 1);
    // Nothing of it is left behind.
    CHECK(isSuccess(editor.ask("variables", arguments)));
    CHECK(isSuccess(editor.ask("continue", threadOne())));
}
