// SPDX-License-Identifier: Apache-2.0
//
// The scopes and variables of a stop as a client gets them, over a source that is made up.
// LiveVariables_test.cpp has those of the debug guests.
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <iterator>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/dap/Limits.hpp>
#include <isoline/dap/Protocol.hpp>
#include <isoline/dap/detail/Requests.hpp>
#include <isoline/dap/detail/SessionLogic.hpp>
#include <isoline/dap/detail/Variables.hpp>
#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/json/Value.hpp>
#include <isoline/json/Writer.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/testing/FakeGuest.hpp>

using namespace isoline::dap;
using namespace isoline::symbols;
namespace server = isoline::dap::detail;
using isoline::dap::detail::Answer;
using isoline::dap::detail::FrameView;
using isoline::dap::detail::Request;
namespace json = isoline::json;

namespace
{

/// What a made-up value is.
struct Made
{
    std::string name {};
    std::string text = "1";
    std::vector<Value> children {};
    /// The count it tells; nothing for one that only a walk can count.
    ChildCount count { 0 };
    WalkEnd end = WalkEnd::Complete; ///< Why its last page ends.
    std::optional<Value> raw {};
    uint32_t most = 1000; ///< The most children it gives at once.
};

/// A page of @p all, as a source gives it.
[[nodiscard]] Children pageOf(
    std::vector<Value> const& all, WalkEnd end, uint32_t most, uint64_t first, uint32_t count)
{
    auto const begin = std::min<uint64_t>(first, all.size());
    auto const last = begin + std::min<uint64_t>({ count, most, all.size() - begin });
    auto page = Children { .end = last < all.size() ? WalkEnd::PageFull : end };
    std::ranges::copy(
        std::span { all }.subspan(static_cast<std::size_t>(begin), static_cast<std::size_t>(last - begin)),
        std::back_inserter(page.values));
    return page;
}

/// A value that is what it was made of.
class MadeValue final: public IValue
{
  public:
    explicit MadeValue(Made made): _made { std::move(made) } {}

    [[nodiscard]] std::string name() const override { return _made.name; }
    [[nodiscard]] std::string typeName() const override { return "int"; }
    [[nodiscard]] std::string text() override { return _made.text; }
    [[nodiscard]] ChildCount childCount() override { return _made.count; }
    [[nodiscard]] Children children(uint64_t first, uint32_t count) override
    {
        return pageOf(_made.children, _made.end, _made.most, first, count);
    }
    [[nodiscard]] std::expected<void, SymbolError> write(std::string_view /*text*/) override { return {}; }
    [[nodiscard]] std::optional<Value> raw() override { return _made.raw; }

  private:
    Made _made;
};

[[nodiscard]] Value make(Made made)
{
    return Value { std::make_shared<MadeValue>(std::move(made)) };
}

/// Numbers named `[0]`, `[1]` and so on.
[[nodiscard]] std::vector<Value> numbers(uint64_t count)
{
    auto values = std::vector<Value> {};
    for (auto const index: std::views::iota(uint64_t { 0 }, count))
        values.push_back(make({ .name = std::format("[{}]", index), .text = std::to_string(index) }));
    return values;
}

/// A source with arguments, locals and statics, the same in every frame.
class MadeSource final: public ISymbolSource
{
  public:
    std::vector<Value> locals {};
    std::vector<Value> statics {};

    [[nodiscard]] std::vector<Scope> scopes(LogicalFrame const& /*frame*/) override
    {
        return { { .name = "Arguments", .kind = ScopeKind::Arguments },
                 { .name = "Locals", .kind = ScopeKind::Locals },
                 { .name = "Statics", .kind = ScopeKind::Statics },
                 { .name = "Registers", .kind = ScopeKind::Other } };
    }
    [[nodiscard]] Children variables(LogicalFrame const& /*frame*/,
                                     Scope const& scope,
                                     IGuest& /*guest*/,
                                     uint64_t first,
                                     uint32_t count) override
    {
        if (scope.kind == ScopeKind::Locals)
            return pageOf(locals, WalkEnd::Complete, 1000, first, count);
        if (scope.kind == ScopeKind::Statics)
            return pageOf(statics, WalkEnd::Complete, 1000, first, count);
        return {};
    }

