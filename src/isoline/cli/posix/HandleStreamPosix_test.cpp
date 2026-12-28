// SPDX-License-Identifier: Apache-2.0
// What the transport owes the parent it shares its descriptors with, and the descriptors only POSIX has.
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdlib>
#include <future>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include <fcntl.h>
#include <pthread.h>
#include <termios.h>
#include <unistd.h>

#include <isoline/cli/HandleStream.hpp>
#include <isoline/cli/HandleStreamPosix.hpp>
#include <isoline/cli/testing/ClientChannel.hpp>
#include <isoline/dap/ByteStream.hpp>

using isoline::cli::makeHandleStream;
using isoline::cli::StreamHandles;
using isoline::cli::testing::Channel;
using isoline::cli::testing::ChannelKind;
using isoline::cli::testing::makeChannel;
using isoline::cli::testing::OwnedHandle;
using isoline::dap::StreamError;

namespace
{

/// One read of @p handle through a stream, as text.
[[nodiscard]] std::string readOnce(int handle)
{
    auto const stream = makeHandleStream(StreamHandles { .input = handle, .output = handle });
    auto buffer = std::array<char, 64> {};
    auto const read = stream->read(std::as_writable_bytes(std::span { buffer }));
    REQUIRE(read.has_value());
    return std::string { buffer.data(), *read };
}

/// The access mode of @p handle and the flags that a program sets by F_SETFL. The rest of the word is the
/// kernel's: macOS notes there that a descriptor was written to (XNU's FWASWRITTEN, 0x10000).
[[nodiscard]] int flagsOf(int handle)
{
    auto const all = ::fcntl(handle, F_GETFL);
    REQUIRE(all != -1);
    return all & (O_ACCMODE | O_NONBLOCK | O_APPEND);
}

} // namespace

TEST_CASE("HandleStream.leavesTheParentsFlagsAlone")
{
    auto const kind = GENERATE(ChannelKind::Pipe, ChannelKind::Socket);
    auto const channel = makeChannel(kind);
    auto const before = std::array { flagsOf(channel.read.get()), flagsOf(channel.write.get()) };
    auto const stream =
        makeHandleStream(StreamHandles { .input = channel.read.get(), .output = channel.write.get() });
    // To itself, over the one channel.
    REQUIRE(stream->write(std::as_bytes(std::span { std::string_view { "ping" } })).has_value());
    CHECK(readOnce(channel.read.get()) == "ping");
    stream->close();
    CHECK(flagsOf(channel.read.get()) == before[0]);
    CHECK(flagsOf(channel.write.get()) == before[1]);
}

TEST_CASE("HandleStream.takesDescriptorsTheParentMadeNonBlocking")
{
    auto const channel = makeChannel(ChannelKind::Pipe);
    for (auto const handle: { channel.read.get(), channel.write.get() })
        REQUIRE(::fcntl(handle, F_SETFL, ::fcntl(handle, F_GETFL) | O_NONBLOCK) == 0);
    auto const stream =
        makeHandleStream(StreamHandles { .input = channel.read.get(), .output = channel.write.get() });
    REQUIRE(stream->write(std::as_bytes(std::span { std::string_view { "ping" } })).has_value());
    CHECK(readOnce(channel.read.get()) == "ping");
}

TEST_CASE("HandleStream.readsAFileToItsEnd")
{
    // Input redirected from a file: it is always ready, and has an end.
    auto const file = OwnedHandle { ::open(ISOLINE_SOURCE_DIR "/LICENSE", O_RDONLY | O_CLOEXEC) };
    REQUIRE(file.get() >= 0);
    auto const stream = makeHandleStream(StreamHandles { .input = file.get(), .output = file.get() });
    auto text = std::string {};
    auto buffer = std::array<char, 4> {};
    auto read = stream->read(std::as_writable_bytes(std::span { buffer }));
    while (read.has_value())
    {
        text.append(buffer.data(), *read);
        read = stream->read(std::as_writable_bytes(std::span { buffer }));
    }
    CHECK(read.error() == StreamError::Closed);
    CHECK(text.contains("Apache License"));
}

