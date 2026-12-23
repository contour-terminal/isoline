// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/FunctionTables.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Ranges.hpp>
#include <isoline/symbols/LineIndex.hpp>
#include <isoline/symbols/SymbolSource.hpp>

namespace isoline::symbols
{

std::expected<FunctionTables, SymbolError> FunctionTables::of(dwarf::DebugInfo const& info,
                                                              LineIndex const& lines,
                                                              debug::CodeMap const& map,
                                                              uint64_t memoryBudget)
{
    auto tables = FunctionTables {};
    auto const section = map.codeSectionOffset();
    auto count = std::size_t { 0 };
    for (auto const& unit: info.units())
    {
        auto const table = lines.tableOf(unit);
        if (!table.has_value())
            continue;
        auto const ranges =
            unit.root().and_then([](dwarf::Entry const& root) { return dwarf::rangesOf(root); });
        if (!ranges.has_value())
            continue;
        count += ranges->size();
        if (count > unit.limits().addressRanges)
            return std::unexpected { SymbolError { .code = SymbolErrorCode::TooLarge } };
        for (auto const& range: *ranges)
        {
            if (range.end > std::numeric_limits<uint32_t>::max() - section)
                continue;
            auto const code = debug::OffsetRange { .begin = section + static_cast<uint32_t>(range.begin),
                                                   .end = section + static_cast<uint32_t>(range.end) };
            auto const function = map.functionAt(code.begin);
            if (function.has_value() && map.bodyOf(*function).value().end == code.end)
                tables._exact.push_back(Exact { .function = *function, .table = *table });
            else
                tables._wide.push_back(Wide { .range = code, .table = *table });
        }
        if (tables.keptBytes() > memoryBudget)
            return std::unexpected { SymbolError { .code = SymbolErrorCode::TooLarge } };
    }
    std::ranges::stable_sort(tables._exact, {}, &Exact::function);
    return tables;
}

std::vector<uint32_t> FunctionTables::candidates(uint32_t function, debug::OffsetRange const& body) const
{
    auto found = std::vector<uint32_t> {};
    for (auto const& exact: std::ranges::equal_range(_exact, function, {}, &Exact::function))
        found.push_back(exact.table);
    for (auto const& wide: _wide)
        if (wide.range.begin <= body.begin && body.end <= wide.range.end)
            found.push_back(wide.table);
    return found;
}

} // namespace isoline::symbols
