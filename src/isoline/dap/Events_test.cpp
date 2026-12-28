// SPDX-License-Identifier: Apache-2.0
#include <core/Clock.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/dap/Limits.hpp>
#include <isoline/dap/detail/Events.hpp>
#include <isoline/dap/detail/Reading.hpp>
#include <isoline/dap/testing/ManualWaitClock.hpp>
#include <isoline/dap/testing/MemoryStream.hpp>
#include <isoline/json/Value.hpp>
#include <isoline/testing/JoiningThread.hpp>

using namespace isoline::dap;
using namespace isoline::dap::detail;
using isoline::dap::testing::MemoryStream;
using isoline::debug::StopReason;
using isoline::testing::JoiningThread;
namespace json = isoline::json;

namespace
{

Request requestOf(int64_t seq, std::string_view command = "threads", json::Value arguments = {})
{
    return { .seq = seq, .command = std::string { command }, .arguments = std::move(arguments) };
}

/// Takes the next event, which is a request.
RequestCame takeRequest(EventQueue& queue)
{
    auto event = queue.next({});
    REQUIRE(event.has_value());
    REQUIRE(std::holds_alternative<RequestCame>(*event));
    return std::get<RequestCame>(*std::move(event));
}

template <typename Expected>
Expected takeAs(EventQueue& queue)
{
    auto event = queue.next({});
    REQUIRE(event.has_value());
    REQUIRE(std::holds_alternative<Expected>(*event));
    return std::get<Expected>(*std::move(event));
}

std::span<std::byte const> bytesOf(std::string_view text)
{
    return std::as_bytes(std::span { text });
}

std::string framed(std::string_view body)
{
    return std::format("Content-Length: {}\r\n\r\n{}", body.size(), body);
}

} // namespace

TEST_CASE("dap.Events: the guest's end comes first, then the park, then a request, then output", "[dap]")
{
    auto queue = EventQueue { Limits {} };
    CHECK(!queue.next({}).has_value());
    // A guest that prints without end does not starve a request.
    CHECK(queue.write(OutputCategory::Stdout, "a") == Room::More);
    CHECK(queue.put(requestOf(1)) == Taken::Yes);
    CHECK(queue.put(requestOf(2)) == Taken::Yes);
    CHECK(takeRequest(queue).request.seq == 1);
    queue.parked(StopReason::Pause);
    queue.programLoaded(LoadedProgram { .name = "guest" });
    CHECK(takeAs<ProgramLoaded>(queue).result->name == "guest");
    CHECK(takeAs<GuestParked>(queue).reason == StopReason::Pause);
    CHECK(queue.write(OutputCategory::Stdout, "b") == Room::More);
    queue.parked(std::nullopt);
    queue.guestEnded(GuestEnd { .exitCode = 3 });
    CHECK(takeAs<GuestEnded>(queue).how->exitCode == 3);
    CHECK(takeAs<GuestParked>(queue).reason == std::nullopt);
    CHECK(takeRequest(queue).request.seq == 2);
    CHECK(queue.write(OutputCategory::Stdout, "c") == Room::More);
    CHECK(takeAs<OutputPart>(queue).text == "c");
    CHECK(!queue.next({}).has_value());
}

TEST_CASE("dap.Events: what the guest printed before a park or its end comes with it", "[dap]")
{
    auto queue = EventQueue { Limits {} };
    CHECK(queue.write(OutputCategory::Stdout, "a\xC3") == Room::More);
    queue.parked(StopReason::Breakpoint);
    CHECK(takeAs<GuestParked>(queue).output == std::vector<OutputPart> { { OutputCategory::Stdout, "a" } });
    queue.guestEnded(std::nullopt);
    auto const ended = takeAs<GuestEnded>(queue);
    CHECK(!ended.how.has_value());
    CHECK(ended.output == std::vector<OutputPart> { { OutputCategory::Stdout, "\xC3" } });
}

TEST_CASE("dap.Events: the stream's end waits for the requests before it, and output is dropped", "[dap]")
{
    auto queue = EventQueue { Limits { .outputWaiting = 1 } };
    CHECK(queue.write(OutputCategory::Stdout, "a") == Room::Full);
    CHECK(!queue.takeOwedCall());
    CHECK(queue.put(requestOf(1)) == Taken::Yes);
    queue.streamEnded(StreamError::Closed);
    queue.streamEnded(StreamError::Failed);
    CHECK(queue.takeOwedCall());
    CHECK(queue.write(OutputCategory::Stdout, "b") == Room::More);
    CHECK(takeRequest(queue).request.seq == 1);
    CHECK(takeAs<StreamEnded>(queue).error == StreamError::Closed);
    CHECK(!queue.next({}).has_value());
}

