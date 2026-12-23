// SPDX-License-Identifier: Apache-2.0
#include <isoline/json/detail/Characters.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

namespace isoline::json::detail
{

namespace
{
    /// @p byte in each byte of a word.
    constexpr uint64_t repeated(uint8_t byte) noexcept
    {
        return uint64_t { byte } * 0x0101'0101'0101'0101U;
    }

    /// Whether a byte of @p word may be one endOfPlainText() stops at. A subtraction borrows from the byte
    /// above, so a plain byte above such a one may be taken for one, but none is ever missed.
    constexpr bool mayHoldSpecial(uint64_t word) noexcept
    {
        auto const belowSpace = word - repeated(0x20);
        auto const quote = (word ^ repeated('"')) - repeated(1);
        auto const backslash = (word ^ repeated('\\')) - repeated(1);
        return ((belowSpace | quote | backslash | word) & repeated(0b1000'0000)) != 0;
    }

    /// Whether endOfPlainText() stops at @p character.
    constexpr bool isSpecial(char character) noexcept
    {
        auto const byte = static_cast<uint8_t>(character);
        return byte < 0x20 || byte >= 0x80 || character == '"' || character == '\\';
    }

    /// The sequences of one range of first bytes (Unicode, table 3-7): only the second byte's range differs
    /// from that of every other continuation byte.
    struct SequenceRow
    {
        uint8_t firstLow;   ///< The lowest first byte.
        uint8_t firstHigh;  ///< The highest first byte.
        uint8_t secondLow;  ///< The lowest second byte.
        uint8_t secondHigh; ///< The highest second byte.
        std::size_t length; ///< The sequence's bytes.
    };

    /// Every well-formed sequence but ASCII's.
    constexpr auto SequenceRows = std::to_array<SequenceRow>({
        { .firstLow = 0xC2, .firstHigh = 0xDF, .secondLow = 0x80, .secondHigh = 0xBF, .length = 2 },
        { .firstLow = 0xE0, .firstHigh = 0xE0, .secondLow = 0xA0, .secondHigh = 0xBF, .length = 3 },
        { .firstLow = 0xE1, .firstHigh = 0xEC, .secondLow = 0x80, .secondHigh = 0xBF, .length = 3 },
        { .firstLow = 0xED, .firstHigh = 0xED, .secondLow = 0x80, .secondHigh = 0x9F, .length = 3 },
        { .firstLow = 0xEE, .firstHigh = 0xEF, .secondLow = 0x80, .secondHigh = 0xBF, .length = 3 },
        { .firstLow = 0xF0, .firstHigh = 0xF0, .secondLow = 0x90, .secondHigh = 0xBF, .length = 4 },
        { .firstLow = 0xF1, .firstHigh = 0xF3, .secondLow = 0x80, .secondHigh = 0xBF, .length = 4 },
        { .firstLow = 0xF4, .firstHigh = 0xF4, .secondLow = 0x80, .secondHigh = 0x8F, .length = 4 },
    });
} // namespace

std::size_t endOfPlainText(std::string_view text, std::size_t position) noexcept
{
    while (text.size() - position >= sizeof(uint64_t))
    {
        auto word = uint64_t { 0 };
        std::memcpy(&word, text.data() + position, sizeof(word));
        if (mayHoldSpecial(word))
            break;
        position += sizeof(word);
    }
    while (position < text.size() && !isSpecial(text[position]))
        ++position;
    return position;
}

std::size_t sequenceLength(std::string_view text) noexcept
{
    auto const first = static_cast<uint8_t>(text.front());
    auto const row = std::ranges::find_if(SequenceRows, [first](SequenceRow const& candidate) {
        return first >= candidate.firstLow && first <= candidate.firstHigh;
    });
    if (row == SequenceRows.end() || text.size() < row->length)
        return 0;
    auto const second = static_cast<uint8_t>(text[1]);
    if (second < row->secondLow || second > row->secondHigh)
        return 0;
    auto const isContinuation = [](char character) {
        return (static_cast<uint8_t>(character) & 0b1100'0000U) == 0b1000'0000U;
    };
    return std::ranges::all_of(text.substr(2, row->length - 2), isContinuation) ? row->length : 0;
}

} // namespace isoline::json::detail
