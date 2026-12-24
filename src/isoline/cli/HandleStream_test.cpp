// SPDX-License-Identifier: Apache-2.0
// The transport over a parent's handles, on the system's own pipes: an in-memory stream cannot show that
// close() ends a call the kernel holds.
#include <core/platform/Types.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <future>
#include <memory>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <isoline/cli/HandleStream.hpp>
#include <isoline/cli/Host.hpp>
#include <isoline/cli/testing/ClientChannel.hpp>
#include <isoline/dap/ByteStream.hpp>

using isoline::cli::makeHandleStream;
using isoline::cli::StreamHandles;
using isoline::cli::testing::Channel;
using isoline::cli::testing::ChannelKind;
using isoline::cli::testing::channelKinds;
using isoline::cli::testing::makeChannel;
using isoline::dap::IByteStream;
using isoline::dap::StreamError;

namespace
{

/// More than any pipe or socket holds.
constexpr auto MoreThanFits = std::size_t { 4 } * 1024 * 1024;

/// How long a call that must end may take, on a busy machine under a sanitizer.
constexpr auto Bound = std::chrono::seconds { 30 };

/// How long a thread is given to come to wait in the kernel. A case holds where that took longer too: it then
/// shows a call made after close() and not one in progress.
constexpr auto TimeToBlock = std::chrono::milliseconds { 50 };

/// A server's stream and the client's ends of it.
struct Connection
{
    Channel toServer;
    Channel toClient;
    std::unique_ptr<IByteStream> stream;

    explicit Connection(ChannelKind kind):
        toServer { makeChannel(kind) },
        toClient { makeChannel(kind) },
        stream { makeHandleStream(
            StreamHandles { .input = toServer.read.get(), .output = toClient.write.get() }) }
    {
        // As the tool does when it starts.
        isoline::cli::ignoreBrokenPipeSignal();
    }

    /// The client sends @p text.
    void send(std::string_view text) const
    {
        REQUIRE(core::platform::platformWrite(toServer.write.get(), text.data(), text.size())
                == static_cast<std::intptr_t>(text.size()));
    }

    /// The client is gone, both ways.
    void hangUp()
    {
        toServer.write.reset();
        toClient.read.reset();
    }
};

/// The bytes of @p text.
[[nodiscard]] std::span<std::byte const> bytesOf(std::string_view text)
{
    return std::as_bytes(std::span { text });
}

/// One read of @p stream, as text.
[[nodiscard]] std::expected<std::string, StreamError> readSome(IByteStream& stream, std::size_t most = 4096)
{
    auto buffer = std::vector<char>(most);
    return stream.read(std::as_writable_bytes(std::span { buffer })).transform([&](std::size_t count) {
        return std::string { buffer.data(), count };
    });
}

/// Runs @p call on a thread of its own and @p then on this one, once the call has begun and had @p delay to
/// come to wait.
/// @param connection Hung up where the call does not end, so that the case fails and does not hang.
/// @return What the call gave.
template <typename Call>
[[nodiscard]] auto whileWaiting(Connection& connection,
                                std::chrono::milliseconds delay,
                                Call call,
                                std::function<void()> const& then)
{
    auto begun = std::promise<void> {};
    auto result = std::async(std::launch::async, [&] {
        begun.set_value();
        return call();
    });
    begun.get_future().wait();
    std::this_thread::sleep_for(delay);
    then();
    auto const state = result.wait_for(Bound);
    if (state != std::future_status::ready)
        connection.hangUp();
    CHECK(state == std::future_status::ready);
    return result.get();
}

/// Every kind of channel of this system, one a run of the case.
[[nodiscard]] ChannelKind eachKind()
{
    auto const kinds = channelKinds();
    return GENERATE_COPY(from_range(kinds.begin(), kinds.end()));
}

} // namespace

TEST_CASE("HandleStream.closeEndsAReadThatWaits")
{
    auto connection = Connection { eachKind() };
    auto& stream = *connection.stream;
    auto const read =
        whileWaiting(connection, TimeToBlock, [&] { return readSome(stream); }, [&] { stream.close(); });
    REQUIRE_FALSE(read.has_value());
    CHECK(read.error() == StreamError::Closed);
}

TEST_CASE("HandleStream.closeEndsAWriteToAClientThatDoesNotRead")
{
    auto connection = Connection { eachKind() };
    auto& stream = *connection.stream;
    auto const text = std::string(MoreThanFits, 'x');
    auto const written = whileWaiting(
        connection, TimeToBlock, [&] { return stream.write(bytesOf(text)); }, [&] { stream.close(); });
    REQUIRE_FALSE(written.has_value());
    CHECK(written.error() == StreamError::Closed);
}

TEST_CASE("HandleStream.closeMeetsACallAtAnyMoment")
{
    // Without a delay close() comes before the call, on its way into the kernel, or while it waits there.
    auto const kind = eachKind();
    auto const text = std::string(MoreThanFits, 'x');
    for ([[maybe_unused]] auto const round: std::views::iota(0, 100))
    {
        auto connection = Connection { kind };
        auto& stream = *connection.stream;
        auto writing = std::async(std::launch::async, [&] { return stream.write(bytesOf(text)); });
        auto const read = whileWaiting(
            connection,
            std::chrono::milliseconds { 0 },
            [&] { return readSome(stream); },
            [&] { stream.close(); });
        REQUIRE_FALSE(read.has_value());
        CHECK(read.error() == StreamError::Closed);
        auto const written = writing.get();
        REQUIRE_FALSE(written.has_value());
        CHECK(written.error() == StreamError::Closed);
    }
}

