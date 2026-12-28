// SPDX-License-Identifier: Apache-2.0
//
// The scopes and variables of a stop as a client gets them, over a source that is made up.
// LiveVariables_test.cpp has those of the debug guests.
#include <core/Clock.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/dap/ByteStream.hpp>
#include <isoline/dap/Limits.hpp>
#include <isoline/dap/Protocol.hpp>
#include <isoline/dap/detail/Events.hpp>
#include <isoline/dap/detail/Requests.hpp>
#include <isoline/dap/detail/SessionLogic.hpp>
#include <isoline/dap/detail/Variables.hpp>
#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/json/Value.hpp>
#include <isoline/json/Writer.hpp>
#include <isoline/symbols/DwarfSymbols.hpp>
#include <isoline/symbols/PausedGuestStack.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/testing/FakeGuest.hpp>
#include <isoline/symbols/testing/LiveGuest.hpp>

using namespace isoline::dap;
using namespace isoline::symbols;
using isoline::symbols::testing::LiveGuest;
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
    std::string type = "int";
    std::vector<Value> children {};
    /// The count it tells; nothing for one that only a walk can count.
    ChildCount count { 0 };
    WalkEnd end = WalkEnd::Complete; ///< Why its last page ends.
    std::optional<Value> raw {};
    uint32_t most = 1000; ///< The most children it gives at once.
    std::optional<ValuePlace> place {};
    std::optional<AnyNumber> number {};
    std::function<void()> onText {}; ///< Called each time its text is read.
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
    [[nodiscard]] std::string typeName() const override { return _made.type; }
    [[nodiscard]] std::optional<ValuePlace> place() override { return _made.place; }
    [[nodiscard]] std::optional<AnyNumber> number() override { return _made.number; }
    [[nodiscard]] std::string text() override
    {
        if (_made.onText != nullptr)
            _made.onText();
        return _made.text;
    }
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

/// What a changing list has: numbers in a list, and how often they were changed.
struct Numbers
{
    std::vector<std::string> names { "a", "b", "b" };
    std::vector<std::string> values { "1", "2", "3" };
    uint64_t parts = 0; ///< How many parts each number has.
    int writes = 0;
    /// The address of each number, which goes with it where the list loses one.
    std::vector<uint64_t> addresses { 10, 11, 12 };
};

/// A value over Numbers: the list, one of its numbers, or the list without its formatter. It fails the test
/// if it is asked anything after a write that came later than it.
class Fleeting final: public IValue
{
  public:
    enum class What : uint8_t
    {
        List,
        Raw,
        Number,
        Part, ///< Of a number: a value that has the number's text.
    };

    Fleeting(Numbers& numbers, What what, std::size_t place = 0):
        _numbers { &numbers }, _what { what }, _place { place }, _writes { numbers.writes }
    {
    }

    [[nodiscard]] std::string name() const override
    {
        if (_what == What::Part)
            return "part";
        return _what == What::Number ? now().names.at(_place) : "list";
    }
    [[nodiscard]] std::string typeName() const override { return "int"; }
    [[nodiscard]] std::string text() override
    {
        return isNumber() ? now().values.at(_place) : std::format("size {}", now().values.size());
    }
    [[nodiscard]] ChildCount childCount() override
    {
        if (_what == What::Part)
            return 0;
        return _what == What::Number ? now().parts : uint64_t { now().values.size() };
    }
    [[nodiscard]] Children children(uint64_t first, uint32_t count) override
    {
        auto page = Children {};
        if (isNumber())
        {
            if (first < *childCount())
                page.values.emplace_back(std::make_shared<Fleeting>(*_numbers, What::Part, _place));
            return page;
        }
        for (auto const place: std::views::iota(std::size_t { 0 }, now().values.size()))
            if (place >= first && place - first < count)
                page.values.emplace_back(std::make_shared<Fleeting>(*_numbers, What::Number, place));
        page.end = first + page.values.size() < now().values.size() ? WalkEnd::PageFull : WalkEnd::Complete;
        return page;
    }
    [[nodiscard]] std::expected<void, SymbolError> write(std::string_view text) override
    {
        if (_what != What::Number && _what != What::Part)
            return std::unexpected { SymbolError { .code = SymbolErrorCode::NotWritable,
                                                   .detail = "it is made of parts" } };
        auto& numbers = now();
        ++numbers.writes;
        // These take the last number away, or the first, whichever is written.
        if (text == "shrink")
        {
            numbers.names.pop_back();
            numbers.values.pop_back();
            numbers.addresses.pop_back();
        }
        else if (text == "shift")
        {
            numbers.names.pop_back();
            numbers.values.erase(numbers.values.begin());
            numbers.addresses.erase(numbers.addresses.begin());
        }
        else if (text == "empty")
            numbers = Numbers { .names = {}, .values = {}, .writes = numbers.writes, .addresses = {} };
        else
            numbers.values.at(_place) = text;
        return {};
    }
    [[nodiscard]] std::optional<Value> raw() override
    {
        return _what == What::List
                   ? std::optional { Value { std::make_shared<Fleeting>(*_numbers, What::Raw) } }
                   : std::nullopt;
    }

    [[nodiscard]] std::optional<ValuePlace> place() override
    {
        return isNumber() ? std::optional { ValuePlace { .at = now().addresses.at(_place) } } : std::nullopt;
    }

  private:
    [[nodiscard]] bool isNumber() const { return _what == What::Number || _what == What::Part; }

    [[nodiscard]] Numbers& now() const
    {
        INFO("a value is used after a write");
        REQUIRE(_writes == _numbers->writes);
        return *_numbers;
    }

    Numbers* _numbers;
    What _what;
    std::size_t _place;
    int _writes; ///< Those there were when it was read.
};

/// A source with arguments, locals and statics, the same in every frame.
class MadeSource final: public ISymbolSource
{
  public:
    std::vector<Value> locals {};
    std::vector<Value> statics {};
    std::optional<Numbers> numbers {}; ///< Where set, the one local is a list over them.
    std::string doubt {};              ///< Where set, why any name that is not found may be there.
    int lookups = 0;                   ///< How many names were looked up.
    std::function<void()> onLookup {}; ///< Called for each.

    [[nodiscard]] Lookup lookup(LogicalFrame const& frame,
                                std::string_view name,
                                IGuest& guest,
                                NameWalk& walk) override
    {
        ++lookups;
        if (onLookup != nullptr)
            onLookup();
        auto found = ISymbolSource::lookup(frame, name, guest, walk);
        if (!found.value.has_value() && !doubt.empty())
            return { .certainty = Certainty::Uncertain, .detail = doubt };
        return found;
    }

    /// Whether it has debug information for the function of the frame.
    enum class Knowledge : uint8_t
    {
        Nothing,
        Something,
    };
    Knowledge knowledge = Knowledge::Something;
    SourceLanguage language = SourceLanguage::Unknown;

    [[nodiscard]] SourceLanguage languageOf(LogicalFrame const& /*frame*/) override { return language; }

