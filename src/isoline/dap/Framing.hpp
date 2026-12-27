// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>

#include <isoline/dap/ByteStream.hpp>
#include <isoline/dap/Limits.hpp>
#include <isoline/json/Value.hpp>
#include <isoline/meta/EnumRows.hpp>

namespace isoline::dap
{

/// Why no further message can be read from a stream. After any of them nothing tells where a message begins.
///
/// The enumerators are the rows of FramingErrorTable, in the same order.
enum class FramingError : uint8_t
{
    Closed,
    Failed,
    CutOff,
    HeaderTooLong,
    TooManyFields,
    BadField,
    NoLength,
    RepeatedLength,
    BadLength,
    MessageTooLarge,
};

/// The last FramingError enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastFramingError = FramingError::MessageTooLarge;

/// One row of FramingErrorTable: an error and what to tell a person about it.
struct FramingErrorRow
{
    FramingError error;       ///< The error this row describes; equal to the row's index.
    std::string_view message; ///< What is wrong.
};

/// Every framing error, one row per FramingError enumerator, in enumerator order.
inline constexpr auto FramingErrorTable = std::to_array<FramingErrorRow>({
    { .error = FramingError::Closed, .message = "the stream is at its end" },
    { .error = FramingError::Failed, .message = "reading the stream failed" },
    { .error = FramingError::CutOff, .message = "the stream ends within a message" },
    { .error = FramingError::HeaderTooLong, .message = "a message's header is too long" },
    { .error = FramingError::TooManyFields, .message = "a message's header has too many fields" },
    { .error = FramingError::BadField, .message = "a line of a message's header is no field" },
    { .error = FramingError::NoLength, .message = "a message's header has no Content-Length" },
    { .error = FramingError::RepeatedLength, .message = "a message's header has two Content-Length fields" },
    { .error = FramingError::BadLength, .message = "a message's Content-Length is no number" },
    { .error = FramingError::MessageTooLarge, .message = "a message is too large" },
});

static_assert(meta::rowsAtEnumeratorIndex<LastFramingError>(FramingErrorTable, &FramingErrorRow::error),
              "FramingErrorTable must hold one row per FramingError, at the index of its enumerator");

/// What to tell a person about @p error.
/// @param error The error.
/// @return Its row's message.
[[nodiscard]] constexpr std::string_view messageOf(FramingError error) noexcept
{
    return FramingErrorTable[static_cast<std::size_t>(error)].message;
}

/// Reads messages from a stream: a header of fields, one of which is `Content-Length`, an empty line, and as
/// many bytes. One thread uses it.
class MessageReader
{
  public:
    /// @param stream Where it reads; must outlive it.
    /// @param limits What a message may cost.
    MessageReader(IByteStream& stream, Limits const& limits);

    /// Waits for the next message.
    /// @return Its bytes, which are meant to be JSON; or why there is none. It is not called again after
    /// that.
    [[nodiscard]] std::expected<std::string, FramingError> next();

  private:
    /// Reads until the header's end is among the bytes read.
    /// @return The header without the empty line that ends it.
    [[nodiscard]] std::expected<std::string, FramingError> readHeader();

    /// Appends what one read gives to _received.
    [[nodiscard]] std::expected<void, FramingError> receive();

    IByteStream* _stream;  ///< Where it reads.
    Limits _limits;        ///< What a message may cost.
    std::string _received; ///< Read from the stream and in no message yet.
};

/// Writes messages to a stream, numbered in their order. One thread uses it.
class MessageWriter
{
  public:
    /// @param stream Where it writes; must outlive it.
    explicit MessageWriter(IByteStream& stream) noexcept: _stream { &stream } {}

    /// Writes a message, with the next number as its member `seq`.
    /// @param message The message, which has no `seq`.
    /// @return Nothing; or why it was not written whole.
    [[nodiscard]] std::expected<void, StreamError> write(json::Object message);

  private:
    IByteStream* _stream; ///< Where it writes.
    int64_t _written = 0; ///< The number of the last message.
};

} // namespace isoline::dap
