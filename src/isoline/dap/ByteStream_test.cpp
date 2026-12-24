// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <expected>
#include <span>
#include <string_view>

#include <isoline/dap/ByteStream.hpp>
#include <isoline/dap/testing/MemoryStream.hpp>
#include <isoline/testing/JoiningThread.hpp>

using isoline::dap::IByteStream;
using isoline::dap::StreamError;
using isoline::dap::testing::MemoryStream;
using isoline::testing::JoiningThread;

TEST_CASE("dap.ByteStream: the stream in memory gives what was sent, in pieces, and then its end", "[dap]")
{
    auto memory = MemoryStream {};
    IByteStream& stream = memory;
    auto buffer = std::array<std::byte, 4> {};
    memory.send("hello");
    memory.finish();
    CHECK(stream.read(buffer) == 4);
    CHECK(stream.read(buffer) == 1);
    CHECK(stream.read(buffer) == std::unexpected { StreamError::Closed });

    CHECK(stream.write(std::as_bytes(std::span { std::string_view { "answer" } })).has_value());
    CHECK(memory.takeWritten() == "answer");
}

TEST_CASE("dap.ByteStream: closing the stream in memory ends a read that waits, and what comes later",
          "[dap]")
{
    auto stream = MemoryStream {};
    auto result = std::expected<std::size_t, StreamError> {};
    auto reader = JoiningThread { [&] {
        auto buffer = std::array<std::byte, 4> {};
        result = stream.read(buffer);
    } };
    stream.close();
    reader.join();
    CHECK(result == std::unexpected { StreamError::Closed });
    CHECK(stream.write({}) == std::unexpected { StreamError::Closed });
}
