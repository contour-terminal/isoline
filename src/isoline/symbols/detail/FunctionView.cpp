// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/FunctionView.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <map>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/LineTable.hpp>
#include <isoline/symbols/LineIndex.hpp>
#include <isoline/symbols/SourceFiles.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/Target.hpp>
#include <isoline/symbols/detail/CodeFunctions.hpp>
#include <isoline/symbols/detail/FunctionIndex.hpp>
#include <isoline/symbols/detail/QualifiedName.hpp>
#include <isoline/symbols/detail/ReadMeter.hpp>
#include <isoline/symbols/detail/Steps.hpp>

namespace isoline::symbols::detail
{

namespace
{

    using dwarf::At;
    using dwarf::Tag;

    /// The groups of variables of every frame, in the order to show them.
    struct ScopeRow
    {
        std::string_view name;
        ScopeKind kind;
    };

    constexpr auto Scopes = std::to_array<ScopeRow>({
        { .name = "Arguments", .kind = ScopeKind::Arguments },
        { .name = "Locals", .kind = ScopeKind::Locals },
        { .name = "Statics", .kind = ScopeKind::Statics },
    });

    [[nodiscard]] FrameToken tokenOf(FrameEntries const& entries) noexcept
    {
        // Places in a section take 32 bits.
        return { .first = (entries.function << 32U) | entries.scope, .second = entries.pc };
    }

    /// A number an entry has; nothing for none, and for one beyond 32 bits.
    [[nodiscard]] std::optional<uint32_t> numberOf(dwarf::Entry const& entry, At name)
    {
        auto const attribute = entry.attribute(name);
        if (!attribute.has_value() || !attribute->has_value())
            return std::nullopt;
        auto const number = (*attribute)->asUnsigned();
        if (!number.has_value() || *number > std::numeric_limits<uint32_t>::max())
            return std::nullopt;
        return static_cast<uint32_t>(*number);
    }

    /// The first instruction of a function from @p offset on that the debugger can stop at.
    [[nodiscard]] std::optional<uint32_t> stopFrom(debug::CodeMap const& map,
                                                   uint32_t function,
                                                   uint32_t offset)
    {
        auto const ordinal = map.ordinalOf({ .function = function, .offset = offset });
        if (ordinal.has_value())
            return offset;
        return ordinal.error().nextStop.transform(
            [](debug::CodeLocation const& next) { return next.offset; });
    }

    /// Where to stop for a function: behind its prologue.
    [[nodiscard]] std::optional<uint32_t> stopIn(FunctionCode const& code, debug::CodeMap const& map)
    {
        auto const prologue = prologueOf(code.lines());
        auto const behind = prologue.has_value() ? stopFrom(map, code.function, prologue->end) : std::nullopt;
        return behind.has_value() ? behind : stopFrom(map, code.function, code.body.begin);
    }

    /// Where to stop for a copy: where its first statement begins, or else its code.
    [[nodiscard]] std::optional<uint32_t> stopIn(FunctionCode const& code,
                                                 uint32_t copy,
                                                 debug::CodeMap const& map)
    {
        auto const& ranges = code.copies[copy].ranges;
        auto const stopWithin = [&](uint32_t from, debug::OffsetRange const& range) {
            return stopFrom(map, code.function, from).and_then([&range](uint32_t stop) {
                return stop < range.end ? std::optional { stop } : std::nullopt;
            });
        };
        for (auto const& range: ranges)
        {
            auto const first = std::ranges::lower_bound(code.rows, range.begin, {}, &SourceRow::offset);
            auto const row = std::find_if(first, code.rows.end(), [&range](SourceRow const& each) {
                return each.offset >= range.end
                       || (each.line != 0 && holds(each.flags, dwarf::LineFlags::IsStatement));
            });
            if (row != code.rows.end() && row->offset < range.end)
                if (auto const stop = stopWithin(row->offset, range))
                    return stop;
        }
        for (auto const& range: ranges)
            if (auto const stop = stopWithin(range.begin, range))
                return stop;
        return std::nullopt;
    }

} // namespace

std::optional<FrameEntries> entriesOf(FrameToken const& token) noexcept
{
    if (token.first == 0)
        return std::nullopt;
    return FrameEntries { .scope = token.first & std::numeric_limits<uint32_t>::max(),
                          .function = token.first >> 32U,
                          .pc = static_cast<uint32_t>(token.second) };
}

/// The paths of files by their numbers. Looking one up reads the header of its table, so they are kept for
/// as long as a question takes.
class FunctionView::PathsOfFiles
{
  public:
    explicit PathsOfFiles(LineIndex const* lines) noexcept: _lines { lines } {}

