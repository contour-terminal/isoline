// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/CodeFunctions.hpp>

#include <core/Utils.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <queue>
#include <ranges>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/api/Types.hpp>
#include <isoline/binary/NameSection.hpp>
#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/dwarf/ByteReader.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Limits.hpp>
#include <isoline/dwarf/Ranges.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/dwarf/Unit.hpp>
#include <isoline/symbols/LineIndex.hpp>
#include <isoline/symbols/detail/Entries.hpp>
#include <isoline/symbols/detail/Names.hpp>
#include <isoline/symbols/detail/ReadMeter.hpp>

namespace isoline::symbols::detail
{

namespace
{

    using dwarf::At;
    using dwarf::Tag;

    /// Whether @p offset lies in one of the ranges, which are by offset and do not overlap.
    [[nodiscard]] bool isWithin(std::vector<debug::OffsetRange> const& ranges, uint32_t offset) noexcept
    {
        auto const range = std::ranges::upper_bound(ranges, offset, {}, &debug::OffsetRange::end);
        return range != ranges.end() && range->begin <= offset;
    }

    /// The addresses as module offsets, cut off at the largest.
    [[nodiscard]] debug::OffsetRange clipped(dwarf::AddressRange const& range, uint32_t section) noexcept
    {
        auto const last = uint64_t { std::numeric_limits<uint32_t>::max() } - section;
        return { .begin = section + static_cast<uint32_t>(std::min(range.begin, last)),
                 .end = section + static_cast<uint32_t>(std::min(range.end, last)) };
    }

    /// Whether the root of a unit says which code it describes.
    [[nodiscard]] bool tellsRanges(dwarf::Entry const& root)
    {
        return std::ranges::any_of(std::initializer_list { At::Ranges, At::HighPc }, [&root](At name) {
            auto const attribute = root.attribute(name);
            return attribute.has_value() && attribute->has_value();
        });
    }

    /// A number an entry has; 0 for none, and for one beyond 32 bits.
    [[nodiscard]] uint32_t numberOf(dwarf::Entry const& entry, At name)
    {
        auto const attribute = entry.attribute(name);
        if (!attribute.has_value() || !attribute->has_value())
            return 0;
        auto const number = (*attribute)->asUnsigned();
        return number.has_value() && *number <= std::numeric_limits<uint32_t>::max()
                   ? static_cast<uint32_t>(*number)
                   : 0;
    }

    /// Where a copy begins to run, as its entry says (DW_AT_entry_pc), else its lowest offset; NoStart for
    /// one without code.
    [[nodiscard]] uint32_t startOf(dwarf::Entry const& copy,
                                   std::vector<debug::OffsetRange> const& ranges,
                                   debug::CodeMap const& map)
    {
        if (ranges.empty())
            return InlinedCopy::NoStart;
        auto const lowest = ranges.front().begin;
        auto const attribute = copy.attribute(At::EntryPc);
        if (!attribute.has_value() || !attribute->has_value())
            return lowest;
        // It is an address, or from version 5 on a number counted from where the copy begins.
        auto const address = (*attribute)->asAddress().transform([&map](uint64_t each) {
            return each + map.codeSectionOffset();
        });
        auto const start =
            address.has_value()
                ? address
                : (*attribute)->asUnsigned().transform([lowest](uint64_t each) { return each + lowest; });
        auto const isInCopy = start.has_value() && *start <= std::numeric_limits<uint32_t>::max()
                              && isWithin(ranges, static_cast<uint32_t>(*start));
        return isInCopy ? static_cast<uint32_t>(*start) : lowest;
    }

    /// Moves the start of each copy to an instruction that the debugger can stop at.
    void moveStartsToStops(FunctionCode& code, debug::CodeMap const& map)
    {
        auto const prologue = prologueOf(code.lines());
        auto const setUpEnd = prologue.has_value() ? prologue->end : 0;
        auto order = std::vector<uint32_t> {};
        order.reserve(code.copies.size());
        for (auto const number: std::views::iota(std::size_t { 0 }, code.copies.size()))
            order.push_back(static_cast<uint32_t>(number));
        std::ranges::sort(order, {}, [&code](uint32_t copy) { return code.copies[copy].start; });
        // Asked in this order, dead code is looked through once, however many copies are in it.
        auto from = uint32_t { 0 };
        auto stop = uint32_t { 0 };
        for (auto const number: order)
        {
            auto& copy = code.copies[number];
            if (copy.start == InlinedCopy::NoStart)
                break;
            auto const begin =
                copy.start < setUpEnd && isWithin(copy.ranges, setUpEnd) ? setUpEnd : copy.start;
            if (begin < from || begin > stop)
            {
                from = begin;
                auto const ordinal = map.ordinalOf({ .function = code.function, .offset = begin });
                stop = begin;
                if (!ordinal.has_value())
                    stop =
                        ordinal.error()
                            .nextStop.transform([](debug::CodeLocation const& next) { return next.offset; })
                            .value_or(InlinedCopy::NoStart);
            }
            copy.start = isWithin(copy.ranges, stop) ? stop : InlinedCopy::NoStart;
        }
    }

