// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>

#include <isoline/dap/Limits.hpp>
#include <isoline/dap/Protocol.hpp>
#include <isoline/dap/detail/Requests.hpp>
#include <isoline/json/Reader.hpp>
#include <isoline/json/Value.hpp>
#include <isoline/json/Writer.hpp>

using namespace isoline::dap;
using namespace isoline::dap::detail;
namespace json = isoline::json;

namespace
{

/// Limits a test reaches with little text.
constexpr auto SmallLimits = Limits { .jsonDepth = 3, .jsonValues = 8 };

/// A message that is no request, and what is known of it.
struct BadCase
{
    std::string_view text;
    std::optional<int64_t> seq;
    std::string_view command;
    std::string_view why;
};

constexpr auto BadCases = std::to_array<BadCase>({
    { "", std::nullopt, "", "line 1, column 1: the text ends too early" },
    { "[1]", std::nullopt, "", "it is no object" },
    { "{}", std::nullopt, "", "its `seq` is no integer" },
    { R"({"seq":"7"})", std::nullopt, "", "its `seq` is no integer" },
    { R"({"seq":7,"command":"x"})", 7, "x", "its `type` is not `request`" },
    { R"({"seq":7,"type":"response","command":"x"})", std::nullopt, "", "it is of the type `response`" },
    { R"({"seq":7,"type":"event","event":"x"})", std::nullopt, "", "it is of the type `event`" },
    { R"({"seq":7,"type":"request"})", 7, "", "its `command` is no string" },
    // What is broken, or beyond the limits, is answered by its number where that stands in it.
    { R"({"seq":7,"command":"x",})", 7, "x", "line 1, column 24: unexpected character" },
    { R"({"command" : "x" , "seq" : 7 , "arguments":{"a":[[1]]}})",
      7,
      "x",
      "line 1, column 50: nested too deeply" },
    { R"({"a":{"seq":3},"b":"\"seq\":4","seq":7,"c":[1,2,3,4,5,6]})",
      7,
      "",
      "line 1, column 49: too many values" },
    { R"({"a":["seq",":",{"seq":3}],"b":"seq"]})",
      std::nullopt,
      "",
      "line 1, column 37: unexpected character" },
    { R"(}]{"seq":7)", 7, "", "line 1, column 1: unexpected character" },
    { R"({"seq":)", std::nullopt, "", "line 1, column 8: the text ends too early" },
    { R"({"seq":"7)", std::nullopt, "", "line 1, column 10: the text ends too early" },
    { R"({"seq\)", std::nullopt, "", "line 1, column 7: the text ends too early" },
    { R"({"seq"  )", std::nullopt, "", "line 1, column 9: the text ends too early" },
    { R"({"seq":{"x":)", std::nullopt, "", "line 1, column 13: the text ends too early" },
});

} // namespace

TEST_CASE("dap.Requests: a request is read with its arguments", "[dap]")
{
    auto const request =
        readRequest(R"({"seq":3,"type":"request","command":"next","arguments":{"threadId":1}})", Limits {});
    REQUIRE(request.has_value());
    CHECK(request->seq == 3);
    CHECK(request->command == "next");
    CHECK(request->arguments["threadId"].asInteger() == 1);

    auto const bare = readRequest(R"({"seq":4,"type":"request","command":"threads"})", Limits {});
    REQUIRE(bare.has_value());
    CHECK(bare->arguments.isNull());
}

TEST_CASE("dap.Requests: a message that is no request says why, and its number where it has one", "[dap]")
{
    for (auto const& row: BadCases)
    {
        INFO(row.text);
        auto const request = readRequest(row.text, SmallLimits);
        REQUIRE(!request.has_value());
        CHECK(request.error().seq == row.seq);
        CHECK(request.error().command == row.command);
        CHECK(request.error().why == row.why);
    }
}