    /// The path of a file; nothing if it is not known.
    [[nodiscard]] std::optional<std::string> const& of(uint32_t table, uint32_t number)
    {
        auto const [path, isNew] = _paths.try_emplace(std::pair { table, number });
        if (isNew && _lines != nullptr)
            path->second = _lines->pathOf(table, number);
        return path->second;
    }

    /// Where a row of a function is; nothing for code of no line, or of a file whose path is not known.
    [[nodiscard]] std::optional<SourcePosition> of(FunctionCode const& code, SourceRow const* row)
    {
        if (row == nullptr || row->line == 0)
            return std::nullopt;
        return of(code.table.value(), row->file).transform([row](std::string const& path) {
            return SourcePosition { .path = path, .line = row->line, .column = row->column };
        });
    }

    /// Where an inlined copy is called.
    [[nodiscard]] std::optional<SourcePosition> ofCall(dwarf::Entry const& copy)
    {
        auto const line = numberOf(copy, At::CallLine);
        auto const file = numberOf(copy, At::CallFile);
        auto const table = _lines != nullptr ? _lines->tableOf(copy.unit()) : std::nullopt;
        if (!file.has_value() || line.value_or(0) == 0 || !table.has_value())
            return std::nullopt;
        return of(*table, *file).transform([&](std::string const& path) {
            return SourcePosition { .path = path,
                                    .line = *line,
                                    .column = numberOf(copy, At::CallColumn).value_or(0) };
        });
    }

