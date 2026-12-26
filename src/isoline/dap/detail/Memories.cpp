// SPDX-License-Identifier: Apache-2.0
#include <isoline/dap/detail/Memories.hpp>

#include <core/Base64.hpp>

#include <algorithm>
#include <format>
#include <span>
#include <string_view>
#include <utility>

namespace isoline::dap::detail
{

namespace
{
    std::unexpected<RequestError> refused(std::string detail)
    {
        return std::unexpected { RequestError { .code = RequestErrorCode::BadValue,
                                                .detail = std::move(detail) } };
    }

    /// The bytes of a text in base64, with its padding or without.
    /// @return They; nothing where it is no such text. The decoder itself stops at what it does not know.
    std::optional<std::string> decoded(std::string_view text)
    {
        auto const withoutPadding = [](std::string_view each) {
            return each.substr(0, each.find_last_not_of('=') + 1);
        };
        auto bytes = core::base64::decode(text);
        if (withoutPadding(core::base64::encode(bytes)) != withoutPadding(text))
            return std::nullopt;
        return bytes;
    }
} // namespace

std::optional<std::string> Memories::referenceTo(uint32_t instance, uint32_t index, uint64_t address)
{
    auto const memory = Memory { .instance = instance, .index = index };
    auto const found = std::ranges::find(_memories, memory);
    auto const number = static_cast<std::size_t>(found - _memories.begin());
    if (found == _memories.end())
    {
        if (number >= DataAddress::MostMemories)
            return std::nullopt;
        _memories.push_back(memory);
    }
    return dap::referenceTo(DataAddress { .memory = static_cast<uint32_t>(number), .address = address });
}

std::expected<Memories::Range, RequestError> Memories::rangeOf(debug::PausedGuest& guest,
                                                               json::Value const& arguments) const
{
    auto const reference = arguments["memoryReference"].asString().value_or("");
    auto const base = dataAddressOf(reference);
    if (!base.has_value() || base->memory >= _memories.size())
        return refused(std::format("`{}` is no address of the program's memory", reference));
    auto const offset = arguments["offset"].asInteger().value_or(0);
    // An offset beyond any address is out of either end, and its sum could not be told.
    constexpr auto Most = int64_t { DataAddress::MostAddresses };
    auto const address = static_cast<int64_t>(base->address) + std::clamp(offset, -Most, Most);
    if (address < 0 || address >= Most)
        return refused(std::format("there is no address {} bytes from `{}`", offset, reference));
    auto const memory = _memories[base->memory];
    auto const size = guest.memorySize(memory.instance, memory.index);
    if (!size.has_value())
        return refused("the memory is gone");
    auto const first = static_cast<uint64_t>(address);
    return Range { .memory = memory,
                   .first = { .memory = base->memory, .address = first },
                   .available = *size - std::min(first, *size) };
}

std::expected<json::Value, RequestError> Memories::read(debug::PausedGuest& guest,
                                                        json::Value const& arguments) const
{
    auto const count = arguments["count"].asUnsigned();
    if (!count.has_value() || *count > _mostBytes)
        return refused(std::format("the `count` is to be from 0 to {}", _mostBytes));
    auto const range = rangeOf(guest, arguments);
    if (!range.has_value())
        return std::unexpected { range.error() };
    auto bytes = std::string(static_cast<std::size_t>(std::min(*count, range->available)), '\0');
    auto const read = guest.readMemory(range->memory.instance,
                                       range->memory.index,
                                       range->first.address,
                                       std::as_writable_bytes(std::span { bytes }));
    if (!read.has_value())
        return refused("the memory cannot be read"); // uncovered(within-the-memory)
    auto body = json::Object { { "address", dap::referenceTo(range->first).value_or("") } };
    if (!bytes.empty())
        body.set("data", core::base64::encode(bytes));
    if (auto const missing = *count - bytes.size(); missing != 0)
        body.set("unreadableBytes", missing);
    return json::Value { std::move(body) };
}

std::expected<MemoryWrite, RequestError> Memories::write(debug::PausedGuest& guest,
                                                         json::Value const& arguments) const
{
    auto const bytes = decoded(arguments["data"].asString().value_or(""));
    if (!bytes.has_value())
        return refused("the `data` is no text in base64");
    auto const range = rangeOf(guest, arguments);
    if (!range.has_value())
        return std::unexpected { range.error() };
    auto const isPartAllowed = arguments["allowPartial"].isTrue();
    auto const count = static_cast<std::size_t>(std::min(uint64_t { bytes->size() }, range->available));
    if (count != bytes->size() && (!isPartAllowed || count == 0))
        return refused(std::format(
            "the memory has {} of these {} bytes, and nothing was written", count, bytes->size()));
    auto const written = guest.writeMemory(range->memory.instance,
                                           range->memory.index,
                                           range->first.address,
                                           std::as_bytes(std::span { *bytes }.first(count)));
    if (!written.has_value())
        return refused("the memory cannot be written"); // uncovered(within-the-memory)
    auto result = MemoryWrite { .changed = count != 0 ? Changed::Yes : Changed::No };
    if (isPartAllowed)
        result.body = json::Object { { "offset", 0 }, { "bytesWritten", count } };
    return result;
}

} // namespace isoline::dap::detail