TEST_CASE("dap.Requests: a message is held to the depth and the number of values by default", "[dap]")
{
    auto const nested = [](std::size_t depth) {
        return std::format(R"({{"seq":1,"type":"request","command":"x","arguments":{{"a":{}{}}}}})",
                           std::string(depth, '['),
                           std::string(depth, ']'));
    };
    CHECK(readRequest(nested(62), Limits {}).has_value());
    CHECK(readRequest(nested(63), Limits {}).error().seq == 1);

    auto const many = [](std::size_t count) {
        auto text = std::string { R"({"seq":1,"type":"request","command":"x","arguments":{"a":[0)" };
        for ([[maybe_unused]] auto const _: std::views::iota(std::size_t { 1 }, count))
            text += ",0";
        return text + "]}}";
    };
    // The message, its four members and the array are values too.
    CHECK(readRequest(many(99'994), Limits {}).has_value());
    CHECK(readRequest(many(99'995), Limits {}).error().seq == 1);
}

TEST_CASE("dap.Requests: a request's row names its phases, and a command without a row has none", "[dap]")
{
    auto const phases = PhaseSet { Phase::Loading, Phase::Ended };
    CHECK(phases.contains(Phase::Ended));
    CHECK(phases.contains(Phase::Loading));
    CHECK(!phases.contains(Phase::Running));
    CHECK(findCommand("next") == &rowOf(Command::Next));
    CHECK(findCommand("attach") == nullptr);
}

TEST_CASE("dap.Requests: a response names its request, and an error its reason", "[dap]")
{
    auto const request = Request { .seq = 5, .command = "threads" };
    CHECK(json::write(success(request, {}))
          == R"({"type":"response","request_seq":5,"command":"threads","success":true})");
    CHECK(
        json::write(success(request, json::Object { { "threads", json::Array {} } }))
        == R"({"type":"response","request_seq":5,"command":"threads","success":true,"body":{"threads":[]}})");
    // A person reads `message` in most editors: a sentence, but for the protocol's own words.
    CHECK(json::write(failure(6, "foo", { .code = RequestErrorCode::Unsupported, .detail = "foo" }))
          == R"({"type":"response","request_seq":6,"command":"foo","success":false,)"
             R"("message":"the request `foo` is not supported","body":{"error":{"id":2,)"
             R"("format":"the request `foo` is not supported","showUser":false}}})");
    CHECK(json::write(failure(6, "foo", { .code = RequestErrorCode::Cancelled }))
          == R"({"type":"response","request_seq":6,"command":"foo","success":false,"message":"cancelled",)"
             R"("body":{"error":{"id":11,"format":"the request was cancelled","showUser":false}}})");
    CHECK(json::write(failure(6, "foo", { .code = RequestErrorCode::NotStopped }))
              .contains(R"("message":"notStopped")"));
    CHECK(json::write(event("terminated")) == R"({"type":"event","event":"terminated"})");
    CHECK(json::write(outputEvent(OutputCategory::Stderr, "a\n"))
          == R"({"type":"event","event":"output","body":{"category":"stderr","output":"a\n"}})");
}

TEST_CASE("dap.Requests: the capabilities are these", "[dap]")
{
    // Written out by hand from the design, section 4, which lists every one of the specification.
    constexpr auto Expected = std::string_view { R"({
        "supportsConfigurationDoneRequest": true, "supportsFunctionBreakpoints": true,
        "supportsInstructionBreakpoints": true, "supportsConditionalBreakpoints": true,
        "supportsHitConditionalBreakpoints": true, "supportsLogPoints": true,
        "supportsBreakpointLocationsRequest": true, "supportsEvaluateForHovers": true,
        "supportsSetVariable": true, "supportsDelayedStackTraceLoading": true,
        "supportsSteppingGranularity": true, "supportsDisassembleRequest": true,
        "supportsReadMemoryRequest": true, "supportsWriteMemoryRequest": true,
        "supportsExceptionInfoRequest": true, "supportsTerminateRequest": true, "supportsCancelRequest": true,
        "supportsLoadedSourcesRequest": true, "supportsModulesRequest": true,
        "supportsStepBack": false, "supportsRestartFrame": false, "supportsGotoTargetsRequest": false,
        "supportsDataBreakpoints": false, "supportsDataBreakpointBytes": false, "supportsRestartRequest": false,
        "supportsStepInTargetsRequest": false, "supportsCompletionsRequest": false,
        "supportsSetExpression": false, "supportsClipboardContext": false,
        "supportsValueFormattingOptions": false, "supportsExceptionOptions": false,
        "supportsExceptionFilterOptions": false, "supportsTerminateThreadsRequest": false,
        "supportsSingleThreadExecutionRequests": false, "supportTerminateDebuggee": false,
        "supportSuspendDebuggee": false, "supportsANSIStyling": false
    })" };
    auto const expected = json::read(Expected);
    REQUIRE(expected.has_value());
    auto const actual = json::Value { capabilities() };
    for (auto const& member: *expected->asObject())
    {
        INFO(member.name);
        CHECK(actual[member.name] == member.value);
    }
    // And the filters, which are no truth value.
    CHECK(actual.asObject()->size() == expected->asObject()->size() + 1);
    auto const* const filters = actual["exceptionBreakpointFilters"].asArray();
    REQUIRE(filters != nullptr);
    REQUIRE(filters->size() == 2);
    CHECK(filters->front()["filter"].asString() == "trap");
    CHECK(filters->front()["label"].asString() == "Traps");
    CHECK(filters->front()["default"].isTrue());
    CHECK(filters->back()["filter"].asString() == "throw");
    CHECK(filters->back()["label"].asString() == "Thrown exceptions");
    CHECK(filters->back()["default"].asBoolean() == json::Truth::False);
}
