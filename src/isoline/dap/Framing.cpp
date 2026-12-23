// SPDX-License-Identifier: Apache-2.0
#include <isoline/dap/Framing.hpp>

#include <core/Assert.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <expected>
#include <format>
#include <iterator>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include <isoline/json/Writer.hpp>

namespace isoline::dap
{

namespace
{
    constexpr auto LineEnd = std::string_view { "\r\n" };
    constexpr auto HeaderEnd = std::string_view { "\r\n\r\n" };
    constexpr auto LengthField = std::string_view { "content-length" };

    /// How much one read asks for.
    constexpr auto ReadSize = std::size_t { 16 } << 10U;

    constexpr bool isBlank(char character) noexcept
    {
        return character == ' ' || character == '\t';
    }

    std::string_view withoutBlanks(std::string_view text)
    {
        auto const first = std::ranges::find_if_not(text, isBlank);
        auto const kept = std::string_view { first, text.end() };
        auto const blanksAtEnd =
            std::ranges::distance(kept | std::views::reverse | std::views::take_while(isBlank));
        return kept.substr(0, kept.size() - static_cast<std::size_t>(blanksAtEnd));
    }

    /// Whether @p name is the name of the field that gives a message's length, in either case of its letters.
    bool isLengthField(std::string_view name)
    {
        return std::ranges::equal(name, LengthField, {}, [](char character) {
            return character >= 'A' && character <= 'Z' ? static_cast<char>(character - 'A' + 'a')
                                                        : character;
        });
    }

    std::expected<std::size_t, FramingError> parseLength(std::string_view text, std::size_t most)
    {
        auto length = std::size_t { 0 };
        auto const* const end = std::to_address(text.end());
        auto const [last, error] = std::from_chars(std::to_address(text.begin()), end, length);
        if (last != end || (error != std::errc {} && error != std::errc::result_out_of_range))
            return std::unexpected { FramingError::BadLength };
        if (error == std::errc::result_out_of_range || length > most)
            return std::unexpected { FramingError::MessageTooLarge };
        return length;
    }

    /// The length of the message whose header is @p header.
    std::expected<std::size_t, FramingError> lengthOf(std::string_view header, Limits const& limits)
    {
        auto length = std::optional<std::size_t> {};
        auto fields = std::size_t { 0 };
        for (auto const line: std::views::split(header, LineEnd))
        {
            if (++fields > limits.headerFields)
                return std::unexpected { FramingError::TooManyFields };
            auto const field = std::string_view { line };
            auto const colon = field.find(':');
            if (colon == std::string_view::npos || colon == 0)
                return std::unexpected { FramingError::BadField };
            if (!isLengthField(field.substr(0, colon)))
                continue;
            if (length.has_value())
                return std::unexpected { FramingError::RepeatedLength };
            auto const parsed = parseLength(withoutBlanks(field.substr(colon + 1)), limits.messageBytes);
            if (!parsed.has_value())
                return std::unexpected { parsed.error() };
            length = *parsed;
        }
        if (!length.has_value())
            return std::unexpected { FramingError::NoLength };
        return *length;
    }
} // namespace

MessageReader::MessageReader(IByteStream& stream, Limits const& limits):
    _stream { &stream }, _limits { limits }
{
}

std::expected<std::string, FramingError> MessageReader::next()
{
    auto const header = readHeader();
    if (!header.has_value())
        return std::unexpected { header.error() };
    auto const length = lengthOf(*header, _limits);
    if (!length.has_value())
        return std::unexpected { length.error() };
    while (_received.size() < *length)
        if (auto const received = receive(); !received.has_value())
            return std::unexpected { received.error() == FramingError::Closed ? FramingError::CutOff
                                                                              : received.error() };
    auto message = _received.substr(0, *length);
    _received.erase(0, *length);
    return message;
}

std::expected<std::string, FramingError> MessageReader::readHeader()
{
    while (true)
    {
        auto const end = std::string_view { _received }.substr(0, _limits.headerBytes).find(HeaderEnd);
        if (end != std::string_view::npos)
        {
            auto header = _received.substr(0, end);
            _received.erase(0, end + HeaderEnd.size());
            return header;
        }
        if (_received.size() >= _limits.headerBytes)
            return std::unexpected { FramingError::HeaderTooLong };
        if (auto const received = receive(); !received.has_value())
            return std::unexpected { received.error() == FramingError::Closed && !_received.empty()
                                         ? FramingError::CutOff
                                         : received.error() };
    }
}

std::expected<void, FramingError> MessageReader::receive()
{
    auto buffer = std::array<std::byte, ReadSize> {};
    auto const count = _stream->read(buffer);
    if (!count.has_value())
        return std::unexpected { count.error() == StreamError::Closed ? FramingError::Closed
                                                                      : FramingError::Failed };
    // A transport that says nothing came would be asked for ever.
    Require(*count != 0 && *count <= buffer.size());
    std::ranges::transform(std::span { buffer }.first(*count),
                           std::back_inserter(_received),
                           [](std::byte byte) { return static_cast<char>(byte); });
    return {};
}

std::expected<void, StreamError> MessageWriter::write(json::Object message)
{
    message.set("seq", ++_written);
    auto const body = json::write(json::Value { std::move(message) });
    auto const frame = std::format("Content-Length: {}\r\n\r\n{}", body.size(), body);
    return _stream->write(std::as_bytes(std::span { frame }));
}

} // namespace isoline::dap
