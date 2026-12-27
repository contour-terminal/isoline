// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <expected>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/dap/ByteStream.hpp>
#include <isoline/dap/Framing.hpp>
#include <isoline/dap/Limits.hpp>
#include <isoline/dap/testing/MemoryStream.hpp>

using isoline::dap::FramingError;
using isoline::dap::IByteStream;
using isoline::dap::Limits;
using isoline::dap::messageOf;
using isoline::dap::MessageReader;
using isoline::dap::MessageWriter;
using isoline::dap::StreamError;
using isoline::dap::testing::MemoryStream;

namespace
{

/// A stream that gives one byte a read, and then fails.
class DrippingStream final: public IByteStream
{
  public:
    explicit DrippingStream(std::string text): _text { std::move(text) } {}

    [[nodiscard]] std::expected<std::size_t, StreamError> read(std::span<std::byte> into) override
    {
        if (_position == _text.size())
            return std::unexpected { StreamError::Failed };
        into.front() = static_cast<std::byte>(_text[_position++]);
        return 1;
    }

    [[nodiscard]] std::expected<void, StreamError> write(std::span<std::byte const> /*from*/) override
    {
        return std::unexpected { StreamError::Failed };
    }

    void close() noexcept override {}

  private:
    std::string _text;
    std::size_t _position = 0;
};

/// What reading a text gives: its messages, and why it ended.
struct ReadCase
{
    std::string_view name;
    std::string text;
    std::vector<std::string> messages;
    FramingError end;
};

/// Limits a test reaches with little text.
constexpr auto SmallLimits = Limits { .headerBytes = 64, .headerFields = 3, .messageBytes = 10 };

std::vector<ReadCase> readCases()
{
    return {
        { "nothing", "", {}, FramingError::Closed },
        { "one", "Content-Length: 2\r\n\r\n{}", { "{}" }, FramingError::Closed },
        { "two in one read",
          "Content-Length: 2\r\n\r\n{}Content-Length: 3\r\n\r\n[1]",
          { "{}", "[1]" },
          FramingError::Closed },
        { "an empty message", "Content-Length: 0\r\n\r\n", { "" }, FramingError::Closed },
        { "either case, and blanks", "CONTENT-length:\t 2 \r\n\r\n{}", { "{}" }, FramingError::Closed },
        { "other fields", "A: b\r\nContent-Length: 2\r\nC: d\r\n\r\n{}", { "{}" }, FramingError::Closed },
        { "as many bytes as may be",
          "Content-Length: 10\r\n\r\n0123456789",
          { "0123456789" },
          FramingError::Closed },
        { "a header as long as may be",
          std::format("Content-Length: 2\r\nA: {}\r\n\r\n{{}}", std::string(38, 'x')),
          { "{}" },
          FramingError::Closed },
        { "cut off in the header", "Content-Le", {}, FramingError::CutOff },
        { "cut off in the message", "Content-Length: 3\r\n\r\n{}", {}, FramingError::CutOff },
        { "a header one byte too long",
          std::format("Content-Length: 2\r\nA: {}\r\n\r\n{{}}", std::string(39, 'x')),
          {},
          FramingError::HeaderTooLong },
        { "a header without an end", std::string(1'000, 'x'), {}, FramingError::HeaderTooLong },
        { "too many fields",
          "A: 1\r\nB: 2\r\nC: 3\r\nContent-Length: 2\r\n\r\n{}",
          {},
          FramingError::TooManyFields },
        { "a line without a colon", "Content-Length 2\r\n\r\n{}", {}, FramingError::BadField },
        { "a field without a name", ": 2\r\n\r\n{}", {}, FramingError::BadField },
        { "a header without a field", "\r\n\r\n{}", {}, FramingError::NoLength },
        { "no length", "Content-Type: x\r\n\r\n{}", {}, FramingError::NoLength },
        { "two lengths",
          "Content-Length: 2\r\nContent-Length: 2\r\n\r\n{}",
          {},
          FramingError::RepeatedLength },
        { "an empty length", "Content-Length: \r\n\r\n{}", {}, FramingError::BadLength },
        { "a negative length", "Content-Length: -2\r\n\r\n{}", {}, FramingError::BadLength },
        { "a length with text behind it", "Content-Length: 2x\r\n\r\n{}", {}, FramingError::BadLength },
        { "a byte too much", "Content-Length: 11\r\n\r\n0123456789x", {}, FramingError::MessageTooLarge },
        { "a length beyond 64 bits",
          "Content-Length: 99999999999999999999999\r\n\r\n{}",
          {},
          FramingError::MessageTooLarge },
        { "a good one before a bad one",
          "Content-Length: 2\r\n\r\n{}junk\r\n\r\n",
          { "{}" },
          FramingError::BadField },
    };
}

} // namespace

TEST_CASE("dap.Framing: messages are cut out of the stream, and what is no message ends it", "[dap]")
{
    for (auto const& row: readCases())
    {
        INFO(row.name);
        auto stream = MemoryStream {};
        stream.send(row.text);
        stream.finish();
        auto reader = MessageReader { stream, SmallLimits };
        for (auto const& message: row.messages)
            CHECK(reader.next() == message);
        CHECK(reader.next() == std::unexpected { row.end });
    }
}

TEST_CASE("dap.Framing: a message may come in pieces of any size, and a failed read is told", "[dap]")
{
    auto stream = DrippingStream { "Content-Length: 2\r\n\r\n{}Content-Length: 4\r\n\r\n[12]Conte" };
    auto reader = MessageReader { stream, Limits {} };
    CHECK(reader.next() == "{}");
    CHECK(reader.next() == "[12]");
    CHECK(reader.next() == std::unexpected { FramingError::Failed });
}

TEST_CASE("dap.Framing: the limits by default are those of the design", "[dap]")
{
    auto const limits = Limits {};
    CHECK(limits.headerBytes == 256);
    CHECK(limits.headerFields == 8);
    CHECK(limits.messageBytes == 4'194'304);
    CHECK(jsonLimits(limits).maxDepth == 64);
    CHECK(jsonLimits(limits).maxValues == 100'000);
    CHECK(jsonLimits(limits).maxBytes == 4'194'304);
    CHECK(limits.requestsWaiting == 256);
    CHECK(limits.waitingForPark == 64);
    CHECK(limits.outputWaiting == 1'048'576);
    CHECK(limits.outputEventBytes == 65'536);
}

TEST_CASE("dap.Framing: messages are written numbered, and a reader reads them back", "[dap]")
{
    auto stream = MemoryStream {};
    auto writer = MessageWriter { stream };
    CHECK(writer.write({ { "type", "event" } }).has_value());
    CHECK(writer.write({ { "type", "response" } }).has_value());
    auto const written = stream.takeWritten();
    CHECK(written
          == "Content-Length: 24\r\n\r\n{\"type\":\"event\",\"seq\":1}"
             "Content-Length: 27\r\n\r\n{\"type\":\"response\",\"seq\":2}");
    stream.send(written);
    auto reader = MessageReader { stream, Limits {} };
    CHECK(reader.next() == R"({"type":"event","seq":1})");

    stream.close();
    CHECK(writer.write({}) == std::unexpected { StreamError::Closed });
    CHECK(messageOf(FramingError::NoLength) == "a message's header has no Content-Length");
}