TEST_CASE("dap.Events: no more requests wait than may, but a disconnect has its place", "[dap]")
{
    auto queue = EventQueue { Limits {} };
    for (auto const seq: std::views::iota(int64_t { 1 }, int64_t { 257 }))
        REQUIRE(queue.put(requestOf(seq)) == Taken::Yes);
    CHECK(queue.put(requestOf(300)) == Taken::TooMany);
    CHECK(queue.put(std::unexpected { BadMessage { .why = "x" } }) == Taken::TooMany);
    CHECK(queue.put(requestOf(301, "disconnect")) == Taken::Yes);
    CHECK(queue.put(requestOf(302, "disconnect")) == Taken::TooMany);
    CHECK(queue.messagesWaiting() == 257);
    // A flag needs no place.
    queue.guestEnded(std::nullopt);
    takeAs<GuestEnded>(queue);
}

TEST_CASE("dap.Events: a cancel marks the request it names, while that waits or is in progress", "[dap]")
{
    auto const cancel = [](int64_t seq, json::Value id) {
        return requestOf(seq, "cancel", json::Object { { "requestId", std::move(id) } });
    };
    auto queue = EventQueue { Limits {} };
    CHECK(queue.put(requestOf(1)) == Taken::Yes);
    CHECK(queue.put(requestOf(2)) == Taken::Yes);
    CHECK(queue.put(std::unexpected { BadMessage { .seq = 3 } }) == Taken::Yes);
    CHECK(queue.put(cancel(4, 2)) == Taken::Yes);
    CHECK(queue.put(cancel(5, 99)) == Taken::Yes);
    CHECK(queue.put(cancel(6, nullptr)) == Taken::Yes);
    CHECK(takeRequest(queue).cancellation == Cancellation::None);
    CHECK(!queue.isCancelled(1, {}));
    CHECK(queue.put(cancel(7, 1)) == Taken::Yes);
    CHECK(queue.isCancelled(1, {}));
    CHECK(!queue.isClientGone({}));
    CHECK(takeRequest(queue).cancellation == Cancellation::Cancelled);
    // What is over is forgotten, and so is what never came.
    CHECK(!queue.isCancelled(1, {}));
    CHECK(!queue.isCancelled(99, {}));
    CHECK(takeAs<BadMessage>(queue).seq == 3);
    CHECK(!queue.isCancelled(2, {}));
}

TEST_CASE("dap.Events: a client that leaves has its requests answered for a while, and then given up",
          "[dap]")
{
    auto const limits = Limits {};
    auto const start = core::SteadyTimePoint {};
    auto const end = start + limits.answeringAfterEnd;
    auto const justBefore = end - std::chrono::milliseconds { 1 };
    for (auto const* const command: { "disconnect", "terminate" })
    {
        CAPTURE(command);
        auto queue = EventQueue { limits };
        for (auto const seq: { 1, 2 })
            CHECK(queue.put(requestOf(seq)) == Taken::Yes);
        CHECK(takeRequest(queue).request.seq == 1);
        CHECK(!queue.isCancelled(1, start - std::chrono::hours { 1 }));
        CHECK(queue.put(requestOf(3, command)) == Taken::Yes);
        CHECK(!queue.isCancelled(1, start));
        CHECK(!queue.isCancelled(1, justBefore));
        CHECK(!queue.isClientGone(justBefore));
        CHECK(queue.isCancelled(1, end));
        CHECK(queue.isClientGone(end));
        // The time is that of all together, but each is begun.
        CHECK(takeRequest(queue).cancellation == Cancellation::None);
        CHECK(!queue.isCancelled(2, justBefore));
        CHECK(queue.isCancelled(2, end));
        // Once it is taken itself, nothing waits for it. A program may outlive a `terminate`.
        CHECK(takeRequest(queue).cancellation == Cancellation::None);
        CHECK(!queue.isCancelled(3, end));
        // The next one that leaves has the time again.
        CHECK(queue.put(requestOf(4, "disconnect")) == Taken::Yes);
        CHECK(!queue.isCancelled(3, end));
        CHECK(queue.isCancelled(3, end + limits.answeringAfterEnd));
    }
    auto queue = EventQueue { limits };
    CHECK(queue.put(requestOf(1)) == Taken::Yes);
    CHECK(queue.put(requestOf(2)) == Taken::Yes);
    CHECK(takeRequest(queue).request.seq == 1);
    queue.streamEnded(StreamError::Closed);
    CHECK(!queue.isCancelled(1, start));
    CHECK(queue.isCancelled(1, end));
    CHECK(takeRequest(queue).cancellation == Cancellation::None);
    CHECK(queue.isCancelled(2, end));
}