TEST_CASE("HandleStream.aDescriptorThatIsNotOpenFails")
{
    auto channel = makeChannel(ChannelKind::Pipe);
    // Closed after the stream was made, whose own descriptors would take its number.
    auto const stream =
        makeHandleStream(StreamHandles { .input = channel.read.get(), .output = channel.write.get() });
    channel.read.reset();
    auto byte = std::array<std::byte, 1> {};
    auto const read = stream->read(byte);
    REQUIRE_FALSE(read.has_value());
    CHECK(read.error() == StreamError::Failed);
}

TEST_CASE("HandleStream.whatTheSystemRefusesFails")
{
    // A directory is ready to be read, and cannot be.
    auto const directory = OwnedHandle { ::open(ISOLINE_SOURCE_DIR, O_RDONLY | O_DIRECTORY | O_CLOEXEC) };
    REQUIRE(directory.get() >= 0);
    auto const stream =
        makeHandleStream(StreamHandles { .input = directory.get(), .output = directory.get() });
    auto byte = std::array<std::byte, 1> {};
    auto const read = stream->read(byte);
    REQUIRE_FALSE(read.has_value());
    CHECK(read.error() == StreamError::Failed);
    // Opened for reading alone.
    auto const written = stream->write(byte);
    REQUIRE_FALSE(written.has_value());
    CHECK(written.error() == StreamError::Failed);
}

namespace
{

/// A raw terminal: what goes into its device comes out of its other side as it is.
[[nodiscard]] Channel makeTerminalChannel()
{
    auto other = OwnedHandle { ::posix_openpt(O_RDWR | O_NOCTTY) };
    REQUIRE(other.get() >= 0);
    REQUIRE(::grantpt(other.get()) == 0);
    REQUIRE(::unlockpt(other.get()) == 0);
    auto name = std::array<char, 128> {};
    REQUIRE(::ptsname_r(other.get(), name.data(), name.size()) == 0);
    auto device = OwnedHandle { ::open(name.data(), O_RDWR | O_NOCTTY) };
    REQUIRE(device.get() >= 0);
    auto settings = termios {};
    REQUIRE(::tcgetattr(device.get(), &settings) == 0);
    ::cfmakeraw(&settings);
    REQUIRE(::tcsetattr(device.get(), TCSANOW, &settings) == 0);
    return Channel { .read = std::move(other), .write = std::move(device) };
}

/// Has every read and write of @p handle return at once.
void makeNonBlocking(int handle)
{
    REQUIRE(::fcntl(handle, F_SETFL, ::fcntl(handle, F_GETFL) | O_NONBLOCK) == 0);
}

/// Does nothing: a signal with this handler interrupts a call and no more.
void onSignal(int /*signal*/)
{
}

} // namespace

TEST_CASE("HandleStream.aWriteTakenInPartGoesOnWhereItStopped")
{
    // A terminal is ready with little room, and a non-blocking one then takes a part of what it is given.
    auto channel = makeTerminalChannel();
    makeNonBlocking(channel.write.get());
    auto const stream =
        makeHandleStream(StreamHandles { .input = channel.read.get(), .output = channel.write.get() });
    auto const begun = stream->write(std::as_bytes(std::span { std::string_view { "?" } }));
    if (!begun && begun.error() == StreamError::Failed)
        SKIP("poll() takes no terminal on this system");
    auto text = std::string(std::size_t { 1 } << 18U, '\0');
    std::ranges::generate(text, [next = 0U]() mutable { return static_cast<char>(next++ % 251U); });
    auto client = std::async(std::launch::async, [&] {
        auto received = std::string {};
        auto piece = std::array<char, 777> {};
        while (received.size() < text.size() + 1)
        {
            auto const count = ::read(channel.read.get(), piece.data(), piece.size());
            if (count <= 0)
                break;
            received.append(piece.data(), static_cast<std::size_t>(count));
        }
        return received;
    });
    CHECK(stream->write(std::as_bytes(std::span { text })).has_value());
    // The device stays open until the client has it all: macOS drops what is unread where the last descriptor
    // of a non-blocking terminal is closed.
    CHECK(client.wait_for(std::chrono::seconds { 60 }) == std::future_status::ready);
    // Ends the client's reading where bytes were lost.
    channel.write.reset();
    CHECK(client.get() == "?" + text);
}