  private:
    LineIndex const* _lines;
    std::map<std::pair<uint32_t, uint32_t>, std::optional<std::string>> _paths;
};

FunctionView::FunctionView(dwarf::DebugInfo const& info,
                           debug::CodeMap const& map,
                           FunctionLimits const& limits):
    _info { &info },
    _map { &map },
    _limits { limits },
    _functions { info, map, limits.readBudget, limits.nameBytes }
{
}

void FunctionView::readNames(uint64_t allowance)
{
    if (!_index.has_value())
        _index = FunctionIndex::of(*_info, ReadMeter { _info->counters(), _limits.nameBudget }, allowance);
}

std::expected<BreakpointPlaces, SymbolError> FunctionView::placesOfFunction(std::string_view name,
                                                                            Room const& room)
{
    auto const wanted = QualifiedName { name };
    auto const meter = ReadMeter { _info->counters(), _limits.readBudget };
    auto failure = _index->firstFailure();
    auto stops = std::set<std::pair<uint32_t, uint32_t>> {};
    auto positions = std::set<std::pair<std::string, uint32_t>> {};
    auto paths = PathsOfFiles { room.lines };
    for (auto const place: _index->candidates(wanted))
    {
        if (meter.left() == 0)
        {
            failure = dwarf::Error { .code = dwarf::ErrorCode::LimitReached,
                                     .section = dwarf::SectionId::Info,
                                     .offset = place };
            break;
        }
        auto const entry = _info->entryAt(place);
        if (!entry.has_value())
            continue;
        // Most entries of a name in a header are those of dropped code, which costs less to see.
        auto const ranges = codeOf(*entry, *_map);
        if (!ranges.has_value() || ranges->empty()
            || !wanted.fits(QualifiedName { _functions.names().functionName(*entry) }))
            continue;
        auto const function = _map->functionAt(ranges->front().begin).value();
        auto const code = _functions.find(function, room, meter);
        auto stop = std::optional<uint32_t> {};
        if (entry->tag() == Tag::Subprogram)
            stop = stopIn(*code, *_map);
        else
        {
            // Not there: the entry of another unit than the one the function is taken from, which has its
            // own.
            auto const copy = std::ranges::find(code->copies, place, &InlinedCopy::entry);
            if (copy != code->copies.end())
                stop = stopIn(*code, static_cast<uint32_t>(copy - code->copies.begin()), *_map);
        }
        if (!stop.has_value() || !stops.emplace(function, *stop).second)
            continue;
        auto const position = paths.of(*code, code->rowAt(*stop)).value_or(SourcePosition {});
        positions.emplace(position.path, position.line);
    }
    auto detail =
        failure.transform([](dwarf::Error const& each) { return dwarf::describe(each); }).value_or("");
    if (stops.empty())
        return std::unexpected { SymbolError { .code = SymbolErrorCode::NoSuchFunction,
                                               .detail = std::move(detail) } };
    auto result = BreakpointPlaces { .detail = std::move(detail) };
    // The positions are by file, then by line.
    if (positions.begin()->first == positions.rbegin()->first)
        result.position = { .path = positions.begin()->first,
                            .line = positions.size() == 1 ? positions.begin()->second : 0 };
    for (auto const& [function, offset]: stops)
        result.places.push_back({ .function = function, .offset = offset });
    return result;
}

std::vector<LogicalFrame> FunctionView::framesAt(FunctionCode const& code,
                                                 uint32_t offset,
                                                 PathsOfFiles& paths)
{
    auto frames = std::vector<LogicalFrame> {};
    auto position = paths.of(code, code.rowAt(offset));
    auto number = code.copyAt(offset);
    auto const pc = offset - _map->codeSectionOffset();
    while (number != FunctionCode::Itself)
    {
        auto const& copy = code.copies[number];
        // It was read before.
        auto const entry = _info->entryAt(copy.entry).value();
        frames.push_back(LogicalFrame {
            .function = _functions.names().functionName(entry),
            .position = std::move(position),
            .inlineDepth = copy.depth,
            .ranges = copy.ranges,
            .token = tokenOf({ .scope = copy.entry, .function = code.entry.value().offset(), .pc = pc }),
        });
        position = paths.ofCall(entry);
        number = copy.parent;
    }
    auto const token = code.entry.transform([pc](dwarf::Entry const& entry) {
        return tokenOf({ .scope = entry.offset(), .function = entry.offset(), .pc = pc });
    });
    frames.push_back(LogicalFrame {
        .function = code.name,
        .position = std::move(position),
        .ranges = { code.body },
        .token = token.value_or(FrameToken {}),
    });
    return frames;
}

std::vector<LogicalFrame> FunctionView::stack(IStack const& physical, Room const& room)
{
    auto const meter = ReadMeter { _info->counters(), _limits.readBudget };
    auto paths = PathsOfFiles { room.lines };
    // A recursion has the same places again and again.
    auto known = std::map<std::pair<uint32_t, uint32_t>, std::vector<LogicalFrame>> {};
    auto bytesLeft = _limits.answerBytes;
    auto frames = std::vector<LogicalFrame> {};
    for (auto const index: std::views::iota(0U, physical.count()))
    {
        auto const where = physical.locationOf(index);
        auto const code =
            where.has_value() && bytesLeft > 0 ? _functions.find(where->function, room, meter) : nullptr;
        // Beyond what the answer may take, a frame is one without source.
        if (code == nullptr)
        {
            frames.push_back(LogicalFrame { .physicalFrame = index });
            continue;
        }
        auto const [here, isNew] = known.try_emplace(std::pair { where->function, where->offset });
        if (isNew)
            here->second = framesAt(*code, where->offset, paths);
        for (auto const& frame: here->second)
        {
            auto const bytes = sizeof(LogicalFrame) + frame.function.size()
                               + (frame.ranges.size() * sizeof(debug::OffsetRange))
                               + (frame.position.has_value() ? frame.position->path.size() : 0);
            bytesLeft -= std::min<uint64_t>(bytesLeft, bytes);
            frames.push_back(frame);
            frames.back().physicalFrame = index;
        }
    }
    return frames;
}

std::optional<debug::OffsetRange> FunctionView::prologueAt(debug::CodeLocation const& where, Room const& room)
{
    auto const meter = ReadMeter { _info->counters(), _limits.readBudget };
    auto const code = _functions.find(where.function, room, meter);
    if (code == nullptr)
        return std::nullopt;
    auto const prologue = prologueOf(code->lines());
    auto const isInside =
        prologue.has_value() && prologue->begin <= where.offset && where.offset < prologue->end;
    return isInside ? prologue : std::nullopt;
}

StepPlan FunctionView::stepPlan(LogicalFrame const& frame,
                                debug::CodeLocation const& where,
                                debug::ResumeKind kind,
                                Room const& room)
{
    auto const isByLine = kind == debug::ResumeKind::StepIn || kind == debug::ResumeKind::StepOver;
    if (!isByLine && kind != debug::ResumeKind::StepOut)
        return { .kind = kind };
    auto const meter = ReadMeter { _info->counters(), _limits.readBudget };
    auto const code = _functions.find(where.function, room, meter);
    if (code == nullptr)
        return { .kind = kind };

    // The frame's number, and that of the copy in it that the guest stands in, if the frame is not the
    // innermost.
    auto const entries = entriesOf(frame.token);
    auto const scope = entries.has_value() ? std::optional { entries->scope } : std::nullopt;
    auto copy = code->copyAt(where.offset);
    auto inner = std::optional<uint32_t> {};
    auto const isFrame = [&](uint32_t number) {
        return number != FunctionCode::Itself && code->copies[number].entry == scope;
    };
    auto const innermost = copy;
    while (copy != FunctionCode::Itself && !isFrame(copy))
    {
        inner = copy;
        copy = code->copies[copy].parent;
    }
    // A frame that does not stand here is no help: the step is seen from the innermost one.
    auto const isFunction =
        code->entry.transform([](dwarf::Entry const& each) { return each.offset(); }) == scope;
    if (copy == FunctionCode::Itself && !isFunction)
    {
        copy = innermost;
        inner = std::nullopt;
    }

    if (kind == debug::ResumeKind::StepOut)
        return copy == FunctionCode::Itself
                   ? StepPlan { .kind = kind }
                   : StepPlan { .kind = debug::ResumeKind::StepOver, .within = codeOfCopy(*code, copy) };
    if (code->rows.empty())
        return { .kind = kind };

    auto paths = PathsOfFiles { room.lines };
    auto const* const row = code->rowAt(where.offset);
    auto const position = inner.has_value() ? paths.ofCall(_info->entryAt(code->copies[*inner].entry).value())
                                            : paths.of(*code, row);
    // A table may have a file under two numbers. One whose path is not known is told by its number.
    auto const isLine = [&](SourceRow const& each) {
        if (position.has_value())
            return each.line == position->line && paths.of(*code->table, each.file) == position->path;
        return !inner.has_value() && row != nullptr && row->line != 0 && each.line == row->line
               && each.file == row->file;
    };
    auto const inlined = kind == debug::ResumeKind::StepIn ? InlinedCode::StopIn : InlinedCode::PassOver;
    return { .kind = kind, .within = codeOfLine(*code, copy, isLine, inlined) };
}

std::vector<Scope> FunctionView::scopes(LogicalFrame const& frame)
{
    auto scopes = std::vector<Scope> {};
    if (entriesOf(frame.token).has_value())
        for (auto const& row: Scopes)
            scopes.push_back(Scope { .name = std::string { row.name },
                                     .kind = row.kind,
                                     .token = { .first = std::to_underlying(row.kind) } });
    return scopes;
}

} // namespace isoline::symbols::detail
