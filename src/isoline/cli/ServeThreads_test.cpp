// SPDX-License-Identifier: Apache-2.0
// `isoline serve` with a component that starts threads of its own: the verb whole, in-process, over a
// loopback port on a loop the test's client shares, with termination requests the test makes. Lower bounds on
// a time are what the serve promises; upper bounds are deadlines, not measurements.
#include <core/Random.hpp>
#include <core/platform/Clock.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <initializer_list>
#include <memory>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/cli/ToolEnvironment.hpp>
#include <isoline/cli/VerbArguments.hpp>
#include <isoline/cli/testing/ServedVerb.hpp>
#include <isoline/cli/testing/ThreadedComponents.hpp>
#include <isoline/execution/CompiledExecutor.hpp>

using Catch::Matchers::ContainsSubstring;
using isoline::cli::ExitCode;
using isoline::cli::VerbOption;
using isoline::cli::testing::Answer;
using isoline::cli::testing::answerOf;
using isoline::cli::testing::BodyEnd;
using isoline::cli::testing::ok;
using isoline::cli::testing::Option;
using isoline::cli::testing::ServedService;
using isoline::cli::testing::ServedVerb;
using isoline::cli::testing::ServiceSignal;
using namespace std::chrono_literals;

namespace
{

/// A duration of an option that no case reaches.
constexpr auto Never = std::string_view { "10m" };

/// The engines a case runs on: the interpreter, and compiled code where the host runs it.
[[nodiscard]] std::vector<std::string_view> engines()
{
    auto names = std::vector<std::string_view> { "interpreter" };
    if (isoline::execution::hostRunsCompiledCode())
        names.emplace_back("compiled");
    return names;
}

/// The call log's name of what a thread of `/f` does last.
constexpr auto WorkDone = std::string_view { "get-random-u64" };

/// The insecure randomness a test gives its service: the signal, whenever it is asked.
class SignalRandom final: public core::IRandom
{
  public:
    void fill(std::span<std::byte> out) override
    {
        auto const bytes = std::bit_cast<std::array<std::byte, 8>>(uint64_t { std::to_underlying(signal) });
        std::ranges::fill(out, std::byte { 0 });
        std::ranges::copy(std::span { bytes }.first(std::min(bytes.size(), out.size())), out.begin());
    }

    ServiceSignal signal = ServiceSignal::Wait; ///< What the service is told.
};

/// The steady clock, moved on as a test asks: what the serve reads its requests' deadlines against, so that
/// they come before the loop's clock reaches them.
class AheadClock final: public core::platform::IClock
{
  public:
    [[nodiscard]] core::platform::SteadyTimePoint now() const noexcept override
    {
        return core::platform::defaultSteadyClock().now() + _ahead.load();
    }

    /// Moves it on by @p duration.
    void advance(std::chrono::milliseconds duration) noexcept { _ahead = _ahead.load() + duration; }

  private:
    std::atomic<std::chrono::milliseconds> _ahead { 0ms };
};

/// `isoline serve` of threadedService().
class ThreadedServe final: public ServedVerb
{
  public:
    /// Starts the serve and waits until it listens.
    /// @param engine The engine.
    /// @param options Further options.
    ThreadedServe(std::string_view engine, std::initializer_list<Option> options):
        ThreadedServe { std::make_shared<Host>(), engine, options }
    {
    }

    /// Tells the service's instances @p signal.
    void tell(ServiceSignal signal) { _host->random.signal = signal; }

    /// Moves the clock of the requests' deadlines on by @p duration, the loop's not.
    void advanceDeadlines(std::chrono::milliseconds duration) { _host->clock.advance(duration); }

    /// Starts a request for @p path that waits for a store, while another holds the only one and the serve
    /// has one place in its queue (`--max-queued-requests 1`): of two requests one is refused then, once the
    /// other waits.
    /// @return What the two received so far, as it grows.
    [[nodiscard]] std::shared_ptr<std::vector<std::string>> startQueued(std::string const& path)
    {
        auto received = std::make_shared<std::vector<std::string>>(2);
        for (auto const index: std::views::iota(std::size_t { 0 }, received->size()))
            loop().spawn(request(this, path, received, index, std::make_shared<std::size_t>(1)));
        CHECK(eventually([&] {
            return std::ranges::any_of(
                *received, [](std::string const& text) { return answerOf(text).status == "503"; });
        }));
        return received;
    }