TEST_CASE("HandleStream.aClientThatIsGoneWithAnswersUnread")
{
    // One socket both ways, whose client dies with bytes it did not read: Linux resets the connection.
    auto ends = makeChannel(ChannelKind::Socket);
    auto const stream =
        makeHandleStream(StreamHandles { .input = ends.write.get(), .output = ends.write.get() });
    REQUIRE(stream->write(std::as_bytes(std::span { std::string_view { "answer" } })).has_value());
    ends.read.reset();
    auto byte = std::array<std::byte, 1> {};
    auto const read = stream->read(byte);
    REQUIRE_FALSE(read.has_value());
    CHECK(read.error() == StreamError::Closed);
}

TEST_CASE("HandleStream.whatAFailedCallMeans")
{
    using isoline::cli::streamErrorAfter;
    for (auto const again: { EINTR, EAGAIN, EWOULDBLOCK })
        CHECK_FALSE(streamErrorAfter(again).has_value());
    for (auto const gone: { EPIPE, ECONNRESET })
        CHECK(streamErrorAfter(gone) == StreamError::Closed);
    for (auto const other: { EBADF, EIO, EISDIR, EINVAL })
        CHECK(streamErrorAfter(other) == StreamError::Failed);
}

TEST_CASE("HandleStream.bytesSomebodyElseTookAreWaitedForAgain")
{
    // Two readers of one non-blocking pipe: both are told of a byte, and now and then one finds it gone. What
    // that means is held by the case above; this one shows that no byte is lost and no reader ends.
    auto channel = makeChannel(ChannelKind::Pipe);
    makeNonBlocking(channel.read.get());
    // The readers get the number, not its owner: the case closes the other end while they run.
    auto const readAll = [input = channel.read.get()] {
        auto const stream = makeHandleStream(StreamHandles { .input = input, .output = input });
        auto byte = std::array<std::byte, 1> {};
        auto count = std::size_t { 0 };
        auto read = stream->read(byte);
        for (; read.has_value(); read = stream->read(byte))
            count += *read;
        return std::pair { count, read.error() };
    };
    auto first = std::async(std::launch::async, readAll);
    auto second = std::async(std::launch::async, readAll);
    constexpr auto Bytes = 2000;
    for ([[maybe_unused]] auto const index: std::views::iota(0, Bytes))
    {
        REQUIRE(::write(channel.write.get(), "x", 1) == 1);
        std::this_thread::yield();
    }
    channel.write.reset();
    auto const [firstCount, firstEnd] = first.get();
    auto const [secondCount, secondEnd] = second.get();
    CHECK(firstEnd == StreamError::Closed);
    CHECK(secondEnd == StreamError::Closed);
    CHECK(firstCount + secondCount == Bytes);
}

TEST_CASE("HandleStream.aSignalDoesNotEndAWait")
{
    using SignalAction = struct sigaction;
    auto action = SignalAction {};
    auto previous = SignalAction {};
    action.sa_handler = &onSignal;
    REQUIRE(::sigaction(SIGUSR1, &action, &previous) == 0);
    auto const channel = makeChannel(ChannelKind::Pipe);
    auto const stream =
        makeHandleStream(StreamHandles { .input = channel.read.get(), .output = channel.write.get() });
    auto reader = std::promise<pthread_t> {};
    auto reading = std::async(std::launch::async, [&] {
        reader.set_value(::pthread_self());
        auto byte = std::array<std::byte, 1> {};
        return stream->read(byte);
    });
    auto const thread = reader.get_future().get();
    for ([[maybe_unused]] auto const round: std::views::iota(0, 20))
    {
        CHECK(::pthread_kill(thread, SIGUSR1) == 0);
        std::this_thread::sleep_for(std::chrono::milliseconds { 2 });
    }
    REQUIRE(::write(channel.write.get(), "x", 1) == 1);
    CHECK(reading.get() == 1);
    CHECK(::sigaction(SIGUSR1, &previous, nullptr) == 0);
}
