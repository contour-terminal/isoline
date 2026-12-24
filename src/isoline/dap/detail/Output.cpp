// SPDX-License-Identifier: Apache-2.0
#include <isoline/dap/detail/Output.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <iterator>
#include <ranges>
#include <string>
#include <utility>

namespace isoline::dap::detail
{

namespace
{
    /// The bytes a character of UTF-8 can begin with, by their highest bits.
    struct LeadByte
    {
        uint8_t mask;       ///< The bits that tell it,
        uint8_t bits;       ///< and what they are.
        std::size_t length; ///< The bytes of the character.
    };

    constexpr auto LeadBytes = std::to_array<LeadByte>({
        { .mask = 0b1110'0000, .bits = 0b1100'0000, .length = 2 },
        { .mask = 0b1111'0000, .bits = 0b1110'0000, .length = 3 },
        { .mask = 0b1111'1000, .bits = 0b1111'0000, .length = 4 },
    });

    constexpr auto LongestCharacter = std::size_t { 4 };

    constexpr bool isContinuation(char byte) noexcept
    {
        return (static_cast<uint8_t>(byte) & 0b1100'0000) == 0b1000'0000;
    }

    constexpr bool isControl(char character) noexcept
    {
        return static_cast<unsigned char>(character) < 0x20 || character == 0x7F;
    }
} // namespace

std::size_t endOfCharacters(std::string_view text) noexcept
{
    auto const last = text.substr(text.size() - std::min(text.size(), LongestCharacter - 1));
    auto const continuations =
        std::ranges::distance(last | std::views::reverse | std::views::take_while(isContinuation));
    auto const tail = static_cast<std::size_t>(continuations) + 1;
    if (tail > last.size())
        return text.size();
    auto const lead = static_cast<uint8_t>(text[text.size() - tail]);
    auto const row = std::ranges::find_if(
        LeadBytes, [&](LeadByte const& each) { return (lead & each.mask) == each.bits; });
    return row != LeadBytes.end() && row->length > tail ? text.size() - tail : text.size();
}

OutputQueue::OutputQueue(Limits const& limits) noexcept:
    _mostWaiting { std::max(limits.outputWaiting, std::size_t { 1 }) },
    _partSize { std::max(limits.outputEventBytes, LongestCharacter) }
{
}

Room OutputQueue::write(OutputCategory category, std::string_view bytes)
{
    if (_reader == Reader::Gone)
        return Room::More;
    auto& unfinished = _unfinished[static_cast<std::size_t>(category)];
    unfinished += bytes;
    auto const whole = endOfCharacters(unfinished);
    if (whole != 0)
    {
        if (_parts.empty() || _parts.back().category != category)
            _parts.push_back({ .category = category });
        _parts.back().text.append(unfinished, 0, whole);
        unfinished.erase(0, whole);
        _size += whole;
    }
    if (!isFull())
        return Room::More;
    _owed = Owed::Call;
    return Room::Full;
}

std::optional<OutputPart> OutputQueue::take()
{
    if (_parts.empty())
        return std::nullopt;
    auto& front = _parts.front();
    if (front.text.size() <= _partSize)
    {
        auto part = std::move(front);
        _parts.pop_front();
        _size -= part.text.size();
        return part;
    }
    auto const size = endOfCharacters(std::string_view { front.text }.substr(0, _partSize));
    auto part = OutputPart { .category = front.category, .text = front.text.substr(0, size) };
    front.text.erase(0, size);
    _size -= size;
    return part;
}

std::vector<OutputPart> OutputQueue::takeAll()
{
    auto parts = std::vector<OutputPart> {};
    while (auto part = take())
        parts.push_back(*std::move(part));
    return parts;
}

std::vector<OutputPart> OutputQueue::takeRest()
{
    auto parts = takeAll();
    for (auto const& row: OutputCategoryTable)
        if (auto& unfinished = _unfinished[static_cast<std::size_t>(row.category)]; !unfinished.empty())
            parts.push_back({ .category = row.category, .text = std::exchange(unfinished, {}) });
    return parts;
}

void OutputQueue::drop()
{
    _reader = Reader::Gone;
    _parts.clear();
    _unfinished = {};
    _size = 0;
}

bool OutputQueue::takeOwedCall() noexcept
{
    if (_owed == Owed::Nothing || isFull())
        return false;
    _owed = Owed::Nothing;
    return true;
}

std::string shownName(std::string_view name, std::size_t most)
{
    auto shown = std::string { name.substr(0, endOfCharacters(name.substr(0, most))) };
    std::ranges::replace_if(shown, isControl, '?');
    if (shown.size() < name.size())
        shown += "...";
    return shown;
}

} // namespace isoline::dap::detail