    // Nothing asks for the rest.
    [[nodiscard]] std::vector<std::string> files() override { return {}; }
    [[nodiscard]] std::vector<std::expected<BreakpointPlaces, SymbolError>> placesOf(
        std::string_view /*path*/, std::span<uint32_t const> /*lines*/) override
    {
        return {};
    }
    [[nodiscard]] std::expected<BreakpointPlaces, SymbolError> placesOfFunction(
        std::string_view /*name*/) override
    {
        return std::unexpected { SymbolError {} };
    }
    [[nodiscard]] std::expected<std::vector<SourcePosition>, SymbolError> linesWithCode(
        std::string_view /*path*/, uint32_t /*firstLine*/, uint32_t /*lastLine*/) override
    {
        return std::unexpected { SymbolError {} };
    }
    [[nodiscard]] std::optional<SourcePosition> positionOf(
        isoline::debug::CodeLocation const& /*where*/) override
    {
        return std::nullopt;
    }
    [[nodiscard]] std::vector<LogicalFrame> stack(IStack& /*physical*/) override { return {}; }
    [[nodiscard]] std::optional<isoline::debug::OffsetRange> prologueAt(
        isoline::debug::CodeLocation const& /*where*/) override
    {
        return std::nullopt;
    }
    [[nodiscard]] StepPlan stepPlan(LogicalFrame const& /*frame*/,
                                    isoline::debug::CodeLocation const& /*where*/,
                                    isoline::debug::ResumeKind /*kind*/) override
    {
        return {};
    }
    [[nodiscard]] std::optional<StepPlan> finishStep(isoline::debug::CodeLocation const& /*where*/,
                                                     isoline::debug::ResumeKind /*kind*/) override
    {
        return std::nullopt;
    }
};

/// A stop with two frames, of which the outer one has no source.
class Stop final: public server::IStoppedFrames
{
  public:
    explicit Stop(Limits const& limits = {}, ClientFeatures const& client = {}):
        variables { *this, limits, client }
    {
    }

    [[nodiscard]] std::optional<FrameView> frame(std::size_t place) override
    {
        return place == 0
                   ? std::optional { FrameView { .source = &source, .frame = &_frame, .guest = &_guest } }
                   : std::nullopt;
    }

    /// The reference of the scope @p number.
    [[nodiscard]] int64_t scope(std::size_t number)
    {
        auto const body = variables.scopes(0).body;
        REQUIRE(body.has_value());
        return (*(*body)["scopes"].asArray())[number]["variablesReference"].asInteger().value();
    }

    /// The answer to `variables`.
    [[nodiscard]] Answer ask(int64_t reference, json::Object arguments = {})
    {
        arguments.set("variablesReference", reference);
        return variables.variables(Request { .command = "variables", .arguments = std::move(arguments) });
    }

    /// The variables of a good answer.
    [[nodiscard]] json::Array list(int64_t reference, json::Object arguments = {})
    {
        auto const answer = ask(reference, std::move(arguments));
        REQUIRE(answer.body.has_value());
        auto const* const all = (*answer.body)["variables"].asArray();
        REQUIRE(all != nullptr);
        return *all;
    }

    MadeSource source {};
    server::Variables variables;

  private:
    LogicalFrame _frame {};
    isoline::symbols::testing::FakeGuest _guest {};
};

constexpr auto Locals = std::size_t { 1 };
constexpr auto Statics = std::size_t { 2 };

/// A client that has @p features and no other.
[[nodiscard]] ClientFeatures clientWith(std::initializer_list<ClientFeature> features)
{
    auto client = ClientFeatures {};
    for (auto const each: features)
        client[static_cast<std::size_t>(each)] = Support::Yes;
    return client;
}

/// `name=value` of each variable, with a `>` behind those that can be opened.
[[nodiscard]] std::vector<std::string> summary(std::span<json::Value const> variables)
{
    auto result = std::vector<std::string> {};
    for (auto const& each: variables)
        result.push_back(std::format("{}={}{}",
                                     each["name"].asString().value_or("?"),
                                     each["value"].asString().value_or("?"),
                                     each["variablesReference"].asInteger() == 0 ? "" : ">"));
    return result;
}

[[nodiscard]] int64_t referenceOf(json::Value const& variable)
{
    return variable["variablesReference"].asInteger().value_or(-1);
}

using Texts = std::vector<std::string>;

} // namespace

TEST_CASE("dap.Variables: scopes say what they are, and which to open only when asked", "[dap]")
{
    auto stop = Stop {};
    auto const answer = stop.variables.scopes(0);
    REQUIRE(answer.body.has_value());
    CHECK(
        json::write(*answer.body)
        == R"({"scopes":[)"
           R"({"name":"Arguments","presentationHint":"arguments","variablesReference":1,"expensive":false},)"
           R"({"name":"Locals","presentationHint":"locals","variablesReference":2,"expensive":false},)"
           R"({"name":"Statics","variablesReference":3,"expensive":true},)"
           R"({"name":"Registers","variablesReference":4,"expensive":false}]})");
    // Asked again it is the same answer, and a frame without a source has none.
    CHECK(stop.variables.scopes(0).body == answer.body);
    CHECK(json::write(stop.variables.scopes(1).body.value()) == R"({"scopes":[]})");
    CHECK(stop.list(1).empty());
}

