// SPDX-License-Identifier: Apache-2.0
// `isoline serve` of a component whose guest goes past one of serve's limits (ServeLimitRows): its request is
// answered 500, and the serve goes on.
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/cli/VerbArguments.hpp>
#include <isoline/cli/Verbs.hpp>
#include <isoline/cli/testing/ServedVerb.hpp>
#include <isoline/execution/CompiledExecutor.hpp>
#include <isoline/wasi/http/testing/HttpServiceGuest.hpp>

using isoline::cli::ExitCode;
using isoline::cli::testing::ServedService;
using isoline::cli::testing::ServedVerb;

namespace
{

/// A guest that takes without end what one of serve's limits bounds.
struct Greed
{
    std::string_view limit;   ///< The limit.
    std::string_view fields;  ///< What its core module has beside HttpServiceGuest's.
    std::string_view forever; ///< The instructions that take one more, for ever.
};

constexpr auto Greeds = std::to_array<Greed>({
    { .limit = "maxGcHeapBytes",
      .fields = R"(
    (type $bytes (array (mut i8)))
    (type $box (struct (field (ref null $box)) (field (ref $bytes))))
    (global $kept (mut (ref null $box)) (ref.null $box)))",
      .forever = R"(
      (global.set $kept (struct.new $box (global.get $kept) (array.new_default $bytes (i32.const 65536)))))" },
    { .limit = "maxExceptionValues",
      .fields = R"(
    (tag $thrown (param i64))
    (table $kept 100000 exnref)
    (global $count (mut i32) (i32.const 0)))",
      .forever = R"(
      (table.set $kept (global.get $count)
        (block $caught (result exnref)
          (try_table (catch_all_ref $caught) (throw $thrown (i64.const 1)))
          (unreachable)))
      (global.set $count (i32.add (global.get $count) (i32.const 1))))" },
    { .limit = "maxHandles", .fields = "", .forever = "(drop (call $set-new))" },
});

/// HttpServiceGuest, whose `/b` takes what @p greed says instead of trapping at once.
[[nodiscard]] std::string greedyService(Greed const& greed)
{
    constexpr auto Handle = std::string_view { R"((func (export "handle") (param $request i32))" };
    constexpr auto Trap = std::string_view { "(i32.const 98)) (then unreachable))" };
    auto text = std::string { isoline::wasi::http::testing::HttpServiceGuest };
    auto const trap = text.find(Trap);
    REQUIRE(trap != std::string::npos);
    text.replace(
        trap,
        Trap.size(),
        std::string { "(i32.const 98)) (then (loop $more " }.append(greed.forever).append(" (br $more))))"));
    auto const handle = text.find(Handle);
    REQUIRE(handle != std::string::npos);
    return text.insert(handle, std::string { greed.fields }.append("\n    "));
}

} // namespace

TEST_CASE("ServeLimits.aGuestPastALimitIsAnswered500")
{
    auto engines = std::vector<std::string_view> { "interpreter" };
    if (isoline::execution::hostRunsCompiledCode())
        engines.emplace_back("compiled");
    for (auto const engine: engines)
        for (auto const& greed: Greeds)
        {
            CAPTURE(engine, greed.limit);
            auto serve = ServedVerb { ServedService { .text = greedyService(greed), .engine = engine }, {} };
            CHECK(serve.ask("/b").status == "500");
            // The limit is the request's alone: the next has a store of its own.
            CHECK(serve.ask("/").status == "200");
            CHECK(serve.stop() == ExitCode::Success);
        }
}
