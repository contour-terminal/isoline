// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/InlinedCalls.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <limits>
#include <numeric>
#include <optional>
#include <queue>
#include <ranges>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Ranges.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/dwarf/Unit.hpp>

namespace isoline::symbols::detail
{

namespace
{

    /// Code of one call, that of the calls inlined in it included.
    struct CallRange
    {
        debug::OffsetRange range {};
        uint32_t entry = InlinedCalls::None;
        uint16_t depth = 0; ///< That of the entry: a call inlined in another is deeper.
    };

    /// How many bytes were decoded so far.
    [[nodiscard]] uint64_t bytesRead(dwarf::DebugInfo const& info) noexcept
    {
        auto const& bytes = info.counters().bytes;
        return std::accumulate(bytes.begin(), bytes.end(), uint64_t { 0 });
    }

    /// The module's code at @p range; nothing where that is not within one function.
    [[nodiscard]] std::optional<debug::OffsetRange> moduleRange(dwarf::AddressRange const& range,
                                                                debug::CodeMap const& map) noexcept
    {
        auto const section = map.codeSectionOffset();
        if (range.end <= range.begin || range.end > std::numeric_limits<uint32_t>::max() - section)
            return std::nullopt;
        auto const result = debug::OffsetRange { .begin = section + static_cast<uint32_t>(range.begin),
                                                 .end = section + static_cast<uint32_t>(range.end) };
        auto const function = map.functionAt(result.begin);
        if (!function.has_value() || result.end > map.bodyOf(*function).value().end)
            return std::nullopt;
        return result;
    }

} // namespace

dwarf::Expected<InlinedCalls> InlinedCalls::of(dwarf::DebugInfo const& info,
                                               dwarf::Unit const& unit,
                                               debug::CodeMap const& map,
                                               uint64_t readBudget)
{
    return unit.root().and_then(
        [&](dwarf::Entry const& root) { return InlinedCalls::of(info, root, map, readBudget); });
}

dwarf::Expected<InlinedCalls> InlinedCalls::of(dwarf::DebugInfo const& info,
                                               dwarf::Entry const& function,
                                               debug::CodeMap const& map,
                                               uint64_t readBudget)
{
    auto const before = bytesRead(info);
    auto const& unit = function.unit();
    auto calls = std::vector<CallRange> {};
    auto entry = dwarf::Expected<std::optional<dwarf::Entry>> { function };
    while (entry.has_value() && entry->has_value())
    {
        auto const& call = **entry;
        auto const beyondLimit = std::unexpected { dwarf::Error { .code = dwarf::ErrorCode::LimitReached,
                                                                  .section = dwarf::SectionId::Info,
                                                                  .offset = call.offset() } };
        if (bytesRead(info) - before > readBudget)
            return beyondLimit;
        if (call.tag() == dwarf::Tag::InlinedSubroutine)
        {
            auto const ranges = dwarf::rangesOf(call);
            if (!ranges.has_value())
                return std::unexpected { ranges.error() };
            if (calls.size() + ranges->size() > unit.limits().addressRanges)
                return beyondLimit;
            for (auto const& range: *ranges)
                if (auto const code = moduleRange(range, map))
                    calls.push_back(CallRange { .range = *code,
                                                .entry = static_cast<uint32_t>(call.offset()),
                                                .depth = call.depth() });
        }
        entry = call.next();
    }
    if (!entry.has_value())
        return std::unexpected { entry.error() };

    // Between two bounds the same ranges hold, of which that of the deepest call wins.
    std::ranges::sort(calls, {}, [](CallRange const& call) { return call.range.begin; });
    auto bounds = std::vector<uint32_t> {};
    bounds.reserve(2 * calls.size());
    for (auto const& call: calls)
    {
        bounds.push_back(call.range.begin);
        bounds.push_back(call.range.end);
    }
    std::ranges::sort(bounds);
    auto const repeated = std::ranges::unique(bounds);
    bounds.erase(repeated.begin(), repeated.end());

    auto const isOuter = [](CallRange const& left, CallRange const& right) {
        return std::tuple { left.depth, left.entry } < std::tuple { right.depth, right.entry };
    };
    auto open = std::priority_queue<CallRange, std::vector<CallRange>, decltype(isOuter)> { isOuter };
    auto rows = std::vector<Row> {};
    auto next = calls.begin();
    for (auto const index: std::views::iota(std::size_t { 1 }, std::max(bounds.size(), std::size_t { 1 })))
    {
        auto const begin = bounds[index - 1];
        while (next != calls.end() && next->range.begin == begin)
            open.push(*next++);
        while (!open.empty() && open.top().range.end <= begin)
            open.pop();
        if (open.empty())
            continue;
        auto const innermost = open.top().entry;
        if (!rows.empty() && rows.back().entry == innermost && rows.back().range.end == begin)
            rows.back().range.end = bounds[index];
        else
            rows.push_back(Row { .range = { .begin = begin, .end = bounds[index] }, .entry = innermost });
    }
    rows.shrink_to_fit();
    return InlinedCalls { std::move(rows) };
}

uint32_t InlinedCalls::at(uint32_t offset) const noexcept
{
    auto const row =
        std::ranges::upper_bound(_rows, offset, {}, [](Row const& each) { return each.range.end; });
    return row != _rows.end() && row->range.begin <= offset ? row->entry : None;
}

} // namespace isoline::symbols::detail
