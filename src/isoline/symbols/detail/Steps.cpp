// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/Steps.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <ranges>
#include <span>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/dwarf/LineTable.hpp>
#include <isoline/symbols/detail/CodeFunctions.hpp>
#include <isoline/symbols/detail/LineIndex.hpp>

namespace isoline::symbols::detail
{

namespace
{

    /// What a copy, or the function itself, is to the frame a step is seen from.
    enum class Relation : uint8_t
    {
        Frame,  ///< It is the frame.
        Around, ///< The frame is inlined in it.
        Other,  ///< Neither.
    };

    /// The relation of each copy to @p frame.
    [[nodiscard]] std::vector<Relation> relationsTo(FunctionCode const& code, uint32_t frame)
    {
        auto relations = std::vector<Relation>(code.copies.size(), Relation::Other);
        auto copy = frame;
        while (copy != FunctionCode::Itself)
        {
            relations[copy] = copy == frame ? Relation::Frame : Relation::Around;
            copy = code.copies[copy].parent;
        }
        return relations;
    }

    /// Where a line begins with a row; line 0 where none does as a statement.
    [[nodiscard]] FileLine statementOf(SourceRow const* row) noexcept
    {
        if (row == nullptr || !holds(row->flags, dwarf::LineFlags::IsStatement))
            return {};
        return { .file = row->file, .line = row->line };
    }

    /// The starts of copies at which a step ends, by offset.
    [[nodiscard]] std::vector<uint32_t> startsToStopAt(FunctionCode const& code,
                                                       std::vector<Relation> const& relations,
                                                       uint32_t frame,
                                                       StepWay way,
                                                       std::function<bool(FileLine const&)> const& isLine)
    {
        auto const relationOf = [&](uint32_t copy) {
            if (copy != FunctionCode::Itself)
                return relations[copy];
            return frame == FunctionCode::Itself ? Relation::Frame : Relation::Around;
        };
        auto const isStop = [&](InlinedCopy const& copy, Relation own) {
            auto const hasLine = copy.call.line != 0;
            if (own == Relation::Around)
                return false;
            if (own == Relation::Frame)
            {
                // Coming here again is another call of it, but for a loop that is its first line.
                auto const* const row = code.rowAt(copy.start);
                return way == StepWay::Out || row == nullptr
                       || !isLine({ .file = row->file, .line = row->line });
            }
            switch (relationOf(copy.parent))
            {
                case Relation::Frame:
                    return hasLine && (way == StepWay::In || (way == StepWay::Over && !isLine(copy.call)));
                case Relation::Around: return hasLine;
                case Relation::Other: return false;
            }
            return false; // uncovered(exhaustive-switch)
        };

        auto starts = std::vector<uint32_t> {};
        for (auto const index: std::views::iota(std::size_t { 0 }, code.copies.size()))
            if (auto const& copy = code.copies[index];
                copy.start != InlinedCopy::NoStart && isStop(copy, relations[index]))
                starts.push_back(copy.start);
        std::ranges::sort(starts);
        return starts;
    }

} // namespace

std::vector<debug::OffsetRange> codeOfStep(FunctionCode const& code,
                                           uint32_t frame,
                                           StepWay way,
                                           std::function<bool(FileLine const&)> const& isLine)
{
    auto const relations = relationsTo(code, frame);
    auto const starts = startsToStopAt(code, relations, frame, way, isLine);

    // Between two bounds the code is all of one row and of one copy. A start is a bound with the byte behind
    // it, as the instruction there alone ends the step.
    auto bounds = std::vector<uint32_t> { code.body.begin };
    for (auto const& row: code.rows)
        bounds.push_back(row.offset);
    for (auto const& owner: code.owners)
        bounds.push_back(owner.begin);
    for (auto const start: starts)
    {
        bounds.push_back(start);
        bounds.push_back(start + 1);
    }
    std::erase_if(bounds,
                  [&code](uint32_t bound) { return bound < code.body.begin || bound >= code.body.end; });
    std::ranges::sort(bounds);
    auto const repeated = std::ranges::unique(bounds);
    bounds.erase(repeated.begin(), repeated.end());
    bounds.push_back(code.body.end);

    auto ranges = std::vector<debug::OffsetRange> {};
    auto rows = std::span { code.rows };
    auto owners = std::span { code.owners };
    auto row = static_cast<SourceRow const*>(nullptr);
    auto copy = FunctionCode::Itself;
    for (auto const index: std::views::iota(std::size_t { 1 }, bounds.size()))
    {
        auto const begin = bounds[index - 1];
        while (!rows.empty() && rows.front().offset <= begin)
        {
            row = &rows.front();
            rows = rows.subspan(1);
        }
        while (!owners.empty() && owners.front().begin <= begin)
        {
            copy = owners.front().copy;
            owners = owners.subspan(1);
        }
        if (std::ranges::binary_search(starts, begin))
            continue;
        auto const isFrame = copy == frame;
        auto const isAround = copy == FunctionCode::Itself ? !isFrame : relations[copy] == Relation::Around;
        auto const statement = row != nullptr && row->offset == begin ? statementOf(row) : FileLine {};
        auto const isOther = !isFrame && !isAround;
        if (statement.line != 0
            && (isAround || (isFrame && way != StepWay::Out && !isLine(statement))
                || (isOther && way == StepWay::In)))
            continue;
        if (!ranges.empty() && ranges.back().end == begin)
            ranges.back().end = bounds[index];
        else
            ranges.push_back({ .begin = begin, .end = bounds[index] });
    }
    return ranges;
}

} // namespace isoline::symbols::detail
