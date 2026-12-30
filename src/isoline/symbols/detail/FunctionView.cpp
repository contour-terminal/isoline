// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/FunctionView.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/binary/Module.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/LineTable.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/Target.hpp>
#include <isoline/symbols/detail/CodeFunctions.hpp>
#include <isoline/symbols/detail/FunctionIndex.hpp>
#include <isoline/symbols/detail/LineIndex.hpp>
#include <isoline/symbols/detail/Names.hpp>
#include <isoline/symbols/detail/QualifiedName.hpp>
#include <isoline/symbols/detail/ReadMeter.hpp>
#include <isoline/symbols/detail/RecentlyUsed.hpp>
#include <isoline/symbols/detail/SourceFiles.hpp>
#include <isoline/symbols/detail/Steps.hpp>
#include <isoline/symbols/detail/VariableSource.hpp>

namespace isoline::symbols::detail
{

namespace
{

    using dwarf::Tag;

    /// What BreakpointPlaces::detail says where a person gave a function with its parameters.
    constexpr auto ParametersIgnored =
        std::string_view { "the parameters were not looked at: these are all functions of the name" };

    /// The line of a row; line 0 for none.
    [[nodiscard]] FileLine lineOf(SourceRow const* row) noexcept
    {
        return row != nullptr ? FileLine { .file = row->file, .line = row->line } : FileLine {};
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

    /// The line a frame stands on, which for one that a copy is inlined in is that of the call.
    /// @param frame The number of a copy that @p offset lies in, or FunctionCode::Itself.
    [[nodiscard]] FileLine lineSeenFrom(FunctionCode const& code, uint32_t frame, uint32_t offset) noexcept
    {
        auto line = lineOf(code.rowAt(offset));
        auto copy = code.copyAt(offset);
        while (copy != frame && copy != FunctionCode::Itself)
        {
            line = code.copies[copy].call;
            copy = code.copies[copy].parent;
        }
        return line;
    }

    /// A call right before an instruction.
    struct CallBefore
    {
        uint32_t offset = 0;               ///< Its module offset.
        std::optional<uint32_t> callee {}; ///< The function called; nothing if a table or reference tells it.
    };

    /// The call that ends where the instruction at @p offset begins; nothing if there is none.
    [[nodiscard]] std::optional<CallBefore> callBefore(binary::Function const& code, uint32_t offset)
    {
        auto const& offsets = code.instructionOffsets;
        auto const here = std::ranges::lower_bound(offsets, offset);
        if (here == offsets.begin() || here == offsets.end() || *here != offset)
            return std::nullopt;
        auto const index = static_cast<std::size_t>(here - offsets.begin()) - 1;
        auto const& call = code.body[index];
        switch (call.opcode)
        {
            case binary::Opcode::Call: return CallBefore { .offset = offsets[index], .callee = call.a };
            case binary::Opcode::CallIndirect:
            case binary::Opcode::CallRef: return CallBefore { .offset = offsets[index] };
            default: return std::nullopt;
        }
    }

    /// Whether an instruction is the start of a copy: of the innermost one it is in, or of one around that.
    [[nodiscard]] bool isAtStart(FunctionCode const& code, uint32_t innermost, uint32_t offset) noexcept
    {
        auto copy = innermost;
        while (copy != FunctionCode::Itself && code.copies[copy].start != offset)
            copy = code.copies[copy].parent;
        return copy != FunctionCode::Itself;
    }

    /// Whether a copy is another one or around it; the function itself is around all.
    [[nodiscard]] bool isAround(FunctionCode const& code, uint32_t copy, uint32_t inner) noexcept
    {
        while (inner != copy && inner != FunctionCode::Itself)
            inner = code.copies[inner].parent;
        return inner == copy;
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

/// The paths of files by their numbers, for as long as a question takes: the header of a line table is read
/// once for all of its files, and no more once the question's meter is spent.
class FunctionView::PathsOfFiles
{
  public:
    PathsOfFiles(Room const& room, ReadMeter const& meter) noexcept:
        _lines { room.lines }, _allowance { room.allowance }, _meter { &meter }
    {
    }

    /// The path of a file; nothing if it is not known.
    [[nodiscard]] std::optional<std::string> const& of(uint32_t table, uint32_t number)
    {
        auto const [path, isNew] = _paths.try_emplace(std::pair { table, number });
        if (isNew)
            path->second = read(table, number);
        return path->second;
    }

    /// Where a line of a function is; nothing for line 0, and for a file whose path is not known.
    [[nodiscard]] std::optional<SourcePosition> of(FunctionCode const& code,
                                                   FileLine const& line,
                                                   uint32_t column)
    {
        if (line.line == 0 || !code.table.has_value())
            return std::nullopt;
        return of(*code.table, line.file).transform([&](std::string const& path) {
            return SourcePosition { .path = path, .line = line.line, .column = column };
        });
    }

    /// Whether two lines of a function are one. A table may have a file under two numbers.
    [[nodiscard]] bool isSame(FunctionCode const& code, FileLine const& left, FileLine const& right)
    {
        if (left == right)
            return left.line != 0;
        if (left.line != right.line || left.line == 0 || !code.table.has_value())
            return false;
        // A line may be there under very many numbers, whose paths are not kept.
        auto const [isOne, isNew] = _same.try_emplace(std::tuple { *code.table, left.file, right.file });
        if (isNew)
        {
            auto const& path = of(*code.table, right.file);
            isOne->second = path.has_value() && path == read(*code.table, left.file);
        }
        return isOne->second;
    }

  private:
    [[nodiscard]] std::optional<std::string> read(uint32_t table, uint32_t number)
    {
        auto header = _headers.find(table);
        if (header == nullptr)
        {
            if (_lines == nullptr || _meter->left() == 0)
                return std::nullopt;
            auto decoded = _lines->headerOf(table);
            if (!decoded.has_value())
                return std::nullopt; // uncovered(read-before)
            header = std::make_shared<dwarf::LineTable const>(*std::move(decoded));
            _headers.keep(table,
                          header,
                          sizeof(dwarf::LineTable) + (header->files().size() * sizeof(dwarf::LineFile)),
                          _allowance);
        }
        return _lines->pathOf(*header, number);
    }

    LineIndex const* _lines;
    uint64_t _allowance; ///< What the headers may take.
    ReadMeter const* _meter;
    RecentlyUsed<dwarf::LineTable> _headers;
    std::map<std::pair<uint32_t, uint32_t>, std::optional<std::string>> _paths;
    /// Whether two files of a table are one: by the table and their numbers.
    std::map<std::tuple<uint32_t, uint32_t, uint32_t>, bool> _same;
};

FunctionView::FunctionView(dwarf::DebugInfo const& info,
                           debug::CodeMap const& map,
                           Names& names,
                           FunctionLimits const& limits):
    _info { &info }, _map { &map }, _limits { limits }, _functions { info, map, names }
{
}

void FunctionView::readNames(uint64_t allowance)
{
    if (!_index.has_value())
        _index = FunctionIndex::of(*_info, ReadMeter { _info->counters(), _limits.nameBudget }, allowance);
}

NamesInUnits FunctionView::named(QualifiedName const& name) const
{
    auto const failure = _index->lostValue(name);
    return { .values = _index->values(name),
             .functions = _index->candidates(name),
             .missed = failure.has_value() ? std::format("not all names of the program were read: {}",
                                                         dwarf::describe(*failure))
                                           : std::string {} };
}

NamedPlaces FunctionView::typesNamed(std::span<std::string_view const> path) const
{
    return { .places = _index->types(path),
             .extent = path.empty() || _index->mayLackType(path.back()) ? SearchExtent::Partly
                                                                        : SearchExtent::Whole };
}

std::optional<uint32_t> FunctionView::scopeOfType(std::string_view name, uint64_t place) const
{
    return _index.has_value() ? _index->scopeOfType(name, place) : std::nullopt;
}

bool FunctionView::isMeant(std::string_view typed, dwarf::Entry const& function)
{
    auto& names = _functions.names();
    auto const index = names.indexOf(function.unit());
    // What a person copied may have the compiler's way of writing arguments, `std::__2::vector<3UL>`.
    auto const wanted = std::array {
        QualifiedName { typed },
        QualifiedName { plainName(
            typed, index != nullptr ? index->inlineNamespaces() : std::span<std::string const> {}) },
    };
    return std::ranges::any_of(
        std::array {
            std::pair { DefaultArguments::Hidden, InlineNamespaces::LeftOut },
            std::pair { DefaultArguments::Hidden, InlineNamespaces::Written },
            std::pair { DefaultArguments::Shown, InlineNamespaces::LeftOut },
        },
        [&](auto const& how) {
            auto const name = QualifiedName { names.functionName(function, how.first, how.second) };
            return std::ranges::any_of(wanted,
                                       [&name](QualifiedName const& each) { return each.fits(name); });
        });
}

std::expected<BreakpointPlaces, SymbolError> FunctionView::placesOfFunction(std::string_view name,
                                                                            Room const& room)
{
    auto const wanted = QualifiedName { name };
    auto const meter = ReadMeter { _info->counters(), _limits.readBudget };
    auto failure = _index->firstFailure();
    auto stops = std::map<std::pair<uint32_t, uint32_t>, SourcePosition> {};
    auto positions = std::set<std::pair<std::string, uint32_t>> {};
    auto paths = PathsOfFiles { room, meter };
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
            continue; // uncovered(read-before)
        // Most entries of a name in a header are those of dropped code, which costs less to see.
        auto const ranges = codeOf(*entry, *_map);
        if (!ranges.has_value() || ranges->empty() || !isMeant(name, *entry))
            continue;
        auto const function = _map->functionAt(ranges->front().begin).value();
        auto const code = _functions.find(function, room, meter);
        auto stop = std::optional<uint32_t> {};
        auto frame = FunctionCode::Itself;
        if (entry->tag() == Tag::Subprogram)
            stop = stopIn(*code, *_map);
        else
        {
            // Not there: the entry of another unit than the one the function is taken from, which has its
            // own.
            auto const copy = std::ranges::find(code->copies, place, &InlinedCopy::entry);
            if (copy != code->copies.end())
            {
                frame = static_cast<uint32_t>(copy - code->copies.begin());
                stop = stopIn(*code, frame, *_map);
            }
        }
        if (!stop.has_value() || stops.contains({ function, *stop }))
            continue;
        // Another call may be inlined right there: the line is that of the function asked for.
        auto const position =
            paths.of(*code, lineSeenFrom(*code, frame, *stop), 0).value_or(SourcePosition {});
        positions.emplace(position.path, position.line);
        stops.emplace(std::pair { function, *stop }, position);
    }
    auto detail =
        failure.transform([](dwarf::Error const& each) { return dwarf::describe(each); }).value_or("");
    if (wanted.parameters() == Parameters::Given && !stops.empty())
        detail.append(detail.empty() ? "" : "; ").append(ParametersIgnored);
    if (stops.empty())
        return std::unexpected { SymbolError { .code = SymbolErrorCode::NoSuchFunction,
                                               .detail = std::move(detail) } };
    auto result = BreakpointPlaces { .detail = std::move(detail) };
    // The positions are by file, then by line.
    if (positions.begin()->first == positions.rbegin()->first)
        result.position = { .path = positions.begin()->first,
                            .line = positions.size() == 1 ? positions.begin()->second : 0 };
    for (auto const& [place, position]: stops)
        result.places.push_back(
            { .location = { .function = place.first, .offset = place.second }, .position = position });
    return result;
}

std::optional<std::string> FunctionView::nameAt(uint64_t address, Room const& room)
{
    auto const section = _map->codeSectionOffset();
    if (address > std::numeric_limits<uint32_t>::max() - section)
        return std::nullopt;
    auto const function = _map->functionAt(section + static_cast<uint32_t>(address));
    if (!function.has_value())
        return std::nullopt;
    auto name = _functions.nameOf(*function, room, ReadMeter { _info->counters(), _limits.readBudget });
    return name.empty() ? std::nullopt : std::optional { std::move(name) };
}

std::vector<LogicalFrame> FunctionView::framesAt(FunctionCode const& code,
                                                 uint32_t offset,
                                                 PathsOfFiles& paths,
                                                 ReadMeter const& meter)
{
    auto frames = std::vector<LogicalFrame> {};
    auto const* const row = code.rowAt(offset);
    auto position = paths.of(code, lineOf(row), row != nullptr ? row->column : 0);
    auto number = code.copyAt(offset);
    auto const pc = offset - _map->codeSectionOffset();
    // Around a frame that runs all others do.
    auto begun = FrameEntry::AtEntry;
    while (number != FunctionCode::Itself)
    {
        auto const& copy = code.copies[number];
        // It was read before.
        auto const entry = _info->entryAt(copy.entry).value();
        // Nor is there a line to show the caller on where the compiler made one copy of several calls.
        if (copy.start != offset || copy.call.line == 0)
            begun = FrameEntry::Inside;
        frames.push_back(LogicalFrame {
            // A name with what it is in may cost a walk over the unit that declares it.
            .function = meter.left() > 0 ? _functions.names().functionName(entry) : Names::shortName(entry),
            .position = std::move(position),
            .inlineDepth = copy.depth,
            .ranges = copy.ranges,
            .entry = begun,
            .token = tokenOf({ .scope = copy.entry,
                               .function = static_cast<uint32_t>(code.entry.value().offset()),
                               .pc = pc }),
        });
        position = paths.of(code, copy.call, copy.callColumn);
        number = copy.parent;
    }
    auto const token = code.entry.transform([pc](dwarf::Entry const& entry) {
        return tokenOf({ .scope = static_cast<uint32_t>(entry.offset()),
                         .function = static_cast<uint32_t>(entry.offset()),
                         .pc = pc });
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
    auto paths = PathsOfFiles { room, meter };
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
            here->second = framesAt(*code, where->offset, paths, meter);
        for (auto const& frame: here->second)
        {
            auto const bytes = sizeof(LogicalFrame) + frame.function.size()
                               + (frame.ranges.size() * sizeof(debug::OffsetRange))
                               + (frame.position.has_value() ? frame.position->path.size() : 0);
            bytesLeft -= std::min<uint64_t>(bytesLeft, bytes);
            frames.push_back(frame);
            frames.back().physicalFrame = index;
            // The others stand in a call that they made.
            if (index > 0)
                frames.back().entry = FrameEntry::Inside;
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

    auto const entries = placeOf(frame.token);
    auto const scope = entries.has_value() ? std::optional<uint64_t> { entries->scope } : std::nullopt;
    auto const innermost = code->copyAt(where.offset);
    auto copy = innermost;
    while (copy != FunctionCode::Itself && code->copies[copy].entry != scope)
        copy = code->copies[copy].parent;
    // A frame that does not stand here is no help: the step is seen from the innermost one.
    auto const isFunction =
        code->entry.transform([](dwarf::Entry const& each) { return each.offset(); }) == scope;
    if (copy == FunctionCode::Itself && !isFunction)
        copy = innermost;

    auto paths = PathsOfFiles { room, meter };
    auto const line = lineSeenFrom(*code, copy, where.offset);
    auto const isLine = [&](FileLine const& each) {
        return paths.isSame(*code, each, line);
    };
    if (kind == debug::ResumeKind::StepOut)
        return copy == FunctionCode::Itself
                   ? StepPlan { .kind = kind }
                   : StepPlan { .kind = debug::ResumeKind::StepOver,
                                .within = codeOfStep(*code, copy, StepWay::Out, isLine) };
    if (!code->hasLines())
        return { .kind = kind };
    auto const way = kind == debug::ResumeKind::StepIn ? StepWay::In : StepWay::Over;
    return { .kind = kind, .within = codeOfStep(*code, copy, way, isLine) };
}

std::optional<StepPlan> FunctionView::finishStep(debug::CodeLocation const& where,
                                                 debug::ResumeKind kind,
                                                 SteppedFrame begunIn,
                                                 Room const& room)
{
    if (kind != debug::ResumeKind::StepIn && kind != debug::ResumeKind::StepOver
        && kind != debug::ResumeKind::StepOut)
        return std::nullopt;
    auto const meter = ReadMeter { _info->counters(), _limits.readBudget };
    auto const code = _functions.find(where.function, room, meter);
    if (code == nullptr)
        return std::nullopt;
    // Without source: a step in goes on until this function calls another or returns. What the compiler made
    // to stand between two functions is nothing to show to any other step either.
    if (!code->hasLines())
    {
        if (kind == debug::ResumeKind::StepIn)
            return StepPlan { .kind = kind, .within = { code->body } };
        return code->rows.empty() ? std::nullopt
                                  : std::optional { StepPlan { .kind = debug::ResumeKind::StepOver,
                                                               .within = { code->body } } };
    }
    if (auto const prologue = prologueOf(code->lines());
        prologue.has_value() && prologue->begin <= where.offset && where.offset < prologue->end)
        return StepPlan { .kind = debug::ResumeKind::StepOver, .within = { *prologue } };

    // Else it may stand behind a call that returned, in the middle of whatever the compiler put there.
    auto const decoded = _map->codeOf(where.function);
    auto const call = decoded.has_value() ? callBefore(decoded->get(), where.offset) : std::nullopt;
    auto const copy = code->copyAt(where.offset);
    auto const* const row = code->rowAt(where.offset);
    if (!call.has_value() || row == nullptr || isAtStart(*code, copy, where.offset))
        return std::nullopt;
    auto paths = PathsOfFiles { room, meter };
    auto const line = lineOf(code->rowAt(call->offset));
    if (paths.isSame(*code, lineOf(row), line))
    {
        // A step in that only came through a function without source is where it began.
        auto const isUnseen = kind == debug::ResumeKind::StepIn && call->callee.has_value()
                              && _map->bodyOf(*call->callee).has_value()
                              && !_functions.find(*call->callee, room, meter)->hasLines();
        if (!isUnseen)
            return std::nullopt;
        auto const isLine = [&](FileLine const& each) {
            return paths.isSame(*code, each, line);
        };
        return StepPlan { .kind = kind, .within = codeOfStep(*code, copy, StepWay::In, isLine) };
    }
    // The optimiser may have put a piece of another inlined copy here, whose call is over or yet to come. A
    // step in shows its statement; any other that came back from the call goes on to the next one of the code
    // that the call is in. One that went over the call may be in that copy itself, whose own lines these are.
    auto const caller = code->copyAt(call->offset);
    if (begunIn == SteppedFrame::Ended && kind != debug::ResumeKind::StepIn && !isAround(*code, copy, caller))
        return StepPlan { .kind = debug::ResumeKind::StepOver,
                          .within = codeOfStep(
                              *code, caller, StepWay::Over, [](FileLine const&) { return false; }) };
    if (row->line != 0 && holds(row->flags, dwarf::LineFlags::IsStatement))
        return std::nullopt;
    // A step in still shows whatever begins a statement, in inlined copies and in functions called from here.
    auto const isIn = kind == debug::ResumeKind::StepIn;
    return StepPlan { .kind = isIn ? kind : debug::ResumeKind::StepOver,
                      .within =
                          codeOfStep(*code, copy, isIn ? StepWay::In : StepWay::Over, [](FileLine const&) {
                              return false;
                          }) };
}

} // namespace isoline::symbols::detail
