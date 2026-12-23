// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/Steps.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/dwarf/LineTable.hpp>
#include <isoline/symbols/LineIndex.hpp>
#include <isoline/symbols/detail/CodeFunctions.hpp>

namespace isoline::symbols::detail
{

namespace
{

    /// Ranges by offset that are asked about at rising offsets.
    class RangeCursor
    {
      public:
        explicit RangeCursor(std::span<debug::OffsetRange const> ranges) noexcept: _ranges { ranges } {}

        /// Whether @p offset, no lower than the one before, lies in one.
        [[nodiscard]] bool contains(uint32_t offset) noexcept
        {
            while (!_ranges.empty() && _ranges.front().end <= offset)
                _ranges = _ranges.subspan(1);
            return !_ranges.empty() && _ranges.front().begin <= offset;
        }

      private:
        std::span<debug::OffsetRange const> _ranges;
    };

    /// Code between two bounds, which is all of one row and of one copy.
    struct Segment
    {
        uint32_t begin = 0;
        SourceRow const* row = nullptr; ///< Its row; null before the first one.
    };

    /// Whether a line begins as a statement with a row.
    [[nodiscard]] bool beginsStatement(SourceRow const* row) noexcept
    {
        return row != nullptr && row->line != 0 && holds(row->flags, dwarf::LineFlags::IsStatement);
    }

    /// Those segments of a function that @p isWanted, asked for each one in their order, and what else a step
    /// goes on in.
    /// @param code The function.
    /// @param bounds Where segments begin beside those of the rows, in any order.
    [[nodiscard]] std::vector<debug::OffsetRange> collected(
        FunctionCode const& code,
        std::vector<uint32_t> bounds,
        std::function<bool(Segment const&)> const& isWanted)
    {
        bounds.push_back(code.body.begin);
        for (auto const& row: code.rows)
            bounds.push_back(row.offset);
        std::erase_if(bounds,
                      [&code](uint32_t bound) { return bound < code.body.begin || bound >= code.body.end; });
        std::ranges::sort(bounds);
        auto const repeated = std::ranges::unique(bounds);
        bounds.erase(repeated.begin(), repeated.end());
        bounds.push_back(code.body.end);

        auto ranges = std::vector<debug::OffsetRange> {};
        auto next = std::span { code.rows };
        auto segment = Segment {};
        for (auto const index: std::views::iota(std::size_t { 1 }, bounds.size()))
        {
            segment.begin = bounds[index - 1];
            while (!next.empty() && next.front().offset <= segment.begin)
            {
                segment.row = &next.front();
                next = next.subspan(1);
            }
            auto const isBehindStep = !ranges.empty() && ranges.back().end == segment.begin;
            auto const isRowBegin = segment.row != nullptr && segment.row->offset == segment.begin;
            // Always asked, as it goes along with the segments.
            auto const isPart = isWanted(segment);
            if (!isPart && isRowBegin && beginsStatement(segment.row))
                continue;
            if (isBehindStep)
                ranges.back().end = bounds[index];
            else
                ranges.push_back({ .begin = segment.begin, .end = bounds[index] });
        }
        return ranges;
    }

    /// Adds where ranges begin and end.
    void addBounds(std::vector<uint32_t>& bounds, std::span<debug::OffsetRange const> ranges)
    {
        for (auto const& range: ranges)
        {
            bounds.push_back(range.begin);
            bounds.push_back(range.end);
        }
    }

    /// The code of the copies inlined in a frame, by offset, none touching another.
    [[nodiscard]] std::vector<debug::OffsetRange> inlinedIn(FunctionCode const& code, uint32_t copy)
    {
        auto all = std::vector<debug::OffsetRange> {};
        for (auto const& each: code.copies)
            if (each.parent == copy)
                all.insert(all.end(), each.ranges.begin(), each.ranges.end());
        return merged(std::move(all));
    }

} // namespace

std::vector<debug::OffsetRange> codeOfLine(FunctionCode const& code,
                                           uint32_t copy,
                                           std::function<bool(SourceRow const&)> const& isLine,
                                           InlinedCode inlined)
{
    auto const all = copy == FunctionCode::Itself ? std::vector { code.body } : code.copies[copy].ranges;
    auto const inner = inlinedIn(code, copy);
    auto bounds = std::vector<uint32_t> {};
    addBounds(bounds, all);
    addBounds(bounds, inner);
    auto frame = RangeCursor { all };
    auto deeper = RangeCursor { inner };
    return collected(code, std::move(bounds), [&](Segment const& segment) {
        auto const isInFrame = frame.contains(segment.begin);
        if (deeper.contains(segment.begin))
            return inlined == InlinedCode::PassOver;
        return isInFrame && segment.row != nullptr && isLine(*segment.row);
    });
}

std::vector<debug::OffsetRange> codeOfCopy(FunctionCode const& code, uint32_t copy)
{
    auto const& ranges = code.copies[copy].ranges;
    auto bounds = std::vector<uint32_t> {};
    addBounds(bounds, ranges);
    auto inside = RangeCursor { ranges };
    return collected(code, std::move(bounds), [&inside](Segment const& segment) {
        return inside.contains(segment.begin);
    });
}

} // namespace isoline::symbols::detail
