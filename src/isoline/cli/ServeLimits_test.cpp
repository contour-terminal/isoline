// SPDX-License-Identifier: Apache-2.0
// `isoline serve` of a component whose guest goes past one of serve's limits (ServeLimitRows): its request is
// answered 500, and the serve goes on; and of one whose own instances take memory, which every request
// counts.
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <charconv>
#include <cstdint>
#include <format>
#include <initializer_list>
#include <memory>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/cli/VerbArguments.hpp>
#include <isoline/cli/Verbs.hpp>
#include <isoline/cli/testing/FakeTerminationRequests.hpp>
#include <isoline/cli/testing/ServedVerb.hpp>
#include <isoline/cli/testing/ToolWorld.hpp>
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

namespace
{

/// HttpServiceGuest with a core module of its own of @p items passive element items, which it instantiates
/// @p times times: small as a file, as an item is a byte, and 16 bytes an item in each instance.
[[nodiscard]] std::string serviceOfManyInstances(uint32_t items, uint32_t times)
{
    constexpr auto Before = std::string_view { "  (core module $libc" };
    auto text = std::string { isoline::wasi::http::testing::HttpServiceGuest };
    auto const at = text.find(Before);
    REQUIRE(at != std::string::npos);
    auto many = std::string { "  (core module $many (func) (elem func" };
    for ([[maybe_unused]] auto const item: std::views::iota(uint32_t { 0 }, items))
        many += " 0";
    many += "))\n";
    for ([[maybe_unused]] auto const instance: std::views::iota(uint32_t { 0 }, times))
        many += "  (core instance (instantiate $many))\n";
    return text.insert(at, many);
}

/// How a serve that is asked to stop before it begins ended, and what it said.
struct BriefServe
{
    ExitCode exit;
    std::string diagnostics;

    /// The bytes it counts for each request, by its second line; 0: it did not get so far.
    [[nodiscard]] uint64_t perRequest() const
    {
        constexpr auto Prefix = std::string_view { "each request's store may take " };
        auto bytes = uint64_t { 0 };
        if (auto const at = diagnostics.find(Prefix); at != std::string::npos)
            std::from_chars(
                diagnostics.data() + at + Prefix.size(), diagnostics.data() + diagnostics.size(), bytes);
        return bytes;
    }
};

/// Serves @p text until the request to stop, which waits for it: it ends whether or not it listens.
[[nodiscard]] BriefServe serveBriefly(std::string const& text,
                                      std::string_view engine,
                                      std::string_view budget = "4GiB")
{
    using isoline::cli::VerbOption;
    auto world = isoline::cli::testing::ToolWorld {};
    world.files.add("service.wat", text);
    world.environment.terminationRequests = [](core::net::EventLoop& loop) {
        auto made = std::make_unique<isoline::cli::testing::FakeTerminationRequests>(loop);
        made->ask(core::net::TerminationRequest::Terminate);
        return made;
    };
    auto arguments = isoline::cli::VerbArguments { .input = "service.wat", .options = {}, .trailing = {} };
    for (auto const& [option, value]: { std::pair { VerbOption::Listen, std::string_view { "127.0.0.1:0" } },
                                        std::pair { VerbOption::Engine, engine },
                                        std::pair { VerbOption::MemoryBudget, budget } })
        arguments.options[static_cast<std::size_t>(option)] = value;
    auto const exit = world.runtime.run(isoline::cli::serveVerb(world.context(), std::move(arguments)));
    return BriefServe { .exit = exit, .diagnostics = world.diagnostics.str() };
}

} // namespace

TEST_CASE("ServeLimits.aRequestCountsWhatItsComponentsInstancesTake")
{
    // 20 instances of 100'000 items each: 30.5 MiB of references that the file does not show.
    constexpr auto Items = uint32_t { 100'000 };
    constexpr auto Times = uint32_t { 20 };
    auto const many = serviceOfManyInstances(Items, Times);
    auto engines = std::vector<std::string_view> { "interpreter", "reference" };
    if (isoline::execution::hostRunsCompiledCode())
        engines.emplace_back("compiled");
    for (auto const engine: engines)
    {
        CAPTURE(engine);
        auto const plain =
            serveBriefly(std::string { isoline::wasi::http::testing::HttpServiceGuest }, engine);
        CHECK(plain.exit == ExitCode::Success);
        auto const counted = serveBriefly(many, engine);
        INFO(plain.diagnostics << counted.diagnostics);
        CHECK(counted.exit == ExitCode::Success);
        REQUIRE(plain.perRequest() != 0);
        constexpr auto References = uint64_t { Items } * Times * 16;
        CHECK(counted.perRequest() >= plain.perRequest() + References);
        CHECK(counted.perRequest() < plain.perRequest() + References + (uint64_t { 64 } << 10));

        // A budget of exactly that holds one; one byte less, none, and the serve does not listen.
        auto const exact = serveBriefly(many, engine, std::format("{}B", counted.perRequest()));
        CHECK(exact.exit == ExitCode::Success);
        CHECK(exact.diagnostics.contains(std::format("{} bytes; 1 at once", counted.perRequest())));
        auto const below = serveBriefly(many, engine, std::format("{}B", counted.perRequest() - 1));
        CHECK(below.exit == ExitCode::ToolFailure);
        CHECK(below.diagnostics
              == std::format("service.wat: error: --memory-budget {}: below one request's worst case, {} "
                             "bytes\n",
                             counted.perRequest() - 1,
                             counted.perRequest()));
    }
}

TEST_CASE("ServeLimits.aBudgetBelowWhatTheModulesUseIsRefused")
{
    // A budget that holds a request of the plain service, but not the GC heap the same service may use with a
    // struct type: refused as soon as its modules are known, with what it would take without its instances.
    auto const plainText = std::string { isoline::wasi::http::testing::HttpServiceGuest };
    constexpr auto Before = std::string_view { "  (core module $libc" };
    auto collecting = plainText;
    auto const at = collecting.find(Before);
    REQUIRE(at != std::string::npos);
    collecting.insert(at, "  (core module $objects (type (struct (field i32))))\n");
    auto const plain = serveBriefly(plainText, "interpreter");
    REQUIRE(plain.perRequest() != 0);
    auto const budget = std::format("{}B", plain.perRequest());
    CHECK(serveBriefly(plainText, "interpreter", budget).exit == ExitCode::Success);
    auto const refused = serveBriefly(collecting, "interpreter", budget);
    INFO(refused.diagnostics);
    CHECK(refused.exit == ExitCode::ToolFailure);
    CHECK(refused.diagnostics.starts_with(std::format(
        "service.wat: error: --memory-budget {}: below one request's worst case, ", plain.perRequest())));
    CHECK_FALSE(refused.diagnostics.contains("serving"));
    // Told before any store is made: what its instances take is not in it.
    auto const whole = serveBriefly(collecting, "interpreter");
    REQUIRE(whole.perRequest() > plain.perRequest());
    CHECK_FALSE(refused.diagnostics.contains(std::format("{} bytes", whole.perRequest())));
}

TEST_CASE("ServeLimits.instancesPastTheLimitAreRefusedBeforeListening")
{
    // 20 instances of 250'000 items each: 76 MiB, past the 64 MiB a request's instances may take.
    auto const refused = serveBriefly(serviceOfManyInstances(250'000, 20), "interpreter");
    CHECK(refused.exit == ExitCode::InputRefused);
    CHECK(refused.diagnostics
          == "service.wat: error: the component cannot be instantiated: instance bytes limit exceeded\n");
}