    [[nodiscard]] std::vector<Scope> scopes(LogicalFrame const& /*frame*/) override
    {
        if (knowledge == Knowledge::Nothing)
            return {};
        auto all = std::vector<Scope> { { .name = "Arguments", .kind = ScopeKind::Arguments },
                                        { .name = "Locals", .kind = ScopeKind::Locals },
                                        { .name = "Statics", .kind = ScopeKind::Statics },
                                        { .name = "Registers", .kind = ScopeKind::Other } };
        std::erase_if(all, [this](Scope const& each) { return each.kind == gone; });
        return all;
    }
    std::optional<ScopeKind> gone {}; ///< Where set, the kind of a scope that it has no more.
    [[nodiscard]] Children variables(LogicalFrame const& /*frame*/,
                                     Scope const& scope,
                                     IGuest& /*guest*/,
                                     uint64_t first,
                                     uint32_t count) override
    {
        if (scope.kind == ScopeKind::Locals && numbers.has_value())
            return pageOf({ Value { std::make_shared<Fleeting>(*numbers, Fleeting::What::List) } },
                          WalkEnd::Complete,
                          1000,
                          first,
                          count);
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
                                                     isoline::debug::ResumeKind /*kind*/,
                                                     SteppedFrame /*frame*/) override
    {
        return std::nullopt;
    }
};

[[nodiscard]] int64_t referenceOf(json::Value const& variable)
{
    return variable["variablesReference"].asInteger().value_or(-1);
}

/// A stop with two frames, of which the outer one has no source.
class Stop final: public server::IStoppedFrames, public server::IRequestWatch
{
  public:
    explicit Stop(Limits const& limits = {}, ClientFeatures const& client = {}):
        variables { *this, *this, limits, client }
    {
    }

    [[nodiscard]] std::vector<FrameView> views(std::size_t place) override
    {
        if (place != 0)
            return {};
        auto all = std::vector<FrameView> {
            { .level = FrameView::Level::Program, .source = &source, .frame = &_frame, .guest = &_guest }
        };
        if (machine.has_value())
            all.push_back({ .level = FrameView::Level::Machine,
                            .source = &*machine,
                            .frame = &_frame,
                            .guest = &_guest });
        return all;
    }

    [[nodiscard]] std::optional<std::string> memoryReference(std::size_t place, uint64_t address) override
    {
        return std::format("{}:{}", place, address);
    }

    [[nodiscard]] std::optional<std::string> whyReadOnly(std::size_t /*place*/) override
    {
        return std::nullopt;
    }

    [[nodiscard]] bool isCancelled(int64_t seq) override
    {
        if (events != nullptr)
            return events->isCancelled(seq, now += betweenQuestions);
        return seq == 7 && questions++ >= patience;
    }
    [[nodiscard]] bool isClientGone() override
    {
        return events != nullptr && events->isClientGone(now += betweenQuestions);
    }

    /// The answer to `evaluate`.
    [[nodiscard]] Answer evaluate(std::string_view expression,
                                  std::string_view context,
                                  std::size_t place = 0)
    {
        return variables.evaluate(
            place,
            Request { .command = "evaluate",
                      .arguments = json::Object { { "expression", expression }, { "context", context } } });
    }

