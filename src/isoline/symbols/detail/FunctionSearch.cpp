// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/FunctionSearch.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/dwarf/Unit.hpp>
#include <isoline/symbols/detail/CodeFunctions.hpp>
#include <isoline/symbols/detail/ReadMeter.hpp>

namespace isoline::symbols::detail
{

namespace
{

    /// Appends a number of @p size bytes, the lowest first.
    void appendWord(std::string& bytes, uint64_t value, std::size_t size)
    {
        for (auto const index: std::views::iota(std::size_t { 0 }, size))
            bytes.push_back(static_cast<char>((value >> (8 * index)) & 0xFF));
    }

    /// Appends a number in its shortest LEB128 form.
    void appendUleb(std::string& bytes, uint64_t value)
    {
        while (value >= 0x80)
        {
            bytes.push_back(static_cast<char>((value & 0x7F) | 0x80));
            value >>= 7U;
        }
        bytes.push_back(static_cast<char>(value));
    }

    /// The first number of an address among those of a unit (.debug_addr); nothing if it has none.
    [[nodiscard]] std::optional<uint64_t> numberOf(uint64_t address,
                                                   dwarf::Unit const& unit,
                                                   ReadMeter const& meter)
    {
        auto number = uint64_t { 0 };
        while (meter.left() > 0)
        {
            auto const each = unit.addressAt(number);
            if (!each.has_value())
                return std::nullopt;
            if (*each == address)
                return number;
            ++number;
        }
        return std::nullopt;
    }

    /// The attributes that a function's entry begins with, as LLVM writes them: DW_FORM_addr, or
    /// DW_FORM_addrx from version 5 on, and DW_FORM_data4.
    [[nodiscard]] std::optional<std::string> beginningOf(uint64_t address,
                                                         uint32_t size,
                                                         dwarf::Unit const& unit,
                                                         ReadMeter const& meter)
    {
        constexpr auto FirstWithNumbers = 5;
        auto bytes = std::string {};
        if (unit.version() < FirstWithNumbers)
            appendWord(bytes, address, unit.addressSize());
        else if (auto const number = numberOf(address, unit, meter))
            appendUleb(bytes, *number);
        else
            return std::nullopt;
        appendWord(bytes, size, sizeof(size));
        return bytes;
    }

} // namespace

std::optional<dwarf::Entry> searchFunction(dwarf::DebugInfo const& info,
                                           dwarf::Unit const& unit,
                                           debug::OffsetRange const& body,
                                           debug::CodeMap const& map,
                                           ReadMeter const& meter)
{
    if (unit.problem().has_value())
        return std::nullopt;
    auto const beginning =
        beginningOf(body.begin - map.codeSectionOffset(), body.end - body.begin, unit, meter);
    if (!beginning.has_value())
        return std::nullopt;

    auto const section = info.sections()[dwarf::SectionId::Info];
    auto const text = std::string_view { reinterpret_cast<char const*>(section.data()),
                                         static_cast<std::size_t>(unit.endOffset()) };
    auto result = std::optional<dwarf::Entry> {};
    auto misses = uint32_t { 0 };
    auto at = text.find(*beginning, static_cast<std::size_t>(unit.offset()));
    while (at != std::string_view::npos && meter.left() > 0)
    {
        // Before it stands the abbreviation's number, whose length the bytes do not tell.
        constexpr auto LongestNumber = uint64_t { 3 };
        auto found = std::optional<dwarf::Entry> {};
        for (auto const length: std::views::iota(uint64_t { 1 }, LongestNumber + 1))
        {
            auto const entry = unit.entryAt(at - std::min<uint64_t>(at, length));
            if (!entry.has_value() || entry->tag() != dwarf::Tag::Subprogram
                || entry->attributes().offset() != at)
                continue;
            auto const code = codeOf(*entry, map);
            if (!code.has_value() || *code != std::vector { body })
                continue;
            if (result.has_value() || found.has_value())
                return std::nullopt;
            found = *entry;
        }
        if (found.has_value())
            result = found;
        // Bytes that hardly stand anywhere else are everywhere here.
        else if (++misses == MostMisses)
            return std::nullopt;
        at = text.find(*beginning, at + 1);
    }
    // A search that was broken off does not know whether there is another one.
    return meter.left() > 0 ? result : std::nullopt;
}

} // namespace isoline::symbols::detail