  private:
    /// What the serve reaches of the host that is the test's.
    struct Host
    {
        SignalRandom random {}; ///< Its insecure randomness.
        AheadClock clock {};    ///< The clock of its requests' deadlines.
    };

    ThreadedServe(std::shared_ptr<Host> const& host,
                  std::string_view engine,
                  std::initializer_list<Option> options):
        ServedVerb { ServedService { .text = isoline::cli::testing::threadedService(),
                                     .engine = engine,
                                     .prepare =
                                         [host](isoline::cli::ToolEnvironment& environment) {
                                             environment.insecureRandom = &host->random;
                                             environment.deadlineClock = &host->clock;
                                         } },
                     options },
        _host { host }
    {
    }

    std::shared_ptr<Host> _host;
};

} // namespace

TEST_CASE("ServeThreads.aThreadsWorkIsAnswered")
{
    for (auto const engine: engines())
    {
        CAPTURE(engine);
        auto serve = ThreadedServe { engine, {} };
        CHECK(serve.ask("/w41") == ok("w42\n"));
        CHECK(serve.stop() == ExitCode::Success);
    }
}

// The one slot is free again only once the store of the request before it went, its thread with it: after the
// grace, which begins no earlier than the request.
TEST_CASE("ServeThreads.aThreadLeftAfterTheResponseEndsWithTheGrace")
{
    // One store at a time, by the count of requests, and by the memory its worst case takes: 115 MiB
    // with compiled code, 168 to 184 MiB with the interpreter.
    constexpr auto OneStore =
        std::to_array<Option>({ { .option = VerbOption::MaxConcurrentRequests, .value = "1" },
                                { .option = VerbOption::MemoryBudget, .value = "240MiB" } });
    for (auto const engine: engines())
        for (auto const& limit: OneStore)
        {
            auto serve = ThreadedServe { engine,
                                         {
                                             limit,
                                             { .option = VerbOption::PostResponseGrace, .value = "300ms" },
                                         } };
            for (auto const* const path: { "/p", "/y", "/l", "/n" })
            {
                CAPTURE(engine, limit.value, path);
                serve.tell(ServiceSignal::Wait);
                auto const asked = serve.now();
                CHECK(serve.ask(path) == ok(std::format("{}00\n", path[1])));
                // `/l` spins from now on, its response ended.
                serve.tell(ServiceSignal::Go);
                // A fresh instance: this is the first request it was given.
                CHECK(serve.ask("/o") == ok("o01\n"));
                CHECK(serve.now() - asked >= 300ms);
            }
            CHECK(serve.stop() == ExitCode::Success);
        }
}

// A thread that ends its work within the grace does it, and its store goes then, not at the grace's end.
TEST_CASE("ServeThreads.aThreadFinishesItsWorkWithinTheGrace")
{
    for (auto const engine: engines())
    {
        CAPTURE(engine);
        auto serve = ThreadedServe { engine,
                                     { { .option = VerbOption::MaxConcurrentRequests, .value = "1" },
                                       { .option = VerbOption::PostResponseGrace, .value = Never } } };
        CHECK(serve.ask("/f") == ok("f00\n"));
        serve.tell(ServiceSignal::Go);
        CHECK(serve.ask("/o") == ok("o01\n"));
        CHECK_THAT(serve.calls(), ContainsSubstring(std::string { WorkDone }));
        CHECK(serve.stop() == ExitCode::Success);
    }
}

// Neither a thread that spins nor two that switch to one another give the loop back: the deadline ends them.
TEST_CASE("ServeThreads.aSpinningThreadEndsAtTheRequestDeadline")
{
    for (auto const engine: engines())
    {
        auto serve = ThreadedServe { engine,
                                     { { .option = VerbOption::MaxConcurrentRequests, .value = "1" },
                                       { .option = VerbOption::RequestTimeout, .value = "1s" } } };
        for (auto const* const path: { "/b", "/x" })
        {
            CAPTURE(engine, path);
            CHECK(serve.ask(path).status == "500");
            CHECK(serve.ask("/o") == ok("o01\n"));
        }
        CHECK(serve.stop() == ExitCode::Success);
    }
}