TEST_CASE("HandleStream.aClosedStreamStaysClosed")
{
    auto connection = Connection { eachKind() };
    auto& stream = *connection.stream;
    connection.send("unread");
    stream.close();
    stream.close();
    for ([[maybe_unused]] auto const round: std::views::iota(0, 3))
    {
        auto const read = readSome(stream);
        REQUIRE_FALSE(read.has_value());
        CHECK(read.error() == StreamError::Closed);
        auto const written = stream.write(bytesOf("late"));
        REQUIRE_FALSE(written.has_value());
        CHECK(written.error() == StreamError::Closed);
    }
}

TEST_CASE("HandleStream.closeDoesNotCloseTheHandles")
{
    auto connection = Connection { eachKind() };
    connection.send("left");
    connection.stream->close();
    connection.stream.reset();
    // They are the process's: another stream over them goes on.
    auto const again = makeHandleStream(
        StreamHandles { .input = connection.toServer.read.get(), .output = connection.toClient.write.get() });
    CHECK(readSome(*again) == "left");
    CHECK(again->write(bytesOf("said")).has_value());
}

TEST_CASE("HandleStream.aClientThatIsGone")
{
    auto connection = Connection { eachKind() };
    auto& stream = *connection.stream;
    SECTION("what it sent is read first")
    {
        connection.send("last words");
        connection.hangUp();
        CHECK(readSome(stream) == "last words");
        auto const read = readSome(stream);
        REQUIRE_FALSE(read.has_value());
        CHECK(read.error() == StreamError::Closed);
    }
    SECTION("a write finds it gone")
    {
        connection.hangUp();
        auto const written = stream.write(bytesOf("anyone?"));
        REQUIRE_FALSE(written.has_value());
        CHECK(written.error() == StreamError::Closed);
    }
    SECTION("it goes while a read waits")
    {
        auto const read = whileWaiting(
            connection, TimeToBlock, [&] { return readSome(stream); }, [&] { connection.hangUp(); });
        REQUIRE_FALSE(read.has_value());
        CHECK(read.error() == StreamError::Closed);
    }
    SECTION("it goes while a write waits")
    {
        auto const text = std::string(MoreThanFits, 'x');
        auto const written = whileWaiting(
            connection,
            TimeToBlock,
            [&] { return stream.write(bytesOf(text)); },
            [&] { connection.hangUp(); });
        REQUIRE_FALSE(written.has_value());
        CHECK(written.error() == StreamError::Closed);
    }
}

TEST_CASE("HandleStream.bytesInSmallPieces")
{
    // Every byte value, a line end and Ctrl-Z among them: no text mode touches them.
    auto message = std::string {};
    for (auto const value: std::views::iota(0, 256))
        message += static_cast<char>(value);
    auto connection = Connection { eachKind() };
    auto& stream = *connection.stream;
    SECTION("sent one at a time")
    {
        auto received = std::string {};
        for (auto const& byte: message)
        {
            connection.send(std::string_view { &byte, 1 });
            auto const read = readSome(stream);
            REQUIRE(read.has_value());
            received += *read;
        }
        CHECK(received == message);
    }
    SECTION("read three at a time")
    {
        connection.send(message);
        auto received = std::string {};
        while (received.size() < message.size())
        {
            auto const read = readSome(stream, 3);
            REQUIRE(read.has_value());
            REQUIRE_FALSE(read->empty());
            received += *read;
        }
        CHECK(received == message);
    }
}

TEST_CASE("HandleStream.aLongWriteWaitsForASlowReader")
{
    auto connection = Connection { eachKind() };
    auto& stream = *connection.stream;
    auto text = std::string(MoreThanFits / 4, '\0');
    std::ranges::generate(text, [next = 0U]() mutable { return static_cast<char>(next++ % 251U); });
    auto client = std::async(std::launch::async, [&] {
        auto received = std::string {};
        auto piece = std::array<char, 1000> {};
        while (received.size() < text.size())
        {
            auto const count =
                core::platform::platformRead(connection.toClient.read.get(), piece.data(), piece.size());
            if (count <= 0)
                break;
            received.append(piece.data(), static_cast<std::size_t>(count));
        }
        return received;
    });
    CHECK(stream.write({}).has_value());
    CHECK(stream.write(bytesOf(text)).has_value());
    CHECK(client.get() == text);
}

TEST_CASE("HandleStream.readsAndWritesAtOnce")
{
    // A client that sends before it reads: the write that waits holds up no read.
    auto connection = Connection { eachKind() };
    auto& stream = *connection.stream;
    auto const text = std::string(MoreThanFits, 'x');
    auto writing = std::async(std::launch::async, [&] { return stream.write(bytesOf(text)); });
    for (auto const* const message: { "one", "two", "three" })
    {
        connection.send(message);
        CHECK(readSome(stream) == message);
    }
    stream.close();
    CHECK_FALSE(writing.get().has_value());
}

TEST_CASE("HandleStream.whatIsNoHandleFails")
{
    auto const stream = makeHandleStream(
        StreamHandles { .input = core::platform::InvalidHandle, .output = core::platform::InvalidHandle });
    auto const read = readSome(*stream);
    REQUIRE_FALSE(read.has_value());
    CHECK(read.error() == StreamError::Failed);
    auto const written = stream->write(bytesOf("x"));
    REQUIRE_FALSE(written.has_value());
    CHECK(written.error() == StreamError::Failed);
}
