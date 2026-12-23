// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/LinePlaces.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/dwarf/LineTable.hpp>
#include <isoline/symbols/InlinedCalls.hpp>
#include <isoline/symbols/LineIndex.hpp>
#include <isoline/symbols/PathCover.hpp>
#include <isoline/symbols/SourceFiles.hpp>

namespace isoline::symbols
{

namespace
{

    /// Where the prologue of a function ends; 0 if it has none.
    [[nodiscard]] uint32_t setUpEndOf(FunctionLines const& lines) noexcept
    {
        return prologueOf(lines).value_or(debug::OffsetRange {}).end;
    }

} // namespace

std::vector<StatementCode> statementsIn(FunctionLines const& lines,
                                        std::span<SourceFiles::Use const> files,
                                        std::function<bool(uint32_t)> const& isWanted)
{
    auto code = std::vector<StatementCode> {};
    // The row of the statement that goes on, and the first of its run; null if none of a line wanted does.
    auto const* statement = static_cast<SourceRow const*>(nullptr);
    auto const* run = static_cast<SourceRow const*>(nullptr);
    for (auto const index: std::views::iota(std::size_t { 0 }, lines.rows.size()))
    {
        auto const& row = lines.rows[index];
        if (row.line == 0)
            continue;
        auto const goesOn =
            statement != nullptr && statement->line == row.line && statement->file == row.file;
        if (!goesOn)
            statement = nullptr;
        if (holds(row.flags, dwarf::LineFlags::IsStatement)
            && (goesOn
                || (std::ranges::binary_search(files, row.file, {}, &SourceFiles::Use::number)
                    && isWanted(row.line))))
        {
            statement = &row;
            if (!goesOn)
                run = &row;
        }
        if (statement == nullptr)
            continue;
        auto const end = index + 1 < lines.rows.size() ? lines.rows[index + 1].offset : lines.body.end;
        code.push_back(StatementCode { .line = row.line,
                                       .statement = statement->offset,
                                       .run = run->offset,
                                       .column = statement->column,
                                       .range = { .begin = row.offset, .end = end } });
    }
    return code;
}

LiveCode::LiveCode(FunctionLines const& lines, debug::CodeMap const& map, uint64_t& stepBudget) noexcept:
    _map { &map }, _stepBudget { &stepBudget }, _function { lines.function }, _setUpEnd { setUpEndOf(lines) }
{
}

bool LiveCode::has(StatementCode const& code)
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
                                               std::span<StatementCode const> code,
                                               InlinedCalls const* calls,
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
    for (auto const& each: code)
    {
        auto const copy = calls != nullptr ? calls->at(each.statement) : each.statement;
        auto const [key, isNew] =
            keys.try_emplace(std::pair { each.line, copy }, static_cast<uint32_t>(linesOfKeys.size()));
        if (isNew)
            linesOfKeys.push_back(each.line);
        // Two copies that follow each other are two runs.
        if (runBegin.has_value() && (*runBegin != each.run || toCover.back().key != key->second))
            ++run;
        runBegin = each.run;
        toCover.push_back(CodeToCover {
            .range = each.range,
            .key = key->second,
            .run = run,
            .column = each.column,
            .part = each.range.begin == each.statement ? StatementPart::Begins : StatementPart::Continues });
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

} // namespace isoline::symbols
