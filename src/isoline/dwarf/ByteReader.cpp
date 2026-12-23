// SPDX-License-Identifier: Apache-2.0
#include <isoline/dwarf/ByteReader.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <ranges>
#include <span>
#include <string_view>

#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Sections.hpp>

namespace isoline::dwarf
{

namespace
{

    constexpr auto BitsPerByte = 8U;

    /// The payload bits a LEB128 byte carries, below its continuation bit.
    constexpr auto LebPayloadBits = 7U;
    constexpr auto LebPayloadMask = uint8_t { 0b0111'1111 };
    constexpr auto LebContinuationBit = uint8_t { 0b1000'0000 };
    constexpr auto LebSignBit = uint8_t { 0b0100'0000 };

    /// The most bytes a 64-bit LEB128 number takes; the last of them carries a single bit.
    constexpr auto LebMaxBytes = uint64_t { 10 };
    constexpr auto LebLastShift = LebPayloadBits * (static_cast<unsigned>(LebMaxBytes) - 1);

    /// From here on, a length of 4 bytes is not a length.
    constexpr auto FirstReservedLength = uint32_t { 0xffff'fff0 };
    /// The value that a length of 8 bytes follows.
    constexpr auto LongLengthMark = uint32_t { 0xffff'ffff };

    /// The little-endian number in @p bytes, at most 8.
    [[nodiscard]] uint64_t wordOf(std::span<std::byte const> bytes) noexcept
    {
        auto value = uint64_t { 0 };
        for (auto const byte: bytes | std::views::reverse)
            value = (value << BitsPerByte) | std::to_integer<uint64_t>(byte);
        return value;
    }

} // namespace

bool isDeadAddress(uint64_t address, uint8_t addressSize) noexcept
{
    auto const allOnes = addressSize == sizeof(uint32_t) ? uint64_t { 0xffff'ffff } : ~uint64_t { 0 };
    return address == allOnes || address == allOnes - 1;
}

ByteReader::ByteReader(std::span<std::byte const> section,
                       SectionId id,
                       ReadCounters& counters,
                       uint64_t begin,
                       uint64_t end) noexcept:
    _section { section },
    _counters { &counters },
    _position { std::min({ begin, end, uint64_t { section.size() } }) },
    _end { std::min(end, uint64_t { section.size() }) },
    _id { id }
{
}

std::unexpected<Error> ByteReader::failure(ErrorCode code, uint64_t offset) const noexcept
{
    return std::unexpected { Error { .code = code, .section = _id, .offset = offset } };
}

std::span<std::byte const> ByteReader::consume(uint64_t count) noexcept
{
    auto const bytes = _section.subspan(static_cast<std::size_t>(_position), static_cast<std::size_t>(count));
    _position += count;
    (*_counters)[_id] += count;
    return bytes;
}

template <typename Word>
Expected<Word> ByteReader::readFixed()
{
    if (remaining() < sizeof(Word))
        return failure(ErrorCode::Truncated, _position);
    return static_cast<Word>(wordOf(consume(sizeof(Word))));
}

Expected<uint8_t> ByteReader::readU8()
{
    return readFixed<uint8_t>();
}

Expected<uint16_t> ByteReader::readU16()
{
    return readFixed<uint16_t>();
}

Expected<uint32_t> ByteReader::readU32()
{
    return readFixed<uint32_t>();
}

Expected<uint64_t> ByteReader::readU64()
{
    return readFixed<uint64_t>();
}

Expected<uint64_t> ByteReader::readWord(uint8_t size)
{
    if (size == 0 || size > sizeof(uint64_t))
        return failure(ErrorCode::BadForm, _position);
    if (remaining() < size)
        return failure(ErrorCode::Truncated, _position);
    return wordOf(consume(size));
}

Expected<uint64_t> ByteReader::readUleb()
{
    auto value = uint64_t { 0 };
    auto shift = 0U;
    auto const left = static_cast<std::size_t>(std::min(remaining(), LebMaxBytes));
    for (auto const byte: _section.subspan(static_cast<std::size_t>(_position), left))
    {
        auto const bits = std::to_integer<uint8_t>(byte);
        // The tenth byte holds the highest bit alone.
        if (shift == LebLastShift && bits > 1)
            return failure(ErrorCode::BadForm, _position);
        value |= static_cast<uint64_t>(bits & LebPayloadMask) << shift;
        shift += LebPayloadBits;
        if ((bits & LebContinuationBit) == 0)
        {
            static_cast<void>(consume(shift / LebPayloadBits));
            return value;
        }
    }
    return failure(ErrorCode::Truncated, _position);
}

Expected<int64_t> ByteReader::readSleb()
{
    auto value = uint64_t { 0 };
    auto shift = 0U;
    auto const left = static_cast<std::size_t>(std::min(remaining(), LebMaxBytes));
    for (auto const byte: _section.subspan(static_cast<std::size_t>(_position), left))
    {
        auto const bits = std::to_integer<uint8_t>(byte);
        // The tenth byte holds the sign alone, seven times.
        if (shift == LebLastShift && bits != 0 && bits != LebPayloadMask)
            return failure(ErrorCode::BadForm, _position);
        value |= static_cast<uint64_t>(bits & LebPayloadMask) << shift;
        shift += LebPayloadBits;
        if ((bits & LebContinuationBit) == 0)
        {
            if ((bits & LebSignBit) != 0 && shift < sizeof(value) * BitsPerByte)
                value |= ~uint64_t { 0 } << shift;
            static_cast<void>(consume(shift / LebPayloadBits));
            return static_cast<int64_t>(value);
        }
    }
    return failure(ErrorCode::Truncated, _position);
}

Expected<std::span<std::byte const>> ByteReader::readBytes(uint64_t count)
{
    if (remaining() < count)
        return failure(ErrorCode::Truncated, _position);
    return consume(count);
}

Expected<void> ByteReader::skip(uint64_t count)
{
    return readBytes(count).transform([](auto const&) {});
}

Expected<std::string_view> ByteReader::readString(uint64_t longest)
{
    // One byte more than the longest, for its end.
    auto const window = longest < remaining() ? longest + 1 : remaining();
    auto const candidates =
        _section.subspan(static_cast<std::size_t>(_position), static_cast<std::size_t>(window));
    // memchr() and not find(): hostile input may ask for long strings very often.
    auto const* const end =
        candidates.empty()
            ? nullptr
            : static_cast<std::byte const*>(std::memchr(candidates.data(), 0, candidates.size()));
    if (end == nullptr)
        return failure(window < remaining() ? ErrorCode::LimitReached : ErrorCode::Truncated, _position);
    auto const length = static_cast<std::size_t>(end - candidates.data());
    auto const bytes = consume(uint64_t { length } + 1).first(length);
    return std::string_view { reinterpret_cast<char const*>(bytes.data()), bytes.size() };
}

Expected<InitialLength> ByteReader::readInitialLength()
{
    auto ahead = *this;
    auto const start = _position;
    auto const mark = ahead.readU32();
    if (!mark.has_value())
        return std::unexpected { mark.error() };
    if (*mark < FirstReservedLength)
    {
        *this = ahead;
        return InitialLength { .bytes = *mark, .format = OffsetFormat::Bits32 };
    }
    if (*mark != LongLengthMark)
        return failure(ErrorCode::BadForm, start);
    auto const length = ahead.readU64();
    if (!length.has_value())
        return failure(ErrorCode::Truncated, start);
    *this = ahead;
    return InitialLength { .bytes = *length, .format = OffsetFormat::Bits64 };
}

Expected<ByteReader> ByteReader::take(uint64_t count)
{
    if (remaining() < count)
        return failure(ErrorCode::Truncated, _position);
    auto part = *this;
    part._end = _position + count;
    _position += count;
    return part;
}

} // namespace isoline::dwarf