    /// Tells for all code of a function which copy is the innermost.
    [[nodiscard]] std::vector<FunctionCode::Owner> ownersOf(FunctionCode const& code)
    {
        /// Code of one copy, that of the copies in it included.
        struct Part
        {
            debug::OffsetRange range {};
            uint16_t depth = 0;
            uint32_t copy = 0;
        };

        auto parts = std::vector<Part> {};
        auto bounds = std::vector<uint32_t> { code.body.begin };
        for (auto const& [number, copy]: core::views::enumerate(code.copies))
            for (auto const& range: copy.ranges)
            {
                // A copy may claim code of another function.
                if (range.begin < code.body.begin || range.end > code.body.end)
                    continue;
                parts.push_back(
                    { .range = range, .depth = copy.depth, .copy = static_cast<uint32_t>(number) });
                bounds.push_back(range.begin);
                bounds.push_back(range.end);
            }
        std::ranges::sort(parts, {}, [](Part const& part) { return part.range.begin; });
        std::ranges::sort(bounds);
        auto const repeated = std::ranges::unique(bounds);
        bounds.erase(repeated.begin(), repeated.end());

        // Of two alike the later one, as InlinedCalls has it.
        auto const isOuter = [](Part const& left, Part const& right) {
            return std::tuple { left.depth, left.copy } < std::tuple { right.depth, right.copy };
        };
        auto open = std::priority_queue<Part, std::vector<Part>, decltype(isOuter)> { isOuter };
        auto owners = std::vector<FunctionCode::Owner> {};
        auto next = parts.begin();
        for (auto const begin: bounds)
        {
            while (next != parts.end() && next->range.begin == begin)
                open.push(*next++);
            while (!open.empty() && open.top().range.end <= begin)
                open.pop();
            auto const copy = open.empty() ? FunctionCode::Itself : open.top().copy;
            if (owners.empty() || owners.back().copy != copy)
                owners.push_back({ .begin = begin, .copy = copy });
        }
        owners.shrink_to_fit();
        return owners;
    }

    /// The name that the module's name section has for a function; empty if it has none.
    [[nodiscard]] std::string nameInModule(uint32_t function, debug::CodeMap const& map)
    {
        constexpr auto Functions = uint8_t { 1 };
        auto const sections = map.customSections();
        auto const section = std::ranges::find(sections, binary::NameSectionName, &api::CustomSection::name);
        if (section == sections.end())
            return {};
        // Neither the section an error would name nor the count matters here.
        auto counters = dwarf::ReadCounters {};
        auto reader = dwarf::ByteReader { section->bytes, dwarf::SectionId::Info, counters };
        while (!reader.atEnd())
        {
            auto const id = reader.readU8();
            auto part = reader.readUleb().and_then([&reader](uint64_t size) { return reader.take(size); });
            if (!id.has_value() || !part.has_value())
                return {};
            if (*id != Functions)
                continue;
            // The functions rise, and each takes bytes, so whatever the count says, this ends.
            static_cast<void>(part->readUleb().has_value());
            while (!part->atEnd())
            {
                auto const index = part->readUleb();
                auto const name =
                    part->readUleb().and_then([&part](uint64_t size) { return part->readBytes(size); });
                if (!index.has_value() || !name.has_value() || *index > function)
                    return {};
                if (*index == function)
                    return std::string { reinterpret_cast<char const*>(name->data()),
                                         std::min<std::size_t>(name->size(), LongestName) };
            }
        }
        return {};
    }

