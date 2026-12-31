// SPDX-License-Identifier: Apache-2.0
// `isoline serve` with a proxy, a service that returns the response its client received, unread: the verb
// whole, over loopback ports. Its upstream stops in the middle of that response, which nothing of the guest
// waits for: the serve does, and must not once the store ended.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <chrono>
#include <initializer_list>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include <isoline/cli/ToolEnvironment.hpp>
#include <isoline/cli/VerbArguments.hpp>
#include <isoline/cli/testing/ServedVerb.hpp>
#include <isoline/wasi/http/testing/HttpServiceGuest.hpp>
#include <isoline/wasi/http/testing/StalledServer.hpp>

using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::EndsWith;
using isoline::cli::ExitCode;
using isoline::cli::ToolEnvironment;
using isoline::cli::VerbOption;
using isoline::cli::testing::Answer;
using isoline::cli::testing::answerOf;
using isoline::cli::testing::BodyEnd;
using isoline::cli::testing::ok;
using isoline::cli::testing::Option;
using isoline::cli::testing::ServedService;
using isoline::cli::testing::ServedVerb;
using isoline::wasi::http::testing::StalledServer;
using namespace std::chrono_literals;

namespace
{

/// A duration of an option that no case reaches.
constexpr auto Never = std::string_view { "10m" };

/// HttpMiddlewareGuest with wasi:http/client's `send` as the handler it forwards to, which asks for what it
/// is asked for of the `Host` it is asked by.
[[nodiscard]] std::string proxy()
{
    auto text = std::string { isoline::wasi::http::testing::HttpMiddlewareGuest };
    for (auto const& [from, to]:
         { std::pair { std::string_view { R"((import "wasi:http/handler@0.3.2" (instance $upstream)" },
                       std::string_view { R"((import "wasi:http/client@0.3.2" (instance $upstream)" } },
           std::pair { std::string_view { R"((export "handle" (func async)" },
                       std::string_view { R"((export "send" (func async)" } },
           std::pair { std::string_view { R"((alias export $upstream "handle")" },
                       std::string_view { R"((alias export $upstream "send")" } } })
    {
        auto const at = text.find(from);
        REQUIRE(at != std::string::npos);
        text.replace(at, from.size(), to);
    }
    return text;
}

/// The connects a case's proxy may make.
constexpr auto Loopback = std::string_view { "127.0.0.0/8:*" };

/// A response's start, after which its connection is not kept for another request, the rest of its body, and
/// the body's end with its trailers.
constexpr auto LateStart = std::string_view { "HTTP/1.1 200 OK\r\nConnection: close\r\nTransfer-Encoding: "
                                              "chunked\r\nTrailer: x-late\r\n\r\n7\r\npartial\r\n" };
constexpr auto LateChunk = std::string_view { "6\r\n, more\r\n" };
constexpr auto LateEnd = std::string_view { "9\r\n, and all\r\n0\r\nx-late: done\r\n\r\n" };

/// A serve of proxy() and the upstream it asks, on one loop.
class ProxyServe
{
  public:
    /// @param start What the upstream sends unasked.
    /// @param options The serve's options.
    ProxyServe(std::string_view start, std::initializer_list<Option> options):
        ProxyServe { std::make_shared<std::unique_ptr<StalledServer>>(), start, options }
    {
    }

  private:
    /// The upstream is made before the serve starts: the serve waits at its end for the flows spawned since,
    /// which the upstream's accepting must not be one of. The service owns it, and goes before the loop.
    ProxyServe(std::shared_ptr<std::unique_ptr<StalledServer>> const& made,
               std::string_view start,
               std::initializer_list<Option> options):
        serve { ServedService { .text = proxy(),
                                .prepare =
                                    [made, start](ToolEnvironment& environment) {
                                        *made = std::make_unique<StalledServer>(*environment.loop, start);
                                    } },
                options },
        upstream { **made }
    {
        serve.host = upstream.authority();
    }

  public:
    ServedVerb serve;
    StalledServer& upstream;
};

} // namespace