    /// What a good answer to `evaluate` says, and whether there is something in it.
    [[nodiscard]] std::string result(std::string_view expression, std::string_view context = "repl")
    {
        auto const answer = evaluate(expression, context);
        if (!answer.body.has_value())
            return "error: " + server::describe(answer.body.error());
        return std::string { (*answer.body)["result"].asString().value_or("?") }
               + (referenceOf(*answer.body) != 0 ? ">" : "");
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

    /// The answer to `setVariable`.
    [[nodiscard]] Answer set(int64_t reference, std::string_view name, std::string_view value)
    {
        return variables.setVariable(Request {
            .command = "setVariable",
            .arguments =
                json::Object { { "variablesReference", reference }, { "name", name }, { "value", value } } });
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
    std::optional<MadeSource> machine {};     ///< Where set, the machine's view.
    server::EventQueue* events = nullptr;     ///< Where set, what is asked instead of the next two.
    core::SteadyTimePoint now {};             ///< The time of the last such question.
    core::SteadyDuration betweenQuestions {}; ///< What passes from one to the next.
    int patience = 0;                         ///< How often request 7 is not cancelled yet.
    int questions = 0;                        ///< How often it was asked about.
    server::Variables variables;

  private:
    LogicalFrame _frame {};
    isoline::symbols::testing::FakeGuest _guest {};
};

/// A stop with one frame, of a source that is no test's.
class RealStop final: public server::IStoppedFrames, public server::IRequestWatch
{
  public:
    RealStop(ISymbolSource& source, LogicalFrame const& frame, IGuest& guest):
        variables { *this, *this, Limits {}, ClientFeatures {} },
        _source { &source },
        _frame { &frame },
        _guest { &guest }
    {
    }

    [[nodiscard]] std::vector<FrameView> views(std::size_t /*place*/) override
    {
        return {
            { .level = FrameView::Level::Program, .source = _source, .frame = _frame, .guest = _guest }
        };
    }
    [[nodiscard]] std::optional<std::string> memoryReference(std::size_t /*place*/,
                                                             uint64_t /*address*/) override
    {
        return std::nullopt;
    }
    [[nodiscard]] std::optional<std::string> whyReadOnly(std::size_t /*place*/) override
    {
        return std::nullopt;
    }
    [[nodiscard]] bool isCancelled(int64_t /*seq*/) override { return false; }
    [[nodiscard]] bool isClientGone() override { return false; }

    server::Variables variables;

  private:
    ISymbolSource* _source;
    LogicalFrame const* _frame;
    IGuest* _guest;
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

using Texts = std::vector<std::string>;

/// Why a request was refused.
[[nodiscard]] std::string refusalOf(Answer const& answer)
{
    return answer.body.has_value() ? "it was not refused" : server::describe(answer.body.error());
}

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

TEST_CASE("dap.Variables: each answer says when a stop has no room for more", "[dap]")
{
    // The four scopes take four references, and each variable that is shown one name.
    auto const inner = make({ .name = "x", .text = "0" });
    auto const opened = make({ .name = "a", .children = { inner }, .count = 1 });
    auto const stopWith = [&](std::size_t room, std::vector<Value> locals) {
        auto stop = std::make_unique<Stop>(Limits { .referencesOfStop = room });
        stop->source.locals = std::move(locals);
        return stop;
    };
    constexpr auto Full = std::string_view { "too many variables were opened at this stop" };
    SECTION("the scopes themselves")
    {
        CHECK(refusalOf(stopWith(3, {})->variables.scopes(0)).starts_with(Full));
    }
    SECTION("what is in a variable")
    {
        auto const stop = stopWith(5, { opened });
        CHECK(refusalOf(stop->ask(stop->scope(Locals))).starts_with(Full));
        auto const roomy = stopWith(6, { opened });
        CHECK(summary(roomy->list(roomy->scope(Locals))) == Texts { "a=1>" });
    }
    SECTION("the result of an expression")
    {
        CHECK(stopWith(0, { opened })->result("a").starts_with(std::format("error: {}", Full)));
        CHECK(stopWith(1, { opened })->result("a") == "1>");
    }
    SECTION("the rest of a long list")
    {
        auto few = Stop { Limits { .variablesOfPage = 2, .referencesOfStop = 6 } };
        few.source.locals = numbers(3);
        CHECK(refusalOf(few.ask(few.scope(Locals))).starts_with(Full));
        auto enough = Stop { Limits { .variablesOfPage = 2, .referencesOfStop = 7 } };
        enough.source.locals = numbers(3);
        CHECK(enough.list(enough.scope(Locals)).size() == 3);
    }
    SECTION("a value without its formatter")
    {
        auto const list =
            make({ .name = "list", .raw = make({ .name = "list", .children = { inner }, .count = 1 }) });
        // The scopes, the list's name and its reference.
        auto const stop = stopWith(6, { list });
        CHECK(refusalOf(stop->ask(referenceOf(stop->list(stop->scope(Locals)).front()))).starts_with(Full));
    }
    SECTION("a name that is taken by what the server adds")
    {
        auto const stop = stopWith(4, { make({ .name = "[more]" }) });
        CHECK(refusalOf(stop->ask(stop->scope(Locals))).starts_with(Full));
    }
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
    // More than an answer may have: it says that there are others, and leads to them.
    page = stop.list(many, { { "filter", "indexed" }, { "start", 0 }, { "count", 2500 } });
    REQUIRE(page.size() == 1001);
    CHECK(summary(page)[999] == "[999]=999");
    CHECK(summary(page).back() == "[more]=1500 more>");
    page = stop.list(referenceOf(page.back()), { { "start", 500 }, { "count", 1000 } });
    CHECK(page.size() == 1000);
    CHECK(summary(page).back() == "[2499]=2499");
    page = stop.list(many, { { "start", 0 }, { "count", 2500 } });
    CHECK(page.size() == 1002);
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
    CHECK(refusalOf(stop.ask(77)) == "there is no reference 77");
    CHECK(stop.ask(77).body == stop.ask(77).body);
    CHECK(stop.ask(77).body != stop.ask(78).body);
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

TEST_CASE("dap.Variables: a change is of the variable that was shown by the name, and nothing old is used",
          "[dap]")
{
    auto stop = Stop { {}, clientWith({ ClientFeature::VariableType, ClientFeature::InvalidatedEvent }) };
    stop.source.numbers.emplace();
    auto const list = referenceOf(stop.list(stop.scope(Locals)).front());
    CHECK(summary(stop.list(list)) == Texts { "a=1", "b=2", "b (2)=3", "[raw]=size 3>" });
    auto const raw = referenceOf(stop.list(list).back());

    auto const answer = stop.set(list, "b (2)", " 7 ");
    REQUIRE(answer.body.has_value());
    CHECK(json::write(*answer.body) == R"({"value":"7","type":"int","variablesReference":0})");
    REQUIRE(answer.events.size() == 1);
    CHECK(json::write(answer.events.front())
          == R"({"type":"event","event":"invalidated","body":{"areas":["variables"]}})");
    CHECK(stop.source.numbers->values == Texts { "1", "2", "7" });

    // What was opened stays open, and is read again: a value of before would fail the test.
    CHECK(summary(stop.list(list)) == Texts { "a=1", "b=2", "b (2)=7", "[raw]=size 3>" });
    CHECK(stop.set(list, "b", "8").body.has_value());
    CHECK(summary(stop.list(raw)) == Texts { "a=1", "b=8", "b (2)=7" });
    CHECK(stop.set(raw, "a", "9").body.has_value());
    CHECK(stop.source.numbers->values == Texts { "9", "8", "7" });
}

TEST_CASE("dap.Variables: what cannot be changed says why, and nothing is told to be out of date", "[dap]")
{
    auto stop = Stop { {}, clientWith({ ClientFeature::InvalidatedEvent }) };
    stop.source.numbers.emplace();
    auto const locals = stop.scope(Locals);
    auto const list = referenceOf(stop.list(locals).front());
    struct Row
    {
        int64_t reference;
        std::string_view name;
        std::string_view why;
    };
    // Nothing of the list was shown yet.
    CHECK(refusalOf(stop.set(list, "a", "1")) == "no variable `a` was shown there");
    CHECK(stop.list(list).size() == 4);
    for (auto const& row: std::vector<Row> {
             { locals, "list", "the value cannot be changed: it is made of parts" },
             { list, "c", "no variable `c` was shown there" },
             { list, "[raw]", "`[raw]` is no variable of the program, and cannot be changed" },
             { 99, "a", "there is no reference 99" },
         })
    {
        CAPTURE(row.name);
        auto const answer = stop.set(row.reference, row.name, "1");
        REQUIRE_FALSE(answer.body.has_value());
        CHECK(server::describe(answer.body.error()) == row.why);
        CHECK(answer.events.empty());
    }
    CHECK(stop.source.numbers->writes == 0);
    stop.variables.resumed();
    CHECK(stop.set(list, "a", "1").body.error().code == RequestErrorCode::StaleReference);
}

TEST_CASE("dap.Variables: a variable that a change took away is not mistaken for another", "[dap]")
{
    auto stop = Stop {};
    stop.source.numbers.emplace();
    auto const list = referenceOf(stop.list(stop.scope(Locals)).front());
    CHECK(stop.list(list).size() == 4);
    // The client takes no such event, so there is none.
    auto const answer = stop.set(list, "a", "shrink");
    CHECK(answer.body.has_value());
    CHECK(answer.events.empty());
    CHECK(refusalOf(stop.set(list, "b (2)", "5")) == "`b` is no longer there");
    // Another one stands at the place of a variable the client was shown.
    stop.source.numbers->names = { "x", "b" };
    CHECK(refusalOf(stop.set(list, "a", "5")) == "`a` is no longer there");
    CHECK(stop.source.numbers->values == Texts { "1", "2" });
}

TEST_CASE("dap.Variables: after a change whatever was opened is read again, by the way that led to it",
          "[dap]")
{
    auto stop = Stop { Limits { .variablesOfPage = 2 } };
    stop.source.numbers = Numbers { .parts = 1 };
    auto const list = referenceOf(stop.list(stop.scope(Locals)).front());
    auto const first = stop.list(list);
    CHECK(summary(first) == Texts { "a=1>", "b=2>", "[more]=1 more>", "[raw]=size 3>" });
    auto const behind = referenceOf(first[2]);
    auto const raw = referenceOf(first[3]);
    auto const ofRaw = referenceOf(stop.list(raw).front());
    auto const last = referenceOf(stop.list(behind).front());
    CHECK(summary(stop.list(last)) == Texts { "part=3" });

    // Each is asked first after a change, so that nothing on the way to it was read again before.
    struct Row
    {
        int64_t reference;
        Texts shown;
    };
    for (auto const& row: std::vector<Row> {
             { behind, { "b (2)=5>" } },
             { last, { "part=5" } },
             { ofRaw, { "part=1" } },
             { raw, { "a=1>", "b=2>", "[more]=1 more>" } },
         })
    {
        CAPTURE(row.reference);
        CHECK(stop.set(list, "b (2)", "5").body.has_value());
        CHECK(stop.variables.changed().empty());
        CHECK(summary(stop.list(row.reference)) == row.shown);
    }

    // The list became shorter: what was behind its end is gone, and what is left is there.
    CHECK(stop.set(list, "a", "shrink").body.has_value());
    CHECK(refusalOf(stop.ask(last)) == "the value is no longer there");
    CHECK(stop.list(behind).empty());
    CHECK(summary(stop.list(list)) == Texts { "a=1>", "b=2>", "[raw]=size 2>" });
}

TEST_CASE("dap.Variables: a value is gone where one that it is in is", "[dap]")
{
    auto stop = Stop {};
    auto const inner =
        make({ .name = "inner", .children = { make({ .name = "a", .text = "1" }) }, .count = 1 });
    stop.source.locals = { make({ .name = "pair", .children = { inner }, .count = 1 }) };
    auto const pairs = referenceOf(stop.list(stop.scope(Locals)).front());
    auto const reference = referenceOf(stop.list(pairs).front());
    CHECK(summary(stop.list(reference)) == Texts { "a=1" });

    // On the way down to it `pair` is read first.
    stop.source.locals.clear();
    CHECK(stop.variables.changed().empty());
    CHECK(refusalOf(stop.ask(reference)) == "the value is no longer there");
}

TEST_CASE("dap.Variables: a scope that is gone is told to be, and no other is taken for it", "[dap]")
{
    // A source may have fewer scopes than before at one stop: there is none of the statics where it has no
    // room for the names of the unit any more.
    struct Row
    {
        ScopeKind gone;
        std::size_t number; ///< Its place among the scopes.
        std::string_view refusal;
    };
    for (auto const& row: { Row { ScopeKind::Other, 3, "`Registers` is no longer there" },
                            Row { ScopeKind::Statics, 2, "`Statics` is no longer there" },
                            Row { ScopeKind::Arguments, 0, "`Arguments` is no longer there" } })
    {
        CAPTURE(row.refusal);
        auto stop = Stop {};
        stop.source.locals = { make({ .name = "a", .text = "1" }) };
        stop.source.statics = { make(
            { .name = "s", .children = { make({ .name = "c", .text = "2" }) }, .count = 1 }) };
        auto const locals = stop.scope(Locals);
        auto const statics = stop.scope(Statics);
        auto const inStatics = referenceOf(stop.list(statics).front());
        auto const reference = stop.scope(row.number);

        stop.source.gone = row.gone;
        CHECK(refusalOf(stop.ask(reference)) == row.refusal);
        CHECK(refusalOf(stop.set(reference, "s", "5")) == row.refusal);
        CHECK(summary(stop.list(locals)) == Texts { "a=1" });
        if (row.gone == ScopeKind::Statics)
        {
            // What is in it is still known, until it has to be read again.
            CHECK(summary(stop.list(inStatics)) == Texts { "c=2" });
            CHECK(stop.variables.changed().empty());
            CHECK(refusalOf(stop.ask(inStatics)) == row.refusal);
        }
        else
            CHECK(summary(stop.list(statics)) == Texts { "s=1>" });

        // It is the same one where it is there again.
        stop.source.gone.reset();
        CHECK(stop.scope(row.number) == reference);
        CHECK(stop.ask(reference).body.has_value());
    }
}

TEST_CASE("dap.Variables: the rest of a scope that is gone is gone, too", "[dap]")
{
    auto stop = Stop { Limits { .variablesOfPage = 1 } };
    stop.source.statics = { make({ .name = "a", .text = "1" }), make({ .name = "b", .text = "2" }) };
    auto const first = stop.list(stop.scope(Statics));
    REQUIRE(first.size() == 2);
    CHECK(first.back()["name"].asString() == "[more]");
    auto const more = referenceOf(first.back());
    CHECK(summary(stop.list(more)) == Texts { "b=2" });

    stop.source.gone = ScopeKind::Statics;
    CHECK(refusalOf(stop.ask(more)) == "`Statics` is no longer there");
}

TEST_CASE("dap.Variables: a scope of the machine is not taken for one of the program", "[dap]")
{
    auto stop = Stop {};
    stop.source.locals = { make({ .name = "a", .text = "1" }) };
    stop.machine.emplace();
    stop.machine->locals = { make({ .name = "local0", .text = "2" }) };
    auto const ofProgram = stop.scope(Locals);
    auto const ofMachine = stop.scope(4 + Locals);
    CHECK(summary(stop.list(ofMachine)) == Texts { "local0=2" });
    stop.source.gone = ScopeKind::Locals;
    CHECK(refusalOf(stop.ask(ofProgram)) == "`Locals` is no longer there");
    CHECK(summary(stop.list(ofMachine)) == Texts { "local0=2" });
}

TEST_CASE("dap.Variables: the statics of a program whose names took the room are told to be gone", "[dap]")
{
    // The index of a unit's names is there only while it fits into the room, which the names of all functions
    // take a part of for good, once somebody asks for one.
    auto live = LiveGuest { "names-o0-v4" };
    live.breakAtLineWith("names.cpp", "// stop: other-source\n");
    auto stops = 0;
    live.onStopped = [&](isoline::debug::PausedGuest& paused) {
        if (stops++ > 0)
            return isoline::debug::Resume {};
        auto physical = PausedGuestStack { paused, live.module() };
        auto const opened = [&](uint64_t budget) {
            return DwarfSymbols::create(isoline::debug::CodeMap::of(live.module()).value(),
                                        { .memoryBudget = budget });
        };
        // The scopes that a client is shown, by their names.
        auto const scopesOf = [](RealStop& real) {
            auto all = std::map<std::string, int64_t> {};
            auto const body = real.variables.scopes(0).body;
            REQUIRE(body.has_value());
            for (auto const& each: *(*body)["scopes"].asArray())
                all.emplace(each["name"].asString().value_or(""), referenceOf(each));
            return all;
        };
        auto const hasStatics = [&](uint64_t budget) {
            auto const source = opened(budget);
            if (!source.has_value())
                return false;
            auto const frame = (*source)->stack(physical).front();
            auto real = RealStop { **source, frame, physical.guest(frame.physicalFrame) };
            return scopesOf(real).contains("Statics");
        };
        // The smallest budget that has room for them has none to spare.
        auto tooSmall = uint64_t { 0 };
        auto enough = SymbolOptions {}.memoryBudget;
        REQUIRE(hasStatics(enough));
        while (enough - tooSmall > 1)
        {
            auto const middle = tooSmall + ((enough - tooSmall) / 2);
            (hasStatics(middle) ? enough : tooSmall) = middle;
        }

        auto const source = opened(enough);
        REQUIRE(source.has_value());
        auto const frame = (*source)->stack(physical).front();
        auto real = RealStop { **source, frame, physical.guest(frame.physicalFrame) };
        auto const statics = scopesOf(real).at("Statics");
        auto const ask = [&] {
            return real.variables.variables(
                Request { .arguments = json::Object { { "variablesReference", statics } } });
        };
        CHECK(ask().body.has_value());
        CHECK_FALSE((*source)->placesOfFunction("nobody").has_value());
        CHECK_FALSE(scopesOf(real).contains("Statics"));
        CHECK(refusalOf(ask()) == "`Statics` is no longer there");
        return isoline::debug::Resume {};
    };
    static_cast<void>(live.run());
    CHECK(stops > 0);
}

TEST_CASE("dap.Variables: names and types are cut, and those that are one then are told apart", "[dap]")
{
    auto stop =
        Stop { Limits { .nameBytes = 4, .typeBytes = 4 }, clientWith({ ClientFeature::VariableType }) };
    stop.source.locals = { make({ .name = "abcdef", .text = "1", .type = "a long type" }),
                           make({ .name = "abcdxy", .text = "2" }),
                           make({ .name = "abcd", .text = "3" }) };
    auto const locals = stop.scope(Locals);
    auto const all = stop.list(locals);
    CHECK(summary(all) == Texts { "abcd...=1", "abcd... (2)=2", "abcd=3" });
    CHECK(all.front()["type"].asString() == "a lo...");
    CHECK(stop.set(locals, "abcd... (2)", "5").body.has_value());

    // Another child at the place of one is not taken for it, though both are cut to the same.
    stop.source.locals[1] = make({ .name = "abcdzz", .text = "2" });
    CHECK(refusalOf(stop.set(locals, "abcd... (2)", "5")) == "`abcd...` is no longer there");
}

TEST_CASE("dap.Variables: an answer has no more texts than it may, and leads to the rest", "[dap]")
{
    auto stop =
        Stop { Limits { .variableBytesOfAnswer = 200 }, clientWith({ ClientFeature::VariablePaging }) };
    for (auto const index: std::views::iota(0, 10))
        stop.source.locals.push_back(
            make({ .name = std::format("v{}", index), .text = std::string(80, 'x') }));
    auto const locals = stop.scope(Locals);
    auto seen = Texts {};
    auto reference = locals;
    auto answers = 0;
    while (reference != 0)
    {
        ++answers;
        auto const page = stop.list(reference, { { "count", 10 } });
        CHECK(page.size() <= 3);
        reference = 0;
        for (auto const& each: page)
            if (each["name"].asString() == "[more]")
                reference = referenceOf(each);
            else
                seen.emplace_back(each["name"].asString().value_or("?"));
    }
    CHECK(answers == 5);
    CHECK(seen == Texts { "v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7", "v8", "v9" });
}

TEST_CASE("dap.Variables: an expression is shown as a variable is, and opened", "[dap]")
{
    auto stop = Stop { Limits {}, clientWith({ ClientFeature::VariableType }) };
    stop.source.locals = { make({ .name = "count", .text = "3" }),
                           make({ .name = "pair",
                                  .text = "{...}",
                                  .children = { make({ .name = "first", .text = "4" }) },
                                  .count = 1 }) };
    CHECK(json::write(stop.evaluate("count", "watch").body.value())
          == R"({"result":"3","type":"int","variablesReference":0})");
    CHECK(json::write(stop.evaluate("1 + 2", "hover").body.value())
          == R"({"result":"3","variablesReference":0})");
    CHECK(stop.result("pair.first") == "4");
    auto const pair = referenceOf(stop.evaluate("pair", "watch").body.value());
    CHECK(summary(stop.list(pair)) == Texts { "first=4" });
    CHECK(referenceOf(stop.evaluate("pair", "repl").body.value()) == pair);
}

TEST_CASE("dap.Variables: an expression that fails says why, where the client shows it", "[dap]")
{
    auto stop = Stop {};
    stop.source.locals = { make({ .name = "count" }) };
    for (auto const context: { "hover", "repl", "variables", "", "a new one" })
    {
        CAPTURE(context);
        auto const answer = stop.evaluate("nobody", context);
        REQUIRE(!answer.body.has_value());
        CHECK(answer.body.error().code == RequestErrorCode::ExpressionFailed);
        CHECK(server::describe(answer.body.error()).starts_with("column 1: no such name was found"));
    }
    CHECK(stop.result("nobody", "watch").starts_with("column 1: no such name was found"));
    CHECK(stop.result("count +", "watch") == "column 8: a value is missing here: behind `+`");
    CHECK(stop.result("count = 1").starts_with("error: column 7: assignments are not supported"));
    CHECK(refusalOf(stop.evaluate("count", "hover", 1))
          == "nothing is known of the variables here: the frame is of the host, or of code without debug "
             "information");
}

TEST_CASE("dap.Variables: the console has commands, and other places have none", "[dap]")
{
    auto stop = Stop {};
    stop.source.locals = { make({ .name = "list",
                                  .text = "size 1",
                                  .children = { make({ .name = "[0]", .text = "5" }) },
                                  .count = 1,
                                  .raw = make({ .name = "list",
                                                .text = "{...}",
                                                .children = { make({ .name = "begin", .text = "0x10" }) },
                                                .count = 1 }) }),
                           make({ .name = "count", .text = "3" }) };
    CHECK(stop.result(":raw list") == "{...}>");
    CHECK(summary(stop.list(referenceOf(stop.evaluate(":raw list", "repl").body.value())))
          == Texts { "begin=0x10" });
    CHECK(stop.result("list") == "size 1>");
    // One that no rule shows is itself.
    CHECK(stop.result(":raw count") == "3");
    CHECK(stop.result(":explain count") == "its source has no rules to show values by");
    CHECK(stop.result(":explain 1 + 1") == "it is a number that was computed, which no rule shows");
    CHECK(stop.result(":help").contains(":raw EXPRESSION: "));
    CHECK(stop.result(":what") == "error: there is no command `:what`; `:help` shows those there are");
    CHECK(stop.result(":help", "watch").starts_with("column 1: "));
}

TEST_CASE("dap.Variables: what an expression led to is evaluated again after a change", "[dap]")
{
    auto stop = Stop {};
    stop.source.numbers = Numbers { .parts = 1 };
    auto const list = referenceOf(stop.list(stop.scope(Locals)).front());
    CHECK(stop.list(list).size() == 4);
    auto const whole = referenceOf(stop.evaluate("list", "watch").body.value());
    auto const raw = referenceOf(stop.evaluate(":raw list", "repl").body.value());
    auto const part = referenceOf(stop.list(whole)[2]);
    for (auto const& [reference, shown]: std::vector<std::pair<int64_t, Texts>> {
             { whole, { "a=1>", "b=2>", "b (2)=5>", "[raw]=size 3>" } },
             { part, { "part=5" } },
             { raw, { "a=1>", "b=2>", "b (2)=5>" } },
         })
    {
        CAPTURE(reference);
        CHECK(stop.set(list, "b (2)", "5").body.has_value());
        CHECK(summary(stop.list(reference)) == shown);
    }
    // A result is a container like any other.
    CHECK(stop.set(whole, "a", "9").body.has_value());
    CHECK(stop.source.numbers->values.front() == "9");

    stop.variables.resumed();
    CHECK(stop.ask(whole).body.error().code == RequestErrorCode::StaleReference);
}

TEST_CASE("dap.Variables: a write may take away what the written variable was in", "[dap]")
{
    // The write is done all the same, and its answer says that it cannot be shown.
    auto stop = Stop {};
    stop.source.numbers = Numbers { .parts = 1 };
    auto const list = referenceOf(stop.list(stop.scope(Locals)).front());
    auto const number = referenceOf(stop.list(list).front());
    CHECK(stop.list(number).size() == 1);
    auto const result = referenceOf(stop.evaluate("list.a", "watch").body.value());
    CHECK(stop.list(result).size() == 1);
    auto const answer = stop.set(number, "part", "empty");
    REQUIRE(answer.body.has_value());
    CHECK((*answer.body)["value"].asString()
          == "changed, and cannot be shown now: the value is no longer there");
    CHECK(stop.source.numbers->values.empty());
    // An expression that led there leads nowhere now.
    CHECK(refusalOf(stop.ask(result)).contains("no such member was found"));
}

TEST_CASE("dap.Variables: a variable is given no expression where that is too long, or none is wanted",
          "[dap]")
{
    auto const namesWithin = [](std::size_t bytes) {
        auto stop = Stop { Limits { .evaluateNameBytes = bytes } };
        stop.source.locals = { make(
            { .name = "pair",
              .children = { make({ .name = "x", .place = ValuePlace { .at = 1 } }),
                            make({ .name = "first", .place = ValuePlace { .at = 2 } }) },
              .count = 2,
              .place = ValuePlace { .at = 0 } }) };
        auto const pair = stop.list(stop.scope(Locals)).front();
        auto names = Texts { std::string { pair["evaluateName"].asString().value_or("-") } };
        for (auto const& each: stop.list(referenceOf(pair)))
            names.emplace_back(each["evaluateName"].asString().value_or("-"));
        return names;
    };
    CHECK(namesWithin(64) == Texts { "pair", "pair.x", "pair.first" });
    CHECK(namesWithin(6) == Texts { "pair", "pair.x", "-" });
    CHECK(namesWithin(0) == Texts { "-", "-", "-" });
}

TEST_CASE("dap.Variables: no more results are kept than may be", "[dap]")
{
    auto stop = Stop { Limits { .resultsOfStop = 1 } };
    auto const inner = make({ .name = "x", .text = "0" });
    stop.source.locals = { make({ .name = "a", .text = "1", .children = { inner }, .count = 1 }),
                           make({ .name = "b", .text = "2", .children = { inner }, .count = 1 }) };
    CHECK(stop.result("a.x") == "0");
    CHECK(stop.result("a") == "1>");
    CHECK(stop.result("a") == "1>");
    CHECK(stop.result("b").starts_with("error: too many variables were opened at this stop"));
    // What cannot be opened takes no place.
    CHECK(stop.result("b.x") == "0");
    CHECK(stop.result("1 + 1") == "2");
}

TEST_CASE("dap.Variables: the machine is shown beside the program, and known by its names", "[dap]")
{
    auto stop = Stop {};
    stop.source.locals = { make({ .name = "count", .text = "3" }) };
    stop.machine.emplace();
    stop.machine->locals = { make({ .name = "local0", .text = "7" }),
                             make({ .name = "count", .text = "8" }) };
    auto const body = stop.variables.scopes(0).body.value();
    auto const& scopes = *body["scopes"].asArray();
    REQUIRE(scopes.size() == 8);
    CHECK(json::write(scopes[1])
          == R"({"name":"Locals","presentationHint":"locals","variablesReference":2,"expensive":false})");
    CHECK(json::write(scopes[5])
          == R"({"name":"WebAssembly: Locals","variablesReference":6,"expensive":true})");
    CHECK(summary(stop.list(6)) == Texts { "local0=7", "count=8" });
    CHECK(stop.result("local0") == "7");
    CHECK(stop.result("count") == "3");
    CHECK(stop.result("nobody") == "error: column 1: no such name was found");
}

TEST_CASE(
    "dap.Variables: the machine answers for a name that the program is sure not to have, or cannot have",
    "[dap]")
{
    auto stop = Stop {};
    stop.machine.emplace();
    stop.machine->locals = { make({ .name = "local0", .text = "7" }) };
    // Its source knows the frame, and has no such name.
    CHECK(stop.result("local0") == "7");
    // It cannot tell.
    stop.source.doubt = "it may be one that was not found";
    CHECK(stop.result("local0")
          == "error: column 1: no such name was found: it may be one that was not found");
    CHECK(stop.result("local0", "watch")
          == "column 1: no such name was found: it may be one that was not found");
    // It knows nothing of the frame: then nothing there has a name in the program.
    stop.source.knowledge = MadeSource::Knowledge::Nothing;
    CHECK(stop.result("local0") == "7");
    CHECK(stop.result("local1")
          == "error: column 1: no such name was found: it may be one that was not found");
}

namespace
{
/// The text of a member.
[[nodiscard]] std::string textOf(json::Value const& variable, std::string_view member)
{
    return std::string { variable[member].asString().value_or("?") };
}

/// The expressions a client is given for variables, `-` where there is none.
[[nodiscard]] Texts expressionsOf(json::Array const& variables)
{
    auto all = Texts {};
    for (auto const& each: variables)
        all.emplace_back(each["evaluateName"].asString().value_or("-"));
    return all;
}
} // namespace

TEST_CASE("dap.Variables: an expression is given for a variable where it leads to that one", "[dap]")
{
    auto const at = [](uint64_t address) {
        return ValuePlace { .at = address };
    };
    for (auto const language: { SourceLanguage::C, SourceLanguage::Rust })
    {
        CAPTURE(static_cast<int>(language));
        auto stop = Stop { Limits { .nameBytes = 6, .namedChildren = 3, .namedElements = 4 } };
        stop.source.language = language;
        auto elements = std::vector<Value> {};
        for (auto const index: std::views::iota(uint64_t { 0 }, uint64_t { 6 }))
            elements.push_back(make({ .name = std::format("[{}]", index), .place = at(100 + index) }));
        auto const pairs = std::vector<Value> { make({ .name = "[7]", .place = at(200) }),
                                                make({ .name = "[7]", .place = at(201) }),
                                                make({ .name = R"(["k"])", .place = at(202) }),
                                                make({ .name = "[9]", .place = at(203) }) };
        auto const members = std::vector<Value> { make({ .name = "a", .place = at(300) }),
                                                  make({ .name = "a", .place = at(301) }),
                                                  make({ .name = "a longer one", .place = at(302) }) };
        stop.source.locals = {
            make({ .name = "i", .place = at(1) }),
            make({ .name = "i", .place = at(2) }),
            make({ .name = "v", .children = elements, .count = 6, .place = at(3) }),
            make({ .name = "m", .children = pairs, .count = 4, .place = at(4) }),
            make({ .name = "s", .children = members, .count = 3, .place = at(5) }),
            make({ .name = "nowhere" }),
            make({ .name = "sevenly", .place = at(6) }),
        };
        // The second `i` is shadowed, one is kept nowhere, and a name is cut.
        auto const locals = stop.list(stop.scope(Locals));
        CHECK(expressionsOf(locals) == Texts { "i", "-", "v", "m", "s", "-", "-" });
        // Elements are named as far as four, others as far as three.
        CHECK(expressionsOf(stop.list(referenceOf(locals[2])))
              == Texts { "v[0]", "v[1]", "v[2]", "v[3]", "-", "-" });
        CHECK(expressionsOf(stop.list(referenceOf(locals[3]))) == Texts { "m[7]", "-", R"(m["k"])", "-" });
        CHECK(expressionsOf(stop.list(referenceOf(locals[4]))) == Texts { "s.a", "-", "-" });
        // What an expression led to goes on from there.
        CHECK(expressionsOf(stop.list(referenceOf(stop.evaluate("s", "watch").body.value())))
              == Texts { "s.a", "-", "-" });

        // Another variable has the name now: what is in the first one has no expression any more.
        stop.source.locals[0] = make({ .name = "v", .place = at(9) });
        CHECK(stop.variables.changed().empty());
        CHECK(expressionsOf(stop.list(referenceOf(locals[2]))) == Texts { "-", "-", "-", "-", "-", "-" });
    }
}

TEST_CASE("dap.Variables: what a formatter hides has no expression, and what it shows has", "[dap]")
{
    auto const at = [](uint64_t address) {
        return ValuePlace { .at = address };
    };
    auto stop = Stop {};
    stop.source.locals = { make({ .name = "list",
                                  .children = { make({ .name = "[0]", .place = at(2) }) },
                                  .count = 1,
                                  .raw = make({ .name = "list",
                                                .children = { make({ .name = "head", .place = at(3) }) },
                                                .count = 1,
                                                .place = at(1) }),
                                  .place = at(1) }) };
    auto const list = stop.list(referenceOf(stop.list(stop.scope(Locals)).front()));
    CHECK(summary(list).size() == 2);
    CHECK(expressionsOf(list) == Texts { "list[0]", "-" });
    CHECK(expressionsOf(stop.list(referenceOf(list.back()))) == Texts { "-" });
}

TEST_CASE("dap.Variables: a type may be longer than a name", "[dap]")
{
    auto stop =
        Stop { Limits { .nameBytes = 2, .typeBytes = 4 }, clientWith({ ClientFeature::VariableType }) };
    stop.source.locals = { make({ .name = "abc", .type = "a long type" }) };
    auto const all = stop.list(stop.scope(Locals));
    CHECK(textOf(all.front(), "name") == "ab...");
    CHECK(textOf(all.front(), "type") == "a lo...");
}

TEST_CASE("dap.Variables: a request that the client cancels ends between two pages, or two variables",
          "[dap]")
{
    auto stop = Stop {};
    // It gives one child at once.
    auto many = std::vector<Value> {};
    for (auto const index: std::views::iota(0, 10))
        many.push_back(make({ .name = std::format("[{}]", index) }));
    stop.source.locals = { make({ .name = "many", .children = many, .count = 10, .most = 1 }) };
    auto const reference = referenceOf(stop.list(stop.scope(Locals)).front());
    for (auto const patience: { 0, 5, 15 })
    {
        CAPTURE(patience);
        stop.patience = patience;
        stop.questions = 0;
        auto const answer = stop.variables.variables(
            Request { .seq = 7,
                      .command = "variables",
                      .arguments = json::Object { { "variablesReference", reference } } });
        REQUIRE(!answer.body.has_value());
        CHECK(answer.body.error().code == RequestErrorCode::Cancelled);
        CHECK(stop.questions == patience + 1);
    }
    CHECK(stop.list(reference).size() == 10);
}

TEST_CASE("dap.Variables: once a request is cancelled, no further variable is read for it", "[dap]")
{
    // Without names to search for, the request is asked about before the page, and before and behind each
    // variable: every row is one of these moments, whatever the build or the machine.
    struct Row
    {
        int patience;
        int textsRead;
    };
    static constexpr auto Rows = std::to_array<Row>({
        { .patience = 0, .textsRead = 0 }, // before the page
        { .patience = 1, .textsRead = 0 }, // while the page was read
        { .patience = 2, .textsRead = 1 }, // while the first was read
        { .patience = 3, .textsRead = 1 }, // between the first and the second
        { .patience = 4, .textsRead = 2 },
        { .patience = 5, .textsRead = 2 },
        { .patience = 6, .textsRead = 3 },
    });
    auto stop = Stop { Limits { .evaluateNameBytes = 0 } };
    auto textsRead = 0;
    for (auto const* const name: { "a", "b", "c" })
        stop.source.locals.push_back(make({ .name = name, .onText = [&] { ++textsRead; } }));
    auto const request =
        Request { .seq = 7,
                  .command = "variables",
                  .arguments = json::Object { { "variablesReference", stop.scope(Locals) } } };
    auto const answerWith = [&](int patience) {
        stop.patience = patience;
        stop.questions = 0;
        textsRead = 0;
        return stop.variables.variables(request);
    };
    for (auto const& row: Rows)
    {
        CAPTURE(row.patience);
        CHECK(refusalOf(answerWith(row.patience))
              == server::describe(RequestError { .code = RequestErrorCode::Cancelled }));
        CHECK(stop.questions == row.patience + 1);
        CHECK(textsRead == row.textsRead);
    }
    // One question more, and there was none left to be cancelled at.
    auto const whole = answerWith(Rows.back().patience + 1);
    REQUIRE(whole.body.has_value());
    CHECK((*whole.body)["variables"].asArray()->size() == 3);
    CHECK(stop.questions == Rows.back().patience + 1);
}

TEST_CASE("dap.Variables: a client that leaves does not wait for a page of names to look up", "[dap]")
{
    // Outside of the functions each variable is looked up, to tell the client its name in an expression.
    // Where the debug information is hostile, each takes as long as it may.
    auto const leavings = std::to_array<std::function<void(server::EventQueue&)>>({
        [](server::EventQueue& events) {
            CHECK(events.put(Request { .seq = 8, .command = "disconnect" }) == server::Taken::Yes);
        },
        [](server::EventQueue& events) {
            CHECK(events.put(Request { .seq = 8, .command = "terminate" }) == server::Taken::Yes);
        },
        [](server::EventQueue& events) { events.streamEnded(StreamError::Closed); },
    });
    for (auto const& leave: leavings)
    {
        auto stop = Stop {};
        stop.patience = 1000;
        for (auto const index: std::views::iota(0, 100))
            stop.source.statics.push_back(
                make({ .name = std::format("s{}", index), .place = ValuePlace { .at = 4 } }));
        auto const request =
            Request { .seq = 7,
                      .command = "variables",
                      .arguments = json::Object { { "variablesReference", stop.scope(Statics) } } };
        CHECK(stop.variables.variables(request).body.has_value());
        auto const ofAll = stop.source.lookups;
        CHECK(ofAll >= 100);

        auto events = server::EventQueue { Limits {} };
        CHECK(events.put(request) == server::Taken::Yes);
        CHECK(events.next({}).has_value());
        stop.events = &events;
        stop.betweenQuestions = Limits {}.answeringAfterEnd / 2;
        stop.source.lookups = 0;
        stop.source.onLookup = [&] {
            if (stop.source.lookups == 10)
                leave(events);
        };
        auto const answer = stop.variables.variables(request);
        REQUIRE(!answer.body.has_value());
        CHECK(answer.body.error().code == RequestErrorCode::Cancelled);
        // The one in progress is finished, and those begun that the time suffices for.
        CHECK(stop.source.lookups <= 10 + (4 * ofAll / 100));
    }
}

TEST_CASE("dap.Variables: an expression is given up when its request is cancelled or the client leaves",
          "[dap]")
{
    auto text = std::string { "a" };
    for ([[maybe_unused]] auto const time: std::views::iota(0, 8))
        text = std::format("({0}+{0})", text);
    auto const request =
        Request { .seq = 7,
                  .command = "evaluate",
                  .arguments = json::Object { { "expression", text }, { "context", "watch" } } };
    auto stop = Stop {};
    stop.source.locals = { make({ .name = "a", .number = int32_t { 1 } }) };
    stop.patience = 1'000'000;
    REQUIRE(stop.variables.evaluate(0, request).body.has_value());
    auto const ofAll = stop.source.lookups;
    CHECK(ofAll == 256);

    stop.source.lookups = 0;
    stop.questions = 0;
    stop.patience = 50;
    auto const cancelled = stop.variables.evaluate(0, request);
    REQUIRE(!cancelled.body.has_value());
    CHECK(cancelled.body.error().code == RequestErrorCode::Cancelled);
    CHECK(stop.source.lookups <= 50);

    auto events = server::EventQueue { Limits {} };
    CHECK(events.put(request) == server::Taken::Yes);
    CHECK(events.next({}).has_value());
    stop.events = &events;
    stop.betweenQuestions = Limits {}.answeringAfterEnd / 2;
    stop.source.lookups = 0;
    stop.source.onLookup = [&] {
        if (stop.source.lookups == 10)
            events.streamEnded(StreamError::Closed);
    };
    auto const left = stop.variables.evaluate(0, request);
    REQUIRE(!left.body.has_value());
    CHECK(left.body.error().code == RequestErrorCode::Cancelled);
    CHECK(stop.source.lookups < 20);
}

TEST_CASE("dap.Variables: the search for a variable's name in an expression is given up midway", "[dap]")
{
    // The last one is looked for among all, page by page.
    auto stop = Stop {};
    for (auto const index: std::views::iota(0, 1000))
        stop.source.statics.push_back(
            make({ .name = std::format("s{}", index), .place = ValuePlace { .at = 4 } }));
    auto const request =
        Request { .seq = 7,
                  .command = "variables",
                  .arguments = json::Object {
                      { "variablesReference", stop.scope(Statics) }, { "start", 999 }, { "count", 1 } } };
    auto const answerWith = [&](int patience) {
        stop.patience = patience;
        stop.questions = 0;
        return stop.variables.variables(request);
    };
    auto const nameOf = [](Answer const& answer) {
        REQUIRE(answer.body.has_value());
        return std::string { (*(*answer.body)["variables"].asArray())[0]["evaluateName"].asString().value_or(
            "-") };
    };
    CHECK(nameOf(answerWith(1000)) == "s999");
    CHECK(stop.questions > 10);
    auto const cancelled = answerWith(6);
    // The search asks a last time, and then the request does.
    CHECK(stop.questions <= 8);
    REQUIRE(!cancelled.body.has_value());
    CHECK(cancelled.body.error().code == RequestErrorCode::Cancelled);
    // It is found when it is asked for again.
    CHECK(nameOf(answerWith(1000)) == "s999");
}

TEST_CASE("dap.Variables: a list that is cancelled takes no expression from a reference the client holds",
          "[dap]")
{
    auto stop = Stop {};
    stop.source.locals = { make({ .name = "pair",
                                  .children = { make({ .name = "x", .place = ValuePlace { .at = 1 } }),
                                                make({ .name = "y", .place = ValuePlace { .at = 2 } }) },
                                  .count = 2,
                                  .place = ValuePlace { .at = 0 } }) };
    auto const locals = stop.scope(Locals);
    auto const held = referenceOf(stop.list(locals).front());
    CHECK(expressionsOf(stop.list(held)) == Texts { "pair.x", "pair.y" });

    // The page and the variable are begun, the search for its name is given up, and then the request.
    stop.patience = 2;
    stop.questions = 0;
    auto const answer = stop.variables.variables(Request {
        .seq = 7, .command = "variables", .arguments = json::Object { { "variablesReference", locals } } });
    CHECK(stop.questions == 4);
    CHECK(refusalOf(answer) == server::describe(RequestError { .code = RequestErrorCode::Cancelled }));
    CHECK(expressionsOf(stop.list(held)) == Texts { "pair.x", "pair.y" });
}

TEST_CASE("dap.Variables: a client that hangs up behind its requests has the short answers", "[dap]")
{
    auto stop = Stop {};
    stop.source.locals = { make({ .name = "a" }), make({ .name = "b" }), make({ .name = "c" }) };
    auto const request =
        Request { .seq = 7,
                  .command = "variables",
                  .arguments = json::Object { { "variablesReference", stop.scope(Locals) } } };
    auto events = server::EventQueue { Limits {} };
    CHECK(events.put(request) == server::Taken::Yes);
    CHECK(events.put(Request { .seq = 8, .command = "disconnect" }) == server::Taken::Yes);
    events.streamEnded(StreamError::Closed);
    CHECK(events.next({}).has_value());
    stop.events = &events;
    stop.betweenQuestions = std::chrono::milliseconds { 1 };
    auto const answer = stop.variables.variables(request);
    REQUIRE(answer.body.has_value());
    CHECK((*answer.body)["variables"].asArray()->size() == 3);
}

TEST_CASE("dap.Variables: never another element is changed than the one the client was shown", "[dap]")
{
    auto stop = Stop {};
    stop.source.numbers = Numbers { .names = { "[0]", "[1]", "[2]" }, .values = { "10", "11", "12" } };
    auto const list = referenceOf(stop.list(stop.scope(Locals)).front());
    CHECK(summary(stop.list(list)) == Texts { "[0]=10", "[1]=11", "[2]=12", "[raw]=size 3>" });

    // The list loses its first by a write elsewhere, and is not opened again.
    auto const elsewhere = referenceOf(stop.list(list).back());
    CHECK(stop.list(elsewhere).size() == 3);
    CHECK(stop.set(elsewhere, "[2]", "shift").body.has_value());
    CHECK(refusalOf(stop.set(list, "[1]", "99")) == "`[1]` is another element now; open the list again");
    CHECK(stop.source.numbers->values == Texts { "11", "12" });

    CHECK(summary(stop.list(list)) == Texts { "[0]=11", "[1]=12", "[raw]=size 2>" });
    CHECK(stop.set(list, "[1]", "99").body.has_value());
    CHECK(stop.source.numbers->values == Texts { "11", "99" });
}

TEST_CASE("dap.Variables: a change that was made is no failure, though it cannot be shown", "[dap]")
{
    auto stop = Stop { Limits {}, clientWith({ ClientFeature::InvalidatedEvent }) };
    stop.source.numbers = Numbers {};
    auto const list = referenceOf(stop.list(stop.scope(Locals)).front());
    CHECK(stop.list(list).size() == 4);
    // It takes the variable itself out of its list.
    auto const answer = stop.set(list, "b (2)", "shrink");
    CHECK(stop.source.numbers->writes == 1);
    REQUIRE(answer.body.has_value());
    CHECK(
        json::write(*answer.body)
        == R"({"value":"changed, and cannot be shown now: `b` is no longer there","variablesReference":0})");
    CHECK(answer.events.size() == 1);
}