// A client that leaves holds its store no longer than the deadline.
TEST_CASE("ServeThreads.aClientThatLeavesHoldsNoStorePastTheDeadline")
{
    for (auto const engine: engines())
        for (auto const* const path: { "/d", "/h" })
        {
            CAPTURE(engine, path);
            auto serve = ThreadedServe { engine,
                                         { { .option = VerbOption::MaxConcurrentRequests, .value = "1" },
                                           { .option = VerbOption::PostResponseGrace, .value = "100ms" },
                                           { .option = VerbOption::RequestTimeout, .value = "1s" } } };
            serve.askAndLeave(path);
            CHECK(serve.ask("/o") == ok("o01\n"));
            CHECK(serve.stop() == ExitCode::Success);
        }
}

// Sixteen threads a store (ServeLimit::MaxThreads), the one `handle` runs on among them: a handler may have
// 15 others at once, whether they ran or not, and any number one after another.
TEST_CASE("ServeThreads.aRequestHasFifteenThreadsBesideItsOwn")
{
    for (auto const engine: engines())
    {
        CAPTURE(engine);
        auto serve = ThreadedServe { engine, {} };
        CHECK(serve.ask("/c15") == ok("c15\n"));
        CHECK(serve.ask("/c16").status == "500");
        CHECK(serve.ask("/r60") == ok("r60\n"));
        CHECK(serve.stop() == ExitCode::Success);
    }
}

TEST_CASE("ServeThreads.aTrappingThreadEndsItsRequestAlone")
{
    for (auto const engine: engines())
    {
        CAPTURE(engine);
        auto serve = ThreadedServe { engine, { { .option = VerbOption::RequestTimeout, .value = Never } } };
        CHECK(serve.ask("/t").status == "500");
        // Every thread suspended, and nothing to wake one: no reason to wait for the deadline.
        CHECK(serve.ask("/g").status == "500");
        CHECK(serve.ask("/a") == Answer { .status = "200", .body = "partial", .end = BodyEnd::CutOff });
        CHECK(serve.ask("/o") == ok("o01\n"));
        CHECK(serve.stop() == ExitCode::Success);
    }
}

// Asked to stop, a serve waits the drain timeout for a store whose thread still waits, before its response,
// in its body or after it, and no longer: not for the request deadline or the grace.
TEST_CASE("ServeThreads.aWaitingThreadDoesNotHoldTheStop")
{
    struct Row
    {
        std::string_view path;  ///< What is asked for.
        std::string_view until; ///< What the client has when the serve is asked to stop.
    };
    for (auto const engine: engines())
        for (auto const& [path, until]: { Row { .path = "/d", .until = "" },
                                          Row { .path = "/h", .until = "partial" },
                                          Row { .path = "/p", .until = "0\r\n" } })
        {
            CAPTURE(engine, path);
            auto serve = ThreadedServe { engine,
                                         { { .option = VerbOption::DrainTimeout, .value = "300ms" },
                                           { .option = VerbOption::RequestTimeout, .value = Never },
                                           { .option = VerbOption::PostResponseGrace, .value = Never } } };
            std::ignore = serve.start(std::string { path }, until);
            serve.untilOneRuns();
            auto const asked = serve.now();
            CHECK(serve.stop() == ExitCode::Success);
            CHECK(serve.now() - asked >= 300ms);
            CHECK_THAT(serve.world.diagnostics.str(), ContainsSubstring("1 stores interrupted"));
        }
}