TEST_CASE("dap.Variables: a variable has a name, a text, a type if the client takes it, and what is in it",
          "[dap]")
{
    auto const variables = std::vector { make({ .name = "a", .text = "5" }),
                                         make({ .name = "p", .children = numbers(1), .count = 1 }),
                                         make({ .name = "broken", .text = "" }) };
    auto plain = Stop {};
    plain.source.locals = variables;
    CHECK(json::write(json::Value { plain.list(plain.scope(Locals)) })
          == R"([{"name":"a","value":"5","variablesReference":0},)"
             R"({"name":"p","value":"1","variablesReference":5},)"
             R"({"name":"broken","value":"not available","variablesReference":0}])");
    auto typed = Stop { {}, clientWith({ ClientFeature::VariableType }) };
    typed.source.locals = variables;
    CHECK(json::write(typed.list(typed.scope(Locals)).front())
          == R"({"name":"a","value":"5","type":"int","variablesReference":0})");
}

TEST_CASE("dap.Variables: names in one answer are unique, and statics are marked", "[dap]")
{
    auto stop = Stop {};
    stop.source.locals = { make({ .name = "i", .text = "1" }),
                           make({ .name = "i", .text = "2" }),
                           make({ .name = "[more]", .text = "3" }) };
    stop.source.statics = { make({ .name = "i", .text = "4" }) };
    CHECK(summary(stop.list(stop.scope(Locals))) == Texts { "i=1", "i (2)=2", "[more] (2)=3" });
    CHECK(
        json::write(stop.list(stop.scope(Statics)).front())
        == R"({"name":"i","value":"4","variablesReference":0,"presentationHint":{"attributes":["static"]}})");
}

TEST_CASE("dap.Variables: a client that does not page gets a hundred at a time, and what leads on", "[dap]")
{
    for (auto const isCounted: { true, false })
    {
        CAPTURE(isCounted);
        auto stop = Stop {};
        // The source gives seven at a time.
        stop.source.locals = { make({ .name = "many",
                                      .children = numbers(250),
                                      .count = isCounted ? ChildCount { 250 } : std::nullopt,
                                      .most = 7 }) };
        auto const many = stop.list(stop.scope(Locals)).front();
        CHECK(many["indexedVariables"].isNull());
        auto page = stop.list(referenceOf(many));
        REQUIRE(page.size() == 101);
        CHECK(summary(page)[99] == "[99]=99");
        CHECK(json::write(page.back())
              == std::format(R"({{"name":"[more]","value":"{}","variablesReference":{},)"
                             R"("presentationHint":{{"kind":"virtual","attributes":["readOnly"]}}}})",
                             isCounted ? "150 more" : "there are more",
                             referenceOf(page.back())));
        page = stop.list(referenceOf(page.back()));
        REQUIRE(page.size() == 101);
        CHECK(summary(page).front() == "[100]=100");
        page = stop.list(referenceOf(page.back()));
        CHECK(page.size() == 50);
        CHECK(summary(page).back() == "[249]=249");
    }
}

TEST_CASE("dap.Variables: a client that pages is told how many there are, and gets those it asks for",
          "[dap]")
{
    auto stop = Stop { {}, clientWith({ ClientFeature::VariablePaging }) };
    auto const raw = make({ .name = "many", .text = "{...}", .children = numbers(1), .count = 1 });
    stop.source.locals = {
        make({ .name = "many", .children = numbers(2500), .count = 2500, .raw = raw }),
        make({ .name = "few", .children = numbers(100), .count = 100 }),
    };
    auto const all = stop.list(stop.scope(Locals));
    CHECK(all[0]["indexedVariables"].asInteger() == 2500);
    CHECK(all[0]["namedVariables"].asInteger() == 1);
    CHECK(all[1]["indexedVariables"].isNull());

    auto const many = referenceOf(all[0]);
    auto page = stop.list(many, { { "filter", "indexed" }, { "start", 2400 }, { "count", 100 } });
    CHECK(page.size() == 100);
    CHECK(summary(page).back() == "[2499]=2499");
    page = stop.list(many, { { "filter", "indexed" }, { "start", 0 }, { "count", 3 } });
    CHECK(summary(page) == Texts { "[0]=0", "[1]=1", "[2]=2" });
    CHECK(summary(stop.list(many, { { "filter", "named" } })) == Texts { "[raw]={...}>" });
    CHECK(stop.list(many, { { "start", 9999 }, { "count", 3 } }).empty());
    // More than an answer may have.
    page = stop.list(many, { { "start", 0 }, { "count", 2500 } });
    CHECK(page.size() == 1001);
    CHECK(page.back()["name"].asString() == "[raw]");
    // Without a count, it is as for any client.
    page = stop.list(many);
    CHECK(page.size() == 102);
    CHECK(page[100]["name"].asString() == "[more]");

    auto const few = referenceOf(all[1]);
    CHECK(stop.list(few).size() == 100);
    CHECK(stop.list(few, { { "filter", "named" } }).size() == 100);
    CHECK(stop.ask(few, { { "filter", "other" } }).body.error().code == RequestErrorCode::BadValue);
    CHECK(stop.list(few, { { "start", -5 }, { "count", -1 } }).size() == 100);
}

