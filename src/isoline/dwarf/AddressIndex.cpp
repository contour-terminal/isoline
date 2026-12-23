// SPDX-License-Identifier: Apache-2.0
#include <isoline/dwarf/AddressIndex.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <queue>
#include <ranges>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Ranges.hpp>
#include <isoline/dwarf/Unit.hpp>
#include <isoline/dwarf/detail/AddressList.hpp>

namespace isoline::dwarf
{

namespace
{

    /// Whether @p entry has @p name; not if it cannot be read up to there.
    [[nodiscard]] bool hasAttribute(Entry const& entry, At name)
    {
        auto const attribute = entry.attribute(name);
        return attribute.has_value() && attribute->has_value();
    }

    /// Whether a failure is that of the whole index, not of one unit.
    [[nodiscard]] bool isLimit(Expected<std::vector<AddressRange>> const& ranges) noexcept
    {
        return !ranges.has_value() && ranges.error().code == ErrorCode::LimitReached;
    }

    /// The ranges of the functions in the unit of @p root, as far as they can be read.
    [[nodiscard]] Expected<std::vector<AddressRange>> rangesOfFunctions(Entry const& root,
                                                                        detail::RangeBudget& budget)
    {
        auto all = std::vector<AddressRange> {};
        auto entry = root.next();
        while (entry.has_value() && entry->has_value())
        {
            if ((*entry)->tag() == Tag::Subprogram)
            {
                auto const ranges = detail::readRanges(**entry, budget);
                if (isLimit(ranges))
                    return ranges;
                if (ranges.has_value())
                    all.insert(all.end(), ranges->begin(), ranges->end());
            }
            entry = (*entry)->next();
        }
        return all;
    }

    /// The ranges of a unit's code, as far as they can be read.
    [[nodiscard]] Expected<std::vector<AddressRange>> rangesOfUnit(Unit const& unit,
                                                                   detail::RangeBudget& budget)
    {
        auto const root = unit.root();
        if (!root.has_value())
            return std::vector<AddressRange> {};
        auto ranges = detail::readRanges(*root, budget);
        // A root that gives ranges, all of them dropped, is one without code: there is nothing to look for.
        auto const isTold = hasAttribute(*root, At::Ranges) || hasAttribute(*root, At::HighPc);
        if (isLimit(ranges) || (ranges.has_value() && isTold))
            return ranges;
        return rangesOfFunctions(*root, budget);
    }

} // namespace

AddressIndex::AddressIndex(std::vector<Row> rows) noexcept: _rows { std::move(rows) }
{
}

Expected<AddressIndex> AddressIndex::of(DebugInfo const& info)
{
    auto rows = std::vector<Row> {};
    // One budget for all: many units may name one long list. There is a unit, or opening had failed.
    auto budget = detail::RangeBudget { info.units().front().limits() };
    for (auto const& unit: info.units())
    {
        auto const ranges = rangesOfUnit(unit, budget);
        if (!ranges.has_value())
            return std::unexpected { ranges.error() };
        for (auto const& range: *ranges)
            rows.push_back(Row { .range = range, .unit = &unit });
    }
    return AddressIndex { separate(std::move(rows)) };
}

std::vector<AddressIndex::Row> AddressIndex::separate(std::vector<Row> ranges)
{
    std::ranges::sort(ranges, {}, [](Row const& row) { return row.range.begin; });
    // Between two bounds the same ranges hold, of which the shortest wins.
    auto bounds = std::vector<uint64_t> {};
    bounds.reserve(2 * ranges.size());
    for (auto const& row: ranges)
    {
        bounds.push_back(row.range.begin);
        bounds.push_back(row.range.end);
    }
    std::ranges::sort(bounds);
    auto const repeated = std::ranges::unique(bounds);
    bounds.erase(repeated.begin(), repeated.end());

    auto const isWorse = [](Row const& left, Row const& right) {
        auto const rank = [](Row const& row) {
            return std::tuple { row.range.end - row.range.begin, row.unit->offset() };
        };
        return rank(left) > rank(right);
    };
    auto open = std::priority_queue<Row, std::vector<Row>, decltype(isWorse)> { isWorse };
    auto rows = std::vector<Row> {};
    auto next = ranges.begin();
    for (auto const index: std::views::iota(std::size_t { 1 }, std::max(bounds.size(), std::size_t { 1 })))
    {
        auto const between = AddressRange { .begin = bounds[index - 1], .end = bounds[index] };
        while (next != ranges.end() && next->range.begin == between.begin)
            open.push(*next++);
        while (!open.empty() && open.top().range.end <= between.begin)
            open.pop();
        if (open.empty())
            continue;
        auto const* const unit = open.top().unit;
        if (!rows.empty() && rows.back().unit == unit && rows.back().range.end == between.begin)
            rows.back().range.end = between.end;
        else
            rows.push_back(Row { .range = between, .unit = unit });
    }
    rows.shrink_to_fit();
    return rows;
}

Unit const* AddressIndex::unitOf(uint64_t pc) const noexcept
{
    auto const row = std::ranges::upper_bound(_rows, pc, {}, [](Row const& each) { return each.range.end; });
    return row != _rows.end() && row->range.contains(pc) ? row->unit : nullptr;
}

} // namespace isoline::dwarf
