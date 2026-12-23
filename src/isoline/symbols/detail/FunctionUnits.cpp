// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/FunctionUnits.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <optional>
#include <ranges>
#include <utility>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Limits.hpp>
#include <isoline/dwarf/Ranges.hpp>
#include <isoline/dwarf/Unit.hpp>
#include <isoline/symbols/detail/ReadMeter.hpp>

namespace isoline::symbols::detail
{

namespace
{

    /// Whether the root of a unit says which code it describes, if only that it has none.
    [[nodiscard]] bool tellsRanges(dwarf::Entry const& root)
    {
        return std::ranges::any_of(std::initializer_list { dwarf::At::Ranges, dwarf::At::HighPc },
                                   [&root](dwarf::At name) {
                                       auto const attribute = root.attribute(name);
                                       return attribute.has_value() && attribute->has_value();
                                   });
    }

    /// The addresses as module offsets, cut off at the largest.
    [[nodiscard]] debug::OffsetRange clipped(dwarf::AddressRange const& range, uint32_t section) noexcept
    {
        auto const last = uint64_t { std::numeric_limits<uint32_t>::max() } - section;
        return { .begin = section + static_cast<uint32_t>(std::min(range.begin, last)),
                 .end = section + static_cast<uint32_t>(std::min(range.end, last)) };
    }

    /// The module offset of a function's first instruction.
    [[nodiscard]] uint32_t firstInstruction(uint32_t function, debug::CodeMap const& map)
    {
        return map.locationOf(function, 0).value().offset;
    }

} // namespace

FunctionUnits::FunctionUnits(dwarf::DebugInfo const& info,
                             debug::CodeMap const& map,
                             uint64_t memoryBudget,
                             uint64_t readBudget):
    _info { &info }, _map { map }
{
    auto const meter = ReadMeter { info.counters(), readBudget };
    auto const section = map.codeSectionOffset();
    // A vector that grew may be as large again, and is copied to its size.
    auto rangesLeft =
        std::min<uint64_t>(info.units().front().limits().addressRanges, memoryBudget / (3 * sizeof(Wide)));
    for (auto const index: std::views::iota(std::size_t { 0 }, info.units().size()))
    {
        auto const& unit = info.units()[index];
        auto const number = static_cast<uint32_t>(index);
        auto const root = unit.root();
        if (!root.has_value())
            continue;
        auto ranges = std::optional<std::vector<dwarf::AddressRange>> {};
        if (meter.left() > 0 && tellsRanges(*root))
            if (auto told = dwarf::rangesOf(*root); told.has_value() && told->size() <= rangesLeft)
                ranges = *std::move(told);
        if (!ranges.has_value())
        {
            // It may describe any code: its rows and entries will tell.
            _wide.push_back(
                { .range = { .begin = 0, .end = std::numeric_limits<uint32_t>::max() }, .unit = number });
            continue;
        }
        rangesLeft -= ranges->size();
        for (auto const& range: *ranges)
        {
            auto const code = clipped(range, section);
            auto const function = map.functionAt(code.begin);
            if (!function.has_value() || map.bodyOf(*function).value().end < code.end)
                _wide.push_back({ .range = code, .unit = number });
            // Code that begins behind the first instruction is a part of a function that another describes.
            else if (code.begin <= firstInstruction(*function, map))
                _exact.push_back({ .function = *function, .unit = number });
        }
    }
    std::ranges::stable_sort(_exact, {}, &Exact::function);
    _exact.shrink_to_fit();
    _wide.shrink_to_fit();
}

std::vector<dwarf::Unit const*> FunctionUnits::candidates(uint32_t function) const
{
    auto const first = firstInstruction(function, _map);
    auto numbers = std::vector<uint32_t> {};
    for (auto const& exact: std::ranges::equal_range(_exact, function, {}, &Exact::function))
        numbers.push_back(exact.unit);
    for (auto const& wide: _wide)
        if (wide.range.begin <= first && first < wide.range.end)
            numbers.push_back(wide.unit);
    std::ranges::sort(numbers);
    auto const repeated = std::ranges::unique(numbers);
    numbers.erase(repeated.begin(), repeated.end());

    auto units = std::vector<dwarf::Unit const*> {};
    units.reserve(numbers.size());
    for (auto const number: numbers)
        units.push_back(&_info->units()[number]);
    return units;
}

} // namespace isoline::symbols::detail