    /// The copies inlined in a function. Where they cannot be read to their end there are none, and all code
    /// counts as the function's own: with some left out, it would count as that of the wrong copy.
    [[nodiscard]] std::vector<InlinedCopy> copiesIn(dwarf::Entry const& function,
                                                    debug::CodeMap const& map,
                                                    ReadMeter const& meter)
    {
        /// A copy around the entry the walk is at.
        struct Open
        {
            uint16_t depth = 0;
            uint32_t copy = 0;
        };

        auto copies = std::vector<InlinedCopy> {};
        auto open = std::vector<Open> {};
        auto rangesLeft = std::size_t { function.unit().limits().addressRanges };
        auto entry = function.next();
        while (entry.has_value() && entry->has_value())
        {
            if (meter.left() == 0 || rangesLeft == 0)
                return {};
            auto const& call = **entry;
            // Whatever the entry is, a block too: what does not lie above it has ended.
            while (!open.empty() && open.back().depth >= call.depth())
                open.pop_back();
            if (call.tag() == Tag::InlinedSubroutine)
            {
                auto ranges = codeOf(call, map);
                if (!ranges.has_value())
                    return {};
                // One without code counts too: it takes memory.
                rangesLeft -= std::min(rangesLeft, std::max(ranges->size(), std::size_t { 1 }));
                auto const number = static_cast<uint32_t>(copies.size());
                copies.push_back(InlinedCopy {
                    .entry = static_cast<uint32_t>(call.offset()),
                    .parent = open.empty() ? FunctionCode::Itself : open.back().copy,
                    .depth = static_cast<uint16_t>(open.size() + 1),
                    .start = startOf(call, *ranges, map),
                    .call = { .file = numberOf(call, At::CallFile), .line = numberOf(call, At::CallLine) },
                    .callColumn = numberOf(call, At::CallColumn),
                    .ranges = *std::move(ranges),
                });
                open.push_back({ .depth = call.depth(), .copy = number });
            }
            entry = call.next();
        }
        if (!entry.has_value())
            return {};
        copies.shrink_to_fit();
        return copies;
    }

} // namespace

std::optional<debug::OffsetRange> codeAt(dwarf::AddressRange const& range, debug::CodeMap const& map) noexcept
{
    auto const section = map.codeSectionOffset();
    if (range.end <= range.begin || range.end > std::numeric_limits<uint32_t>::max() - section)
        return std::nullopt;
    auto const result = clipped(range, section);
    auto const function = map.functionAt(result.begin);
    if (!function.has_value() || result.end > map.bodyOf(*function).value().end)
        return std::nullopt;
    return result;
}

std::vector<debug::OffsetRange> merged(std::vector<debug::OffsetRange> ranges)
{
    std::ranges::sort(ranges, {}, &debug::OffsetRange::begin);
    auto result = std::vector<debug::OffsetRange> {};
    for (auto const& range: ranges)
        if (!result.empty() && range.begin <= result.back().end)
            result.back().end = std::max(result.back().end, range.end);
        else
            result.push_back(range);
    result.shrink_to_fit();
    return result;
}

dwarf::Expected<std::vector<debug::OffsetRange>> codeOf(dwarf::Entry const& entry, debug::CodeMap const& map)
{
    auto const ranges = dwarf::rangesOf(entry);
    if (!ranges.has_value())
        return std::unexpected { ranges.error() };
    auto code = std::vector<debug::OffsetRange> {};
    for (auto const& range: *ranges)
        if (auto const offsets = codeAt(range, map))
            code.push_back(*offsets);
    return merged(std::move(code));
}

bool FunctionCode::hasLines() const noexcept
{
    return std::ranges::any_of(rows, [](SourceRow const& row) { return row.line != 0; });
}

SourceRow const* FunctionCode::rowAt(uint32_t offset) const noexcept
{
    auto const next = std::ranges::upper_bound(rows, offset, {}, &SourceRow::offset);
    return next == rows.begin() || offset >= body.end ? nullptr : &*std::prev(next);
}

uint32_t FunctionCode::copyAt(uint32_t offset) const noexcept
{
    auto const next = std::ranges::upper_bound(owners, offset, {}, &Owner::begin);
    return next == owners.begin() || offset >= body.end ? Itself : std::prev(next)->copy;
}

uint64_t FunctionCode::keptBytes() const noexcept
{
    auto bytes = sizeof(FunctionCode) + name.capacity() + (rows.capacity() * sizeof(SourceRow))
                 + (copies.capacity() * sizeof(InlinedCopy)) + (owners.capacity() * sizeof(Owner));
    for (auto const& copy: copies)
        bytes += copy.ranges.capacity() * sizeof(debug::OffsetRange);
    return bytes;
}

std::vector<CodeFunctions::UnitRange> CodeFunctions::unitRanges(Room const& room,
                                                                ReadMeter const& meter) const
{
    auto const section = _map->codeSectionOffset();
    auto result = std::vector<UnitRange> {};
    // A quarter of a kind's share: a vector that grew may be as large again, and is copied to its size.
    auto rangesLeft = std::min<uint64_t>(_info->units().front().limits().addressRanges,
                                         room.allowance / (4 * sizeof(UnitRange)));
    auto number = uint32_t { 0 };
    for (auto const& unit: _info->units())
    {
        auto const index = number++;
        if (unit.problem().has_value())
            continue;
        auto const root = unit.root();
        if (!root.has_value())
            continue;
        auto ranges = std::optional<std::vector<dwarf::AddressRange>> {};
        if (meter.left() > 0 && tellsRanges(*root))
            if (auto told = dwarf::rangesOf(*root); told.has_value() && told->size() <= rangesLeft)
                ranges = *std::move(told);
        if (!ranges.has_value())
        {
            // It may describe any code: its entries will tell.
            result.push_back(
                { .range = { .begin = 0, .end = std::numeric_limits<uint32_t>::max() }, .unit = index });
            continue;
        }
        rangesLeft -= ranges->size();
        for (auto const& range: *ranges)
            result.push_back({ .range = clipped(range, section), .unit = index });
    }
    result.shrink_to_fit();
    return result;
}

std::shared_ptr<CodeFunctions::UnitFunctions const> CodeFunctions::functionsOf(dwarf::Unit const& unit,
                                                                               Room const& room,
                                                                               ReadMeter const& meter)
{
    auto const key = static_cast<uint32_t>(unit.offset());
    if (auto known = _entries.find(key))
        return known;
    auto functions = std::make_shared<UnitFunctions>();
    auto entry = unit.root().transform([](dwarf::Entry const& root) { return std::optional { root }; });
    // A damaged unit has the functions before the damage.
    while (entry.has_value() && entry->has_value() && functions->size() < unit.limits().addressRanges)
    {
        if (meter.left() == 0)
            return nullptr;
        auto const& current = **entry;
        if (current.tag() == Tag::Subprogram)
            if (auto const code = codeOf(current, *_map); code.has_value() && code->size() == 1)
            {
                auto const function = _map->functionAt(code->front().begin).value();
                auto const first = _map->locationOf(function, 0).value().offset;
                if (code->front().begin <= first)
                    functions->push_back({
                        .function = function,
                        .entry = static_cast<uint32_t>(current.offset()),
                        .match = code->front().end == _map->bodyOf(function).value().end ? Match::Whole
                                                                                         : Match::Start,
                    });
            }
        entry = current.next();
    }
    std::ranges::sort(*functions, {}, [](FunctionEntry const& each) {
        return std::tuple { each.function, each.match == Match::Whole ? 0 : 1, each.entry };
    });
    functions->shrink_to_fit();
    _entries.keep(key,
                  functions,
                  sizeof(UnitFunctions) + (functions->capacity() * sizeof(FunctionEntry)),
                  room.allowance);
    return functions;
}

std::optional<CodeFunctions::FunctionEntry> CodeFunctions::entryIn(dwarf::Unit const& unit,
                                                                   uint32_t function,
                                                                   Room const& room,
                                                                   ReadMeter const& meter)
{
    auto const functions = functionsOf(unit, room, meter);
    if (functions == nullptr)
        return std::nullopt;
    auto const row = std::ranges::lower_bound(*functions, function, {}, &FunctionEntry::function);
    return row != functions->end() && row->function == function ? std::optional { *row } : std::nullopt;
}

std::shared_ptr<FunctionCode const> CodeFunctions::find(uint32_t function,
                                                        Room const& room,
                                                        ReadMeter const& meter)
{
    if (auto known = _functions.find(function))
        return known;
    auto const body = _map->bodyOf(function);
    if (!body.has_value())
        return nullptr;
    if (!_units.has_value())
        _units = unitRanges(room, meter);

    // The units that may describe it, in their order.
    auto const first = _map->locationOf(function, 0).value().offset;
    auto units = std::vector<dwarf::Unit const*> {};
    for (auto const& each: *_units)
        if (each.range.begin <= first && first < each.range.end)
            if (auto const* const unit = &_info->units()[each.unit]; units.empty() || units.back() != unit)
                units.push_back(unit);

    auto result = std::make_shared<FunctionCode>();
    result->function = function;
    result->body = *body;
    if (meter.left() > 0)
        result->table = room.rowsOf(function, [&result](FunctionLines const& lines) {
            result->rows.assign(lines.rows.begin(), lines.rows.end());
        });

    // The rows tell the unit. Without them there may still be a name, best from an entry of just this code.
    auto described = std::optional<FunctionEntry> {};
    for (auto const* const unit: units)
    {
        if (described.has_value() && described->match == Match::Whole)
            break;
        if (result->table.has_value() && room.lines->tableOf(*unit) != result->table)
            continue;
        auto const entry = entryIn(*unit, function, room, meter);
        if (entry.has_value() && (!described.has_value() || entry->match > described->match))
            described = entry;
    }

    if (described.has_value())
        if (auto const entry = _info->entryAt(described->entry); entry.has_value())
        {
            result->name = meter.left() > 0 ? _names->functionName(*entry) : Names::shortName(*entry);
            // The parts of another compilation lie elsewhere.
            if (described->match == Match::Whole)
            {
                result->entry = *entry;
                result->copies = copiesIn(*entry, *_map, meter);
                moveStartsToStops(*result, *_map);
                if (!result->copies.empty())
                    result->owners = ownersOf(*result);
            }
        }
    if (result->name.empty())
        result->name = nameInModule(function, *_map);
    if (meter.left() > 0)
        _functions.keep(function, result, result->keptBytes(), room.allowance);
    return result;
}

} // namespace isoline::symbols::detail
