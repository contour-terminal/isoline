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

    /// The first failure of @p first and @p second.
    [[nodiscard]] std::optional<Error> firstOf(std::optional<Error> const& first,
                                               Expected<void> const& second)
    {
        if (first.has_value() || second.has_value())
            return first;
        return second.error();
    }

    /// Reads the ranges of the functions in the unit of @p root, as far as they can be read.
    /// @return The first failure.
    [[nodiscard]] std::optional<Error> readFunctions(Entry const& root, detail::RangeCollector& collector)
    {
        auto failure = std::optional<Error> {};
        auto entry = root.next();
        while (entry.has_value() && entry->has_value())
        {
            if ((*entry)->tag() == Tag::Subprogram)
            {
                auto const read = detail::readRanges(**entry, collector);
                failure = firstOf(failure, read);
                if (collector.isFull())
                    return failure;
            }
            entry = (*entry)->next();
        }
        return firstOf(failure, entry.transform([](auto const&) {}));
    }

    /// Reads the ranges of a unit's code, as far as they can be read.
    /// @return The first failure.
    [[nodiscard]] std::optional<Error> readUnit(Unit const& unit, detail::RangeCollector& collector)
    {
        auto const root = unit.root();
        if (!root.has_value())
            return root.error();
        auto const read = detail::readRanges(*root, collector);
        // A root that gives ranges, all of them dropped, is one without code: there is nothing to look for.
        if (read.has_value() && (hasAttribute(*root, At::Ranges) || hasAttribute(*root, At::HighPc)))
            return std::nullopt;
        auto const functions = collector.isFull() ? std::nullopt : readFunctions(*root, collector);
        return read.has_value() ? functions : std::optional { read.error() };
    }

} // namespace

Expected<AddressIndex> AddressIndex::of(DebugInfo const& info)
{
    auto index = AddressIndex {};
    auto ranges = std::vector<Row> {};
    // One collector for all: many units may name one long list. There is a unit, or opening had failed.
    auto collector = detail::RangeCollector { info.units().front().limits(), detail::Joining::Yes };
    for (auto const& unit: info.units())
    {
        if (auto const failure = readUnit(unit, collector); failure.has_value())
        {
            ++index._leftOutCount;
            if (index._leftOut.size() < MaxLeftOut)
                index._leftOut.push_back(LeftOutUnit { .unit = &unit, .error = *failure });
        }
        auto const taken = collector.take(unit);
        if (!taken.has_value())
            return std::unexpected { taken.error() };
        for (auto const& range: *taken)
            ranges.push_back(Row { .range = range, .unit = &unit });
    }
    index._rows = separate(std::move(ranges));
    index._leftOut.shrink_to_fit();
    return index;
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