// The drain's end is the loop's to decide, however late it looks: a store that waits is not ended before its
// connection is closed, though the clock of the deadlines passed the drain's end first.
TEST_CASE("ServeThreads.theDrainClosesConnectionsBeforeItEndsStores")
{
    for (auto const engine: engines())
        for (auto const& [path, until]: { std::pair { "/d", "" }, std::pair { "/h", "partial" } })
        {
            CAPTURE(engine, path);
            auto serve = ThreadedServe { engine,
                                         { { .option = VerbOption::DrainTimeout, .value = "2s" },
                                           { .option = VerbOption::RequestTimeout, .value = Never },
                                           { .option = VerbOption::PostResponseGrace, .value = Never } } };
            auto const received = serve.start(path, until);
            serve.untilOneRuns();
            serve.askToStop();
            serve.advanceDeadlines(2s);
            // Long enough for an interrupted store to end its request and close the connection.
            serve.pause(200ms);
            CHECK(answerOf(received->front()).status == (std::string_view { until }.empty() ? "" : "200"));
            CHECK(serve.stop() == ExitCode::Success);
            CHECK_THAT(serve.world.diagnostics.str(),
                       ContainsSubstring("1 closed at the drain timeout, 1 stores interrupted"));
        }
}

// A request that waits for a store when the drain runs out gets none: nothing of the serve is left once it
// ended, which the loop's further turns would touch.
TEST_CASE("ServeThreads.aQueuedRequestEndsWithTheStop")
{
    for (auto const engine: engines())
    {
        CAPTURE(engine);
        auto serve = ThreadedServe { engine,
                                     { { .option = VerbOption::MaxConcurrentRequests, .value = "1" },
                                       { .option = VerbOption::MaxQueuedRequests, .value = "1" },
                                       { .option = VerbOption::DrainTimeout, .value = "300ms" },
                                       { .option = VerbOption::RequestTimeout, .value = Never },
                                       { .option = VerbOption::PostResponseGrace, .value = Never } } };
        auto const running = serve.start("/d", "");
        serve.untilOneRuns();
        auto const queued = serve.startQueued("/d");
        CHECK(serve.stop() == ExitCode::Success);
        // The one that runs and the one that waits: their connections are closed before either is answered.
        CHECK_THAT(serve.world.diagnostics.str(),
                   ContainsSubstring("2 closed at the drain timeout, 1 stores interrupted"));
        serve.pause(50ms);
        CHECK(answerOf(running->front()).status.empty());
        // The other was refused at once: the queue has one place.
        CHECK(std::ranges::count(*queued, Answer {}, answerOf) == 1);
        CHECK(std::ranges::count_if(*queued,
                                    [](std::string const& text) { return answerOf(text).status == "503"; })
              == 1);
    }
}

// Until the drain runs out, a request that waits for a store still gets it.
TEST_CASE("ServeThreads.aQueuedRequestIsServedWithinTheDrain")
{
    for (auto const engine: engines())
    {
        CAPTURE(engine);
        auto serve = ThreadedServe { engine,
                                     { { .option = VerbOption::MaxConcurrentRequests, .value = "1" },
                                       { .option = VerbOption::MaxQueuedRequests, .value = "1" },
                                       { .option = VerbOption::DrainTimeout, .value = Never } } };
        auto const running = serve.start("/k", "");
        serve.untilOneRuns();
        auto const queued = serve.startQueued("/o");
        serve.askToStop();
        serve.tell(ServiceSignal::Go);
        CHECK(serve.stop() == ExitCode::Success);
        CHECK(answerOf(running->front()) == ok("k00\n"));
        CHECK(std::ranges::count(*queued, ok("o01\n"), answerOf) == 1);
        CHECK_THAT(serve.world.diagnostics.str(), ContainsSubstring("0 stores interrupted"));
    }
}