TEST_CASE("dap.Variables: where a walk ends with something wrong, the last child says what", "[dap]")
{
    for (auto const& row: WalkEndTable)
    {
        if (row.message.empty())
            continue;
        auto stop = Stop {};
        stop.source.locals = {
            make({ .name = "list", .children = numbers(2), .count = std::nullopt, .end = row.end }),
            make({ .name = "none", .count = std::nullopt, .end = row.end }),
        };
        auto const all = stop.list(stop.scope(Locals));
        auto const end = std::format("[end]={}", row.message);
        CHECK(summary(stop.list(referenceOf(all[0]))) == Texts { "[0]=0", "[1]=1", end });
        CHECK(summary(stop.list(referenceOf(all[1]))) == Texts { end });
    }
}

TEST_CASE("dap.Variables: what a formatter hides is there as [raw], also of a value without children",
          "[dap]")
{
    auto stop = Stop {};
    auto const raw = make({ .name = "text", .text = "{...}", .children = numbers(2), .count = 2 });
    stop.source.locals = { make({ .name = "text", .text = "\"a\"", .raw = raw }) };
    auto const all = stop.list(stop.scope(Locals));
    CHECK(summary(all) == Texts { "text=\"a\">" });
    auto const inside = stop.list(referenceOf(all[0]));
    CHECK(json::write(json::Value { inside })
          == R"([{"name":"[raw]","value":"{...}","variablesReference":6,)"
             R"("presentationHint":{"kind":"virtual","attributes":["readOnly"]}}])");
    // It has no raw form of its own.
    CHECK(summary(stop.list(referenceOf(inside[0]))) == Texts { "[0]=0", "[1]=1" });
}

TEST_CASE("dap.Variables: a reference of an earlier stop is refused as such, and one never given as none",
          "[dap]")
{
    auto stop = Stop {};
    stop.source.locals = { make({ .name = "p", .children = numbers(1), .count = 1 }) };
    auto const value = referenceOf(stop.list(stop.scope(Locals)).front());
    CHECK(stop.ask(value).body.has_value());
    CHECK(stop.ask(0).body.error().code == RequestErrorCode::BadValue);
    CHECK(server::describe(stop.ask(77).body.error()) == "there is no reference 77");
    stop.variables.resumed();
    CHECK(stop.ask(value).body.error().code == RequestErrorCode::StaleReference);
    CHECK(stop.scope(Locals) > value);
}

TEST_CASE("dap.Variables: what a stop may keep is bounded, and a person is told what to do", "[dap]")
{
    auto stop = Stop { Limits { .referencesOfStop = 10 } };
    stop.source.locals = numbers(20);
    auto const answer = stop.ask(stop.scope(Locals));
    REQUIRE_FALSE(answer.body.has_value());
    CHECK(server::describe(answer.body.error()).starts_with("too many variables were opened at this stop"));
    stop.variables.resumed();
    CHECK(stop.scope(Locals) > 0);
}

TEST_CASE("dap.Variables: past the last reference of a session values show without what is in them", "[dap]")
{
    auto stop = Stop { Limits { .references = 5 } };
    stop.source.locals = { make({ .name = "a", .children = numbers(1), .count = 1 }),
                           make({ .name = "b", .children = numbers(1), .count = 1 }),
                           make({ .name = "c", .children = numbers(1), .count = 1 }) };
    auto const answer = stop.ask(stop.scope(Locals));
    REQUIRE(answer.body.has_value());
    CHECK(summary(*(*answer.body)["variables"].asArray()) == Texts { "a=1>", "b=1", "c=1" });
    // It is told once.
    REQUIRE(answer.events.size() == 1);
    CHECK(json::write(answer.events.front()).contains("no more can be"));
    CHECK(stop.ask(stop.scope(Locals)).events.empty());
}
