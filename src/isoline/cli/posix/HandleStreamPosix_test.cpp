// SPDX-License-Identifier: Apache-2.0
// What the transport owes the parent it shares its descriptors with, and the descriptors only POSIX has.
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <array>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>

#include <fcntl.h>
#include <unistd.h>

#include <isoline/cli/HandleStream.hpp>
#include <isoline/cli/testing/ClientChannel.hpp>
#include <isoline/dap/ByteStream.hpp>

using isoline::cli::makeHandleStream;
using isoline::cli::StreamHandles;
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

} // namespace

TEST_CASE("HandleStream.leavesTheParentsFlagsAlone")
{
    auto const kind = GENERATE(ChannelKind::Pipe, ChannelKind::Socket);
    auto const channel = makeChannel(kind);
    auto const before =
        std::array { ::fcntl(channel.read.get(), F_GETFL), ::fcntl(channel.write.get(), F_GETFL) };
    auto const stream =
        makeHandleStream(StreamHandles { .input = channel.read.get(), .output = channel.write.get() });
    // To itself, over the one channel.
    REQUIRE(stream->write(std::as_bytes(std::span { std::string_view { "ping" } })).has_value());
    CHECK(readOnce(channel.read.get()) == "ping");
    stream->close();
    CHECK(::fcntl(channel.read.get(), F_GETFL) == before[0]);
    CHECK(::fcntl(channel.write.get(), F_GETFL) == before[1]);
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