TEST_CASE("dap.Events: between threads, the session waits for its next event and calls a writer back",
          "[dap]")
{
    auto clock = SteadyWaitClock {};
    auto events = Events { Limits { .outputWaiting = 1, .answeringAfterEnd = {} }, clock };
    auto calls = 0;
    events.onRoom([&] { ++calls; });
    auto taken = std::vector<Event> {};
    {
        auto session = JoiningThread { [&] {
            for ([[maybe_unused]] auto const _: std::views::iota(0, 6))
                taken.push_back(events.next());
        } };
        CHECK(events.put(requestOf(1)) == Taken::Yes);
        CHECK(events.write(OutputCategory::Stdout, bytesOf("a")) == Room::Full);
        events.programLoaded(std::unexpected { "no such file" });
        events.parked(std::nullopt);
        events.guestEnded(std::nullopt);
        CHECK(!events.isCancelled(1));
        CHECK(!events.isClientGone());
        events.streamEnded(StreamError::Closed);
        // One event may have been taken before another came, and output is an event only if none took it
        // along.
        CHECK(events.put(requestOf(2)) == Taken::Yes);
    }
    CHECK(taken.size() == 6);
    CHECK(calls == 1);
    // The client has left.
    CHECK(events.isCancelled(1));
    CHECK(events.isClientGone());
}

TEST_CASE("dap.Events: the reader puts what the client sends", "[dap]")
{
    auto stream = MemoryStream {};
    stream.send(framed(R"({"seq":1,"type":"request","command":"threads"})") + framed("junk"));
    stream.finish();
    auto clock = SteadyWaitClock {};
    auto events = Events { Limits {}, clock };
    auto const end = readRequests(stream, events, Limits {});
    CHECK(end.error == StreamError::Closed);
    CHECK(end.reason.empty());
    // What waits is yet to be answered.
    CHECK(stream.write({}).has_value());
    CHECK(std::get<RequestCame>(events.next()).request.command == "threads");
    CHECK(std::get<BadMessage>(events.next()).why == "line 1, column 1: unexpected character");
}

TEST_CASE("dap.Events: the reader gives up a stream that is no protocol's, or of too many requests", "[dap]")
{
    auto const request = framed(R"({"seq":1,"type":"request","command":"threads"})");
    auto clock = SteadyWaitClock {};
    auto stream = MemoryStream {};
    // The client has not hung up: the reader itself ends it, and does not wait.
    stream.send(request + "no header\r\n\r\n");
    auto events = Events { Limits {}, clock };
    auto const broken = readRequests(stream, events, Limits {});
    CHECK(broken.error == StreamError::Failed);
    CHECK(broken.reason == "a line of a message's header is no field");

    constexpr auto Few = Limits { .requestsWaiting = 2 };
    auto many = MemoryStream {};
    many.send(request + request + request);
    auto others = Events { Few, clock };
    auto const flooded = readRequests(many, others, Few);
    CHECK(flooded.error == StreamError::Failed);
    CHECK(flooded.reason == "more requests wait for an answer than may");
}

TEST_CASE("dap.Events: a time that was asked for is an event once it has come, and once", "[dap]")
{
    auto queue = EventQueue { Limits {} };
    auto const begin = isoline::dap::testing::ManualWaitClock {}.now();
    auto const second = std::chrono::seconds { 1 };
    queue.setTimer(begin + second);
    CHECK(!queue.next(begin).has_value());
    CHECK(queue.timer() == begin + second);
    // A later one takes its place.
    queue.setTimer(begin + 2 * second);
    CHECK(!queue.next(begin + second).has_value());
    CHECK(queue.put(requestOf(1)) == Taken::Yes);
    CHECK(std::holds_alternative<TimerCame>(queue.next(begin + 2 * second).value()));
    CHECK(!queue.timer().has_value());
    CHECK(std::holds_alternative<RequestCame>(queue.next(begin + 2 * second).value()));

    auto clock = isoline::dap::testing::ManualWaitClock {};
    auto events = Events { Limits {}, clock };
    events.setTimer(second);
    auto advancing = JoiningThread { [&] { clock.advance(second); } };
    CHECK(std::holds_alternative<TimerCame>(events.next()));

    auto steady = SteadyWaitClock {};
    auto real = Events { Limits {}, steady };
    real.setTimer(std::chrono::milliseconds { 1 });
    CHECK(std::holds_alternative<TimerCame>(real.next()));
}

TEST_CASE("dap.Events: a limit of nothing lets one wait, and a call nobody set stays owed", "[dap]")
{
    auto clock = SteadyWaitClock {};
    auto events = Events { Limits { .requestsWaiting = 0, .outputWaiting = 0 }, clock };
    CHECK(events.put(requestOf(1)) == Taken::Yes);
    CHECK(events.put(requestOf(2)) == Taken::TooMany);
    CHECK(events.write(OutputCategory::Stdout, bytesOf("a")) == Room::Full);
    static_cast<void>(events.next());
    static_cast<void>(events.next());
    auto calls = 0;
    events.onRoom([&] { ++calls; });
    CHECK(events.put(requestOf(3)) == Taken::Yes);
    static_cast<void>(events.next());
    CHECK(calls == 1);
}
