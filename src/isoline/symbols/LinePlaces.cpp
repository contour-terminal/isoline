// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/LinePlaces.hpp>

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <optional>
#include <set>
#include <span>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/dwarf/LineTable.hpp>
#include <isoline/symbols/InlinedCalls.hpp>
#include <isoline/symbols/LineIndex.hpp>

namespace isoline::symbols
{

namespace
{

    /// Finds the instructions of a function that the debugger can stop at. Asked for rising offsets, it
    /// looks at each instruction once, however much dead code there is.
    class StopFinder
    {
      public:
        /// Looks in a function that the module defines.
        StopFinder(debug::CodeMap const& map, uint32_t function) noexcept:
            _map { &map }, _function { function }
        {
        }

        /// The first stop from @p offset on; nothing if none follows in the function.
        [[nodiscard]] std::optional<uint32_t> from(uint32_t offset)
        {
            if (_from.has_value() && *_from <= offset && (!_stop.has_value() || offset <= *_stop))
                return _stop;
            _from = offset;
            _stop = offset;
            auto const ordinal = _map->ordinalOf({ .function = _function, .offset = offset });
            if (!ordinal.has_value())
                _stop = ordinal.error().nextStop.transform(
                    [](debug::CodeLocation const& next) { return next.offset; });
            return _stop;
        }

      private:
        debug::CodeMap const* _map;
        uint32_t _function;
        std::optional<uint32_t> _from; ///< The offset _stop was looked up for.
        std::optional<uint32_t> _stop; ///< The first stop from there on.
    };

} // namespace

std::vector<LinePlace> placesIn(FunctionLines const& lines,
                                WantedLines const& wanted,
                                debug::CodeMap const& map)
{
    auto const isWanted = [&wanted](SourceRow const& row) {
        return wanted.first <= row.line && row.line <= wanted.last
               && holds(row.flags, dwarf::LineFlags::IsStatement)
               && std::ranges::find(wanted.files, row.file, &SourceFiles::Use::number) != wanted.files.end();
    };

    auto places = std::vector<LinePlace> {};
    auto stops = StopFinder { map, lines.function };
    auto const prologue =
        prologueOf(lines).value_or(debug::OffsetRange { .begin = lines.body.begin, .end = lines.body.begin });
    // The run of a line that was looked at last, which code of no line does not interrupt.
    auto run = debug::OffsetRange {};
    for (auto row = std::ranges::find_if(lines.rows, isWanted); row != lines.rows.end();
         row = std::ranges::find_if(std::next(row), lines.rows.end(), isWanted))
    {
        if (row->offset >= run.end)
        {
            auto const next = std::ranges::find_if(row, lines.rows.end(), [&row](SourceRow const& other) {
                return other.line != 0 && (other.line != row->line || other.file != row->file);
            });
            run = { .begin = row->offset, .end = next == lines.rows.end() ? lines.body.end : next->offset };
        }
        auto const isInPrologue = row->offset < prologue.end;
        auto const stop = stops.from(isInPrologue ? prologue.end : row->offset);
        if (stop.has_value() && (isInPrologue || *stop < run.end))
            places.push_back(
                LinePlace { .line = row->line, .row = row->offset, .run = run.begin, .stop = *stop });
    }
    return places;
}

std::vector<uint32_t> onePerCopy(std::span<LinePlace const> places, InlinedCalls const* calls)
{
    auto stops = std::vector<uint32_t> {};
    auto copies = std::set<uint32_t> {};
    for (auto const& place: places)
        if (copies.insert(calls != nullptr ? calls->at(place.row) : place.run).second)
            stops.push_back(place.stop);
    // Rows in the prologue share its end.
    auto const repeated = std::ranges::unique(stops);
    stops.erase(repeated.begin(), repeated.end());
    return stops;
}

} // namespace isoline::symbols
