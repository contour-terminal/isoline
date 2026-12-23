// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/LinePlaces.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <utility>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/dwarf/LineTable.hpp>
#include <isoline/symbols/detail/InlinedCalls.hpp>
#include <isoline/symbols/detail/LineIndex.hpp>
#include <isoline/symbols/detail/PathCover.hpp>
#include <isoline/symbols/detail/SourceFiles.hpp>

namespace isoline::symbols::detail
{

namespace
{

    /// Where the prologue of a function ends; 0 if it has none.
    [[nodiscard]] uint32_t setUpEndOf(FunctionLines const& lines) noexcept
    {
        return prologueOf(lines).value_or(debug::OffsetRange {}).end;
    }

} // namespace

std::vector<LineCode> codeIn(FunctionLines const& lines,
                             std::span<SourceFiles::Use const> files,
                             std::function<bool(uint32_t)> const& isWanted)
{
    auto code = std::vector<LineCode> {};
    // The first row of the run, and the row of the statement that goes on; null if none does.
    auto const* run = static_cast<SourceRow const*>(nullptr);
    auto const* statement = static_cast<SourceRow const*>(nullptr);
    for (auto const index: std::views::iota(std::size_t { 0 }, lines.rows.size()))
    {
        auto const& row = lines.rows[index];
        if (row.line == 0)
            continue;
        if (run == nullptr || run->line != row.line || run->file != row.file)
        {
            statement = nullptr;
            run = std::ranges::binary_search(files, row.file, {}, &SourceFiles::Use::number)
                          && isWanted(row.line)
                      ? &row
                      : nullptr;
        }
        if (run == nullptr)
            continue;
        auto mark = statement != nullptr ? RowMark::Continues : RowMark::None;
        if (holds(row.flags, dwarf::LineFlags::IsStatement))
        {
            statement = &row;
            mark = RowMark::Begins;
        }
        auto const end = index + 1 < lines.rows.size() ? lines.rows[index + 1].offset : lines.body.end;
        code.push_back(LineCode { .line = row.line,
                                  .statement = (statement != nullptr ? statement : run)->offset,
                                  .run = run->offset,
                                  .column = row.column,
                                  .mark = mark,
                                  .range = { .begin = row.offset, .end = end } });
    }
    return code;
}

bool needsCalls(std::span<LineCode const> code)
{
    // The first statement of each line.
    auto statements = std::map<uint32_t, uint32_t> {};
    return std::ranges::any_of(code, [&statements](LineCode const& each) {
        return each.mark != RowMark::Begins
               || statements.try_emplace(each.line, each.statement).first->second != each.statement;
    });
}

std::vector<CopyCode> copiesIn(std::span<LineCode const> code, InlinedCalls const* calls)
{
    auto copies = std::vector<CopyCode> {};
    copies.reserve(code.size());
    if (calls == nullptr)
    {
        for (auto const& each: code)
            if (each.mark != RowMark::None)
                copies.push_back({ .code = each, .copy = each.statement });
        return copies;
    }
    auto marked = std::set<std::pair<uint32_t, uint32_t>> {};
    for (auto const& each: code)
        if (each.mark == RowMark::Begins)
            marked.emplace(each.line, calls->at(each.range.begin));
    auto seen = std::set<std::pair<uint32_t, uint32_t>> {};
    for (auto const& each: code)
    {
        auto const own = calls->at(each.range.begin);
        auto const isMarked = marked.contains({ each.line, own });
        if (own == InlinedCalls::None || isMarked)
        {
            if (each.mark == RowMark::None)
                continue;
            // The function's own code without a statement goes on with the one before it.
            copies.push_back({ .code = each, .copy = isMarked ? own : calls->at(each.statement) });
        }
        else
            copies.push_back({ .code = each, .copy = own });
        if (own != InlinedCalls::None)
            copies.back().code.mark = seen.emplace(each.line, own).second || each.mark == RowMark::Begins
                                          ? RowMark::Begins
                                          : RowMark::Continues;
    }
    return copies;
}

LiveCode::LiveCode(FunctionLines const& lines, debug::CodeMap const& map, uint64_t& stepBudget) noexcept:
    _map { &map }, _stepBudget { &stepBudget }, _function { lines.function }, _setUpEnd { setUpEndOf(lines) }
{
}

bool LiveCode::has(LineCode const& code)
{
    if (code.range.begin < _setUpEnd)
        return stopFrom(_setUpEnd).has_value();
    auto const stop = stopFrom(code.range.begin);
    return stop.has_value() && *stop < code.range.end;
}

std::optional<uint32_t> LiveCode::stopFrom(uint32_t offset)
{
    if (_from.has_value() && *_from <= offset && (!_stop.has_value() || offset <= *_stop))
        return _stop;

    _from = offset;
    _stop = offset;
    auto const ordinal = _map->ordinalOf({ .function = _function, .offset = offset });
    if (!ordinal.has_value())
        _stop =
            ordinal.error().nextStop.transform([](debug::CodeLocation const& next) { return next.offset; });
    // The map looked at every instruction up to the stop.
    auto const& offsets = _map->codeOf(_function).value().get().instructionOffsets;
    auto const first = std::ranges::lower_bound(offsets, offset);
    auto const last = _stop.has_value() ? std::ranges::lower_bound(offsets, *_stop) : offsets.end();
    *_stepBudget -= std::min(*_stepBudget, static_cast<uint64_t>(last - first) + 1);
    return _stop;
}

std::optional<std::vector<LinePlace>> placesOf(FunctionLines const& lines,
                                               std::span<CopyCode const> code,
                                               debug::CodeMap const& map,
                                               uint64_t& stepBudget)
{
    // A key for each line and copy, with the line of each.
    auto keys = std::map<std::pair<uint32_t, uint32_t>, uint32_t> {};
    auto linesOfKeys = std::vector<uint32_t> {};
    auto toCover = std::vector<CodeToCover> {};
    toCover.reserve(code.size());
    auto run = uint32_t { 0 };
    auto runBegin = std::optional<uint32_t> {};
    for (auto const& [each, copy]: code)
    {
        auto const [key, isNew] =
            keys.try_emplace(std::pair { each.line, copy }, static_cast<uint32_t>(linesOfKeys.size()));
        if (isNew)
            linesOfKeys.push_back(each.line);
        // Two copies that follow each other are two runs.
        if (runBegin.has_value() && (*runBegin != each.run || toCover.back().key != key->second))
            ++run;
        runBegin = each.run;
        toCover.push_back(CodeToCover { .range = each.range,
                                        .key = key->second,
                                        .run = run,
                                        .column = each.column,
                                        .part = each.mark == RowMark::Begins ? StatementPart::Begins
                                                                             : StatementPart::Continues });
    }
    return placesOnEveryWay(map.codeOf(lines.function).value().get(), toCover, setUpEndOf(lines), stepBudget)
        .transform([&linesOfKeys](std::vector<CoveringPlace> const& covering) {
            auto places = std::vector<LinePlace> {};
            places.reserve(covering.size());
            for (auto const& place: covering)
                places.push_back(LinePlace { .line = linesOfKeys[place.key], .offset = place.offset });
            return places;
        });
}

} // namespace isoline::symbols::detail