// At the drain's end the store is interrupted, and the body it forwards is cut off with it: the serve does
// not wait for the upstream (600 s by default), whose connection it closes.
TEST_CASE("ServeProxy.aStalledUpstreamDoesNotHoldTheStop")
{
    for (auto const start: { StalledServer::InBody, StalledServer::InTrailers })
    {
        CAPTURE(start);
        auto proxied = ProxyServe { start,
                                    { { .option = VerbOption::AllowConnect, .value = Loopback },
                                      { .option = VerbOption::DrainTimeout, .value = "300ms" },
                                      { .option = VerbOption::RequestTimeout, .value = Never } } };
        auto& serve = proxied.serve;
        auto& upstream = proxied.upstream;
        auto const received = serve.start("/", "partial");
        auto const asked = serve.now();
        CHECK(serve.stop() == ExitCode::Success);
        CHECK(serve.now() - asked >= 300ms);
        CHECK(answerOf(received->front()).end == BodyEnd::CutOff);
        CHECK_THAT(serve.world.diagnostics.str(), ContainsSubstring("1 stores interrupted"));
        CHECK(upstream.ended() == 1);
        CHECK(serve.flowsLeft() == 0);
    }
}

// Nor does it when the client left before: nothing of the serve hears that, as it reads the upstream.
TEST_CASE("ServeProxy.aClientThatLeftDoesNotHoldTheStop")
{
    auto proxied = ProxyServe { StalledServer::InBody,
                                { { .option = VerbOption::AllowConnect, .value = Loopback },
                                  { .option = VerbOption::DrainTimeout, .value = "300ms" },
                                  { .option = VerbOption::RequestTimeout, .value = Never } } };
    auto& serve = proxied.serve;
    auto& upstream = proxied.upstream;
    serve.askAndLeave("/", "partial");
    CHECK(serve.stop() == ExitCode::Success);
    CHECK_THAT(serve.world.diagnostics.str(), ContainsSubstring("1 stores interrupted"));
    CHECK(upstream.ended() == 1);
    CHECK(serve.flowsLeft() == 0);
}

// The request deadline ends such a request too, and gives its slot to the next.
TEST_CASE("ServeProxy.aStalledUpstreamEndsAtTheRequestDeadline")
{
    auto proxied = ProxyServe { StalledServer::InBody,
                                { { .option = VerbOption::AllowConnect, .value = Loopback },
                                  { .option = VerbOption::MaxConcurrentRequests, .value = "1" },
                                  { .option = VerbOption::RequestTimeout, .value = "1s" } } };
    auto& serve = proxied.serve;
    auto& upstream = proxied.upstream;
    auto const cutOff = Answer { .status = "200", .body = "partial", .end = BodyEnd::CutOff };
    CHECK(serve.ask("/") == cutOff);
    CHECK(serve.ask("/") == cutOff);
    CHECK(serve.stop() == ExitCode::Success);
    CHECK(upstream.ended() == 2);
    CHECK(serve.flowsLeft() == 0);
}

// A response that still comes when the stop is asked for is delivered whole within the drain, its later
// chunks and its trailers included.
TEST_CASE("ServeProxy.aRunningResponseIsDeliveredWithinTheDrain")
{
    auto proxied = ProxyServe { LateStart,
                                { { .option = VerbOption::AllowConnect, .value = Loopback },
                                  { .option = VerbOption::DrainTimeout, .value = "8s" },
                                  { .option = VerbOption::RequestTimeout, .value = Never } } };
    auto& serve = proxied.serve;
    auto& upstream = proxied.upstream;
    auto const received = serve.start("/", "partial");
    serve.askToStop();
    CHECK(answerOf(received->front()) == Answer { .status = "200", .body = "partial" });
    upstream.send(LateChunk);
    CHECK(serve.eventually([&] { return answerOf(received->front()).body == "partial, more"; }));
    upstream.send(LateEnd);
    CHECK(serve.stop() == ExitCode::Success);
    CHECK(answerOf(received->front()) == ok("partial, more, and all"));
    CHECK_THAT(received->front(), EndsWith("\r\n0\r\nx-late: done\r\n\r\n"));
    CHECK_THAT(serve.world.diagnostics.str(),
               ContainsSubstring("0 closed at the drain timeout, 0 stores interrupted"));
    CHECK(upstream.ended() == 1);
    CHECK(serve.flowsLeft() == 0);
}