// A store that is being made when the drain runs out is interrupted there, its start function with it: the
// request that waited gets its store during the drain, and the instance spins as it starts.
TEST_CASE("ServeThreads.aStoreInTheMakingEndsWithTheStop")
{
    constexpr auto Later = 20s;
    for (auto const engine: engines())
    {
        CAPTURE(engine);
        auto serve = ThreadedServe { engine,
                                     { { .option = VerbOption::MaxConcurrentRequests, .value = "1" },
                                       { .option = VerbOption::MaxQueuedRequests, .value = "1" },
                                       { .option = VerbOption::DrainTimeout, .value = "2s" },
                                       { .option = VerbOption::RequestTimeout, .value = "20s" } } };
        auto const running = serve.start("/k", "");
        serve.untilOneRuns();
        auto const queued = serve.startQueued("/o");
        serve.askToStop();
        auto const asked = serve.now();
        serve.tell(ServiceSignal::GoAndSpin);
        CHECK(serve.stop() == ExitCode::Success);
        CHECK(serve.now() - asked < Later);
        CHECK(answerOf(running->front()) == ok("k00\n"));
        CHECK(std::ranges::count(*queued, ok("o01\n"), answerOf) == 0);
        CHECK_THAT(serve.world.diagnostics.str(), ContainsSubstring("1 stores interrupted"));
    }
}

// A thread that spins during the drain is ended with it, not at the later end of its deadline or its grace.
TEST_CASE("ServeThreads.aSpinningThreadDoesNotHoldTheStop")
{
    constexpr auto Grace = 20s;
    for (auto const engine: engines())
    {
        CAPTURE(engine);
        auto serve = ThreadedServe { engine,
                                     { { .option = VerbOption::DrainTimeout, .value = "1s" },
                                       { .option = VerbOption::RequestTimeout, .value = "20s" },
                                       { .option = VerbOption::PostResponseGrace, .value = "20s" } } };
        std::ignore = serve.start("/l", "0\r\n");
        serve.askToStop();
        auto const asked = serve.now();
        serve.tell(ServiceSignal::Go);
        CHECK(serve.stop() == ExitCode::Success);
        CHECK(serve.now() - asked < Grace);
        CHECK_THAT(serve.world.diagnostics.str(), ContainsSubstring("1 stores interrupted"));
    }
}

// The grace counts the time its store could run: another request that spins for longer than that takes none
// of it.
TEST_CASE("ServeThreads.anotherRequestsSpinTakesNoGrace")
{
    for (auto const engine: engines())
    {
        CAPTURE(engine);
        auto serve = ThreadedServe { engine,
                                     { { .option = VerbOption::RequestTimeout, .value = "2500ms" },
                                       { .option = VerbOption::PostResponseGrace, .value = "2s" } } };
        CHECK(serve.ask("/f") == ok("f00\n"));
        CHECK(serve.ask("/b").status == "500");
        CHECK_THAT(serve.calls(), !ContainsSubstring(std::string { WorkDone }));
        // Only a thread that outlived the spin hears it.
        serve.tell(ServiceSignal::Go);
        CHECK(serve.stop() == ExitCode::Success);
        CHECK_THAT(serve.calls(), ContainsSubstring(std::string { WorkDone }));
    }
}

// A serve asked to stop leaves a thread that works after its response the drain to finish in.
TEST_CASE("ServeThreads.aThreadFinishesItsWorkWithinTheDrain")
{
    for (auto const engine: engines())
    {
        CAPTURE(engine);
        auto serve = ThreadedServe { engine,
                                     { { .option = VerbOption::DrainTimeout, .value = Never },
                                       { .option = VerbOption::PostResponseGrace, .value = Never } } };
        CHECK(serve.ask("/f") == ok("f00\n"));
        serve.askToStop();
        serve.tell(ServiceSignal::Go);
        CHECK(serve.stop() == ExitCode::Success);
        CHECK_THAT(serve.calls(), ContainsSubstring(std::string { WorkDone }));
        CHECK_THAT(serve.world.diagnostics.str(), ContainsSubstring("0 stores interrupted"));
    }
}

TEST_CASE("ServeThreads.requestsAtTheSameTimeDoNotMix")
{
    for (auto const engine: engines())
    {
        CAPTURE(engine);
        auto serve = ThreadedServe { engine, {} };
        auto paths = std::vector<std::string> {};
        auto expected = std::vector<Answer> {};
        for (auto const number: std::views::iota(10, 34))
        {
            paths.push_back(std::format("/w{}", number));
            expected.push_back(ok(std::format("w{}\n", number + 1)));
        }
        CHECK(serve.askAll(paths) == expected);
        CHECK(serve.stop() == ExitCode::Success);
    }
}
