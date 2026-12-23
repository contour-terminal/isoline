// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/DwarfSymbols.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <numeric>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/api/Types.hpp>
#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/dwarf/ByteReader.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/Target.hpp>
#include <isoline/symbols/detail/CodeFunctions.hpp>
#include <isoline/symbols/detail/FunctionSearch.hpp>
#include <isoline/symbols/detail/FunctionUnits.hpp>
#include <isoline/symbols/detail/FunctionView.hpp>
#include <isoline/symbols/detail/InlinedCalls.hpp>
#include <isoline/symbols/detail/LineIndex.hpp>
#include <isoline/symbols/detail/LinePlaces.hpp>
#include <isoline/symbols/detail/Names.hpp>
#include <isoline/symbols/detail/ReadMeter.hpp>
#include <isoline/symbols/detail/SourceFiles.hpp>
#include <isoline/symbols/detail/VariableSource.hpp>
#include <isoline/symbols/detail/Variables.hpp>

namespace isoline::symbols
{

namespace
{

    /// The kinds of decoded things that share the memory: the rows of line tables, inlined calls, names, and
    /// what is known of functions.
    constexpr auto Kinds = 3 + detail::CodeFunctions::Kinds;

    /// The custom section that names the file with the debug information of a module.
    constexpr auto ExternalSection = std::string_view { "external_debug_info" };

    /// What BreakpointPlaces::detail says where copies of a line cannot be told apart.
    constexpr auto UnknownCopies = std::string_view {
        "inlined copies are not told apart, so there may be more places than needed, or some missing"
    };

    /// The name in a section ExternalSection: its length and its bytes; nothing if it is malformed.
    [[nodiscard]] std::optional<std::string> externalName(std::span<std::byte const> section)
    {
        // Neither the section an error would name nor the count matters here.
        auto counters = dwarf::ReadCounters {};
        auto reader = dwarf::ByteReader { section, dwarf::SectionId::Info, counters };
        auto const name =
            reader.readUleb().and_then([&reader](uint64_t size) { return reader.readBytes(size); });
        if (!name.has_value() || name->empty())
            return std::nullopt;
        return std::string { reinterpret_cast<char const*>(name->data()), name->size() };
    }

    /// What SymbolError::detail says of @p failure: nothing if there was none.
    [[nodiscard]] std::string detailOf(std::optional<dwarf::Error> const& failure)
    {
        return failure.has_value() ? dwarf::describe(*failure) : std::string {};
    }

    /// The failure of opening debug information.
    [[nodiscard]] SymbolError openingError(dwarf::Error const& cause)
    {
        switch (cause.code)
        {
            case dwarf::ErrorCode::NoSection: return { .code = SymbolErrorCode::NoDebugInformation };
            case dwarf::ErrorCode::LimitReached:
                return { .code = SymbolErrorCode::TooLarge, .detail = dwarf::describe(cause) };
            default: return { .code = SymbolErrorCode::Damaged, .detail = dwarf::describe(cause) };
        }
    }

} // namespace

std::expected<std::unique_ptr<DwarfSymbols>, SymbolError> DwarfSymbols::create(debug::CodeMap map,
                                                                               SymbolOptions options)
{
    auto sections = dwarf::Sections {};
    auto external = std::optional<std::string> {};
    for (auto const& custom: map.customSections())
    {
        auto const section = dwarf::sectionOf(custom.name);
        // Of two sections with one name the first counts.
        if (section.has_value() && sections[*section].empty())
            sections[*section] = custom.bytes;
        else if (custom.name == ExternalSection && !external.has_value())
            external = externalName(custom.bytes);
    }
    if (sections[dwarf::SectionId::Info].empty() && external.has_value())
        return std::unexpected { SymbolError { .code = SymbolErrorCode::ExternalDebugInformation,
                                               .files = { std::move(*external) } } };
    // The sections are the module's, which the map keeps.
    return createFrom(std::move(map), sections, std::move(options));
}

std::expected<std::unique_ptr<DwarfSymbols>, SymbolError> DwarfSymbols::createFrom(
    debug::CodeMap map, dwarf::Sections const& sections, SymbolOptions options)
{
    auto info = dwarf::DebugInfo::of(sections, options.limits);
    if (!info.has_value())
        return std::unexpected { openingError(info.error()) };
    if (info->keptBytes() > options.memoryBudget)
        return std::unexpected { SymbolError { .code = SymbolErrorCode::TooLarge } };
    return std::unique_ptr<DwarfSymbols> { new DwarfSymbols {
        std::move(map), *std::move(info), std::move(options) } };
}

DwarfSymbols::DwarfSymbols(debug::CodeMap map, dwarf::DebugInfo info, SymbolOptions options):
    _map { std::move(map) },
    _options { std::move(options) },
    _info { std::move(info) },
    _variables { std::make_unique<detail::VariableSource>(
        _info,
        detail::NameLimits { .unitBytes = _options.readBudget, .keptBytes = _options.memoryBudget / Kinds },
        [this](uint64_t address) { return _functions->nameAt(address, room()); }) },
    _functions { std::make_unique<detail::FunctionView>(
        _info,
        _map,
        _variables->names(),
        detail::FunctionLimits { .readBudget = _options.readBudget,
                                 .nameBudget = _options.nameBudget,
                                 .answerBytes = _options.memoryBudget }) }
{
}

DwarfSymbols::~DwarfSymbols() = default;

std::expected<std::reference_wrapper<LineIndex>, SymbolError> DwarfSymbols::lines()
{
    if (_info.sections()[dwarf::SectionId::Line].empty())
        return std::unexpected { SymbolError {
            .code = SymbolErrorCode::NoCode,
            .detail = dwarf::describe(
                dwarf::Error { .code = dwarf::ErrorCode::NoSection, .section = dwarf::SectionId::Line }) } };
    if (!_lines.has_value())
        _lines = LineIndex::of(_info, _map, _options.prefixes, _options.memoryBudget);
    if (!_lines->has_value())
        return std::unexpected { _lines->error() };
    // Entries read since the last question may have taken memory that was free then.
    shareOut();
    return std::ref(**_lines);
}

void DwarfSymbols::shareOut()
{
    auto const allowed = allowance();
    if (_lines.has_value() && _lines->has_value())
        (*_lines)->trim(allowed);
    _calls.trim(allowed);
    _functions->trim(allowed);
    _variables->trim(allowed);
}

uint64_t DwarfSymbols::fixedBytes() const noexcept
{
    auto bytes = _info.keptBytes() + _functions->fixedBytes();
    if (_lines.has_value() && _lines->has_value())
        bytes += (*_lines)->fixedBytes();
    if (_units.has_value())
        bytes += _units->keptBytes();
    return bytes;
}

uint64_t DwarfSymbols::allowance() const noexcept
{
    auto const fixed = fixedBytes();
    return fixed >= _options.memoryBudget ? 0 : (_options.memoryBudget - fixed) / Kinds;
}

uint64_t DwarfSymbols::keptBytes() const noexcept
{
    auto const rows = _lines.has_value() && _lines->has_value() ? (*_lines)->rowBytes() : 0;
    return fixedBytes() + rows + _calls.keptBytes() + _variables->keptBytes() + _functions->decodedBytes();
}

std::vector<std::string> DwarfSymbols::files()
{
    auto const index = lines();
    return index.has_value() ? index->get().files().paths() : std::vector<std::string> {};
}

std::expected<DwarfSymbols::FileInTables, SymbolError> DwarfSymbols::fileOf(std::string_view path)
{
    auto const index = lines();
    if (!index.has_value())
        return std::unexpected { index.error() };
    auto& tables = index->get();
    auto file = tables.files().find(path);
    if (!file.has_value())
    {
        auto error = std::move(file).error();
        error.detail = detailOf(tables.firstFailure());
        return std::unexpected { std::move(error) };
    }
    auto result = FileInTables { .lines = tables, .path = std::move(file->path), .uses = {} };
    // The uses of one table are next to each other.
    auto rest = file->uses;
    while (!rest.empty())
    {
        auto const other = std::ranges::find_if(
            rest, [&rest](SourceFiles::Use const& use) { return use.table != rest.front().table; });
        auto const uses = rest.first(static_cast<std::size_t>(other - rest.begin()));
        result.uses.push_back(uses);
        rest = rest.subspan(uses.size());
    }
    return result;
}

std::expected<void, SymbolError> DwarfSymbols::visitFile(
    FileInTables const& file,
    Question& question,
    std::function<void(std::span<SourceFiles::Use const>, FunctionLines const&)> const& visitor)
{
    auto const allowed = allowance();
    for (auto const uses: file.uses)
    {
        auto const read = file.lines.get().visit(
            uses.front().table, allowed, question.tableBytes, [&](FunctionLines const& function) {
                visitor(uses, function);
            });
        if (question.tableBytes == 0 || question.steps == 0)
            return std::unexpected { SymbolError { .code = SymbolErrorCode::TooLarge } };
        if (!read.has_value())
            question.lose(dwarf::describe(read.error()));
    }
    return {};
}

std::vector<CopyCode> DwarfSymbols::beginningsIn(LineIndex const& lines,
                                                 uint32_t table,
                                                 FunctionLines const& function,
                                                 std::span<LineCode const> code,
                                                 Question& question)
{
    auto begun = std::set<uint32_t> {};
    for (auto const& each: code)
        if (each.mark == RowMark::Begins)
            begun.insert(each.line);
    // A line without a statement here may be in inlined copies, which have a place all the same.
    auto const isBare =
        std::ranges::any_of(code, [&begun](LineCode const& each) { return !begun.contains(each.line); });
    return copiesIn(code, isBare ? callsOf(lines, table, function, question).get() : nullptr);
}

std::optional<dwarf::Expected<InlinedCalls>> DwarfSymbols::searchCalls(dwarf::Unit const& unit,
                                                                       uint32_t table,
                                                                       FunctionLines const& function,
                                                                       Question& question)
{
    if (question.searchedTable != table)
    {
        question.searchedTable = table;
        question.searches = 0;
    }
    // So many searches take as long as reading the unit.
    if (question.searches == detail::SearchedPerDecoded)
        return std::nullopt;
    ++question.searches;
    question.entryBytes -=
        std::min(question.entryBytes, (unit.endOffset() - unit.offset()) / detail::SearchedPerDecoded);
    auto const meter = detail::ReadMeter { _info.counters(), question.entryBytes };
    auto const entry = detail::searchFunction(_info, unit, function.body, _map, meter);
    auto result = std::optional<dwarf::Expected<InlinedCalls>> {};
    if (entry.has_value())
        result = InlinedCalls::of(_info, *entry, _map, meter.left());
    question.entryBytes = meter.left();
    return result;
}

std::shared_ptr<InlinedCalls const> DwarfSymbols::callsOf(LineIndex const& lines,
                                                          uint32_t table,
                                                          FunctionLines const& function,
                                                          Question& question)
{
    if (question.callsTable == table)
        return question.calls;
    if (auto known = _calls.find(table))
        return known;
    // Of a table that several units name, the unit of a function is not known.
    auto const* const unit = lines.unitOf(table);
    if (unit == nullptr || question.entryBytes == 0)
    {
        question.lose(std::string { UnknownCopies });
        return nullptr;
    }
    auto calls = searchCalls(*unit, table, function, question);
    auto const isWholeUnit = !calls.has_value();
    if (isWholeUnit)
    {
        auto const meter = detail::ReadMeter { _info.counters(), question.entryBytes };
        calls = InlinedCalls::of(_info, *unit, _map, question.entryBytes);
        question.entryBytes = meter.left();
    }
    auto result = std::shared_ptr<InlinedCalls const> {};
    if (calls->has_value())
        result = std::make_shared<InlinedCalls const>(**std::move(calls));
    else
        question.lose(std::string { UnknownCopies }.append(": ").append(dwarf::describe(calls->error())));
    if (isWholeUnit)
    {
        question.callsTable = table;
        question.calls = result;
        if (result != nullptr)
            _calls.keep(table, result, result->keptBytes(), allowance());
    }
    return result;
}

std::vector<std::expected<BreakpointPlaces, SymbolError>> DwarfSymbols::placesOf(
    std::string_view path, std::span<uint32_t const> lines)
{
    auto answers = std::vector<std::expected<BreakpointPlaces, SymbolError>> {};
    answers.reserve(lines.size());
    auto const refuse = [&answers, &lines](SymbolError const& error) {
        answers.assign(lines.size(), std::unexpected { error });
        return std::move(answers);
    };
    auto file = fileOf(path);
    if (!file.has_value())
        return refuse(file.error());
    auto question = Question { _options.readBudget, detailOf(file->lines.get().firstFailure()) };

    // First which lines have code, the same for all functions, then where that is.
    auto const nearest = nearestLines(*file, lines, question);
    if (!nearest.has_value())
        return refuse(nearest.error());
    auto const places = placesByLine(*file, *nearest, question);
    if (!places.has_value())
        return refuse(places.error());

    for (auto const line: lines)
    {
        auto const found = places->lower_bound(line);
        if (found == places->end())
            answers.emplace_back(std::unexpect,
                                 SymbolError { .code = SymbolErrorCode::NoCode, .detail = question.lost });
        else
        {
            auto result = BreakpointPlaces { .position = { .path = file->path, .line = found->first },
                                             .detail = question.lost };
            for (auto const& place: found->second)
                result.places.push_back({ .location = place, .position = result.position });
            answers.emplace_back(std::move(result));
        }
    }
    return answers;
}

std::expected<std::vector<uint32_t>, SymbolError> DwarfSymbols::nearestLines(FileInTables& file,
                                                                             std::span<uint32_t const> lines,
                                                                             Question& question)
{
    auto wanted = std::vector<uint32_t> { lines.begin(), lines.end() };
    std::ranges::sort(wanted);
    auto const repeated = std::ranges::unique(wanted);
    wanted.erase(repeated.begin(), repeated.end());

    // For each line wanted, the first with code before the next line wanted.
    auto nearest = std::vector<std::optional<uint32_t>>(wanted.size());
    auto const answerOf = [&](uint32_t line) -> std::optional<uint32_t>* {
        auto const behind = std::ranges::upper_bound(wanted, line);
        if (behind == wanted.begin())
            return nullptr;
        auto& answer = nearest[static_cast<std::size_t>(behind - wanted.begin()) - 1];
        return answer.has_value() && *answer < line ? nullptr : &answer;
    };
    // The tables where such a line has code: the others have none of the places.
    auto tables = std::vector<std::span<SourceFiles::Use const>> {};
    auto const read =
        visitFile(file, question, [&](std::span<SourceFiles::Use const> uses, FunctionLines const& function) {
            if (question.steps == 0)
                return;
            auto live = LiveCode { function, _map, question.steps };
            auto const isWanted = [&answerOf](uint32_t line) {
                return answerOf(line) != nullptr;
            };
            for (auto const& [code, copy]: beginningsIn(
                     file.lines, uses.front().table, function, codeIn(function, uses, isWanted), question))
                if (auto* const answer = answerOf(code.line); answer != nullptr && live.has(code))
                {
                    *answer = code.line;
                    if (tables.empty() || tables.back().data() != uses.data())
                        tables.push_back(uses);
                }
        });
    if (!read.has_value())
        return std::unexpected { read.error() };
    file.uses = std::move(tables);
    auto result = std::vector<uint32_t> {};
    for (auto const& line: nearest)
        if (line.has_value())
            result.push_back(*line);
    return result;
}

std::expected<std::map<uint32_t, std::vector<debug::CodeLocation>>, SymbolError> DwarfSymbols::placesByLine(
    FileInTables const& file, std::span<uint32_t const> lines, Question& question)
{
    auto result = std::map<uint32_t, std::vector<debug::CodeLocation>> {};
    // Code that several units describe, such as an instance of a template that their sources share, is taken
    // from the first of them that has the line.
    auto described = std::set<std::pair<uint32_t, uint32_t>> {};
    auto const read =
        visitFile(file, question, [&](std::span<SourceFiles::Use const> uses, FunctionLines const& function) {
            if (question.steps == 0)
                return;
            auto const code = codeIn(function, uses, [&](uint32_t line) {
                return std::ranges::binary_search(lines, line)
                       && !described.contains({ function.function, line });
            });
            if (code.empty())
                return;
            // The entries are read only where they are needed.
            auto const calls =
                needsCalls(code) ? callsOf(file.lines, uses.front().table, function, question) : nullptr;
            auto const places =
                symbols::placesOf(function, copiesIn(code, calls.get()), _map, question.steps);
            if (!places.has_value())
            {
                question.steps = 0;
                return;
            }
            for (auto const& place: *places)
            {
                described.emplace(function.function, place.line);
                result[place.line].push_back({ .function = function.function, .offset = place.offset });
            }
        });
    if (!read.has_value())
        return std::unexpected { read.error() };
    for (auto& [line, places]: result)
    {
        std::ranges::sort(places, {}, &debug::CodeLocation::offset);
        auto const repeated = std::ranges::unique(places);
        places.erase(repeated.begin(), repeated.end());
    }
    return result;
}

std::expected<std::vector<SourcePosition>, SymbolError> DwarfSymbols::linesWithCode(std::string_view path,
                                                                                    uint32_t firstLine,
                                                                                    uint32_t lastLine)
{
    auto const file = fileOf(path);
    if (!file.has_value())
        return std::unexpected { file.error() };
    auto question = Question { _options.readBudget, {} };
    auto found = std::set<uint32_t> {};
    auto const isMissing = [&](uint32_t line) {
        return firstLine <= line && line <= lastLine && !found.contains(line);
    };
    auto const read = visitFile(
        *file, question, [&](std::span<SourceFiles::Use const> uses, FunctionLines const& function) {
            if (question.steps == 0)
                return;
            auto live = LiveCode { function, _map, question.steps };
            for (auto const& [code, copy]: beginningsIn(
                     file->lines, uses.front().table, function, codeIn(function, uses, isMissing), question))
                if (live.has(code))
                    found.insert(code.line);
        });
    if (!read.has_value())
        return std::unexpected { read.error() };
    if (found.size() * (sizeof(SourcePosition) + file->path.size()) > _options.memoryBudget)
        return std::unexpected { SymbolError { .code = SymbolErrorCode::TooLarge } };
    auto positions = std::vector<SourcePosition> {};
    positions.reserve(found.size());
    for (auto const line: found)
        positions.push_back(SourcePosition { .path = file->path, .line = line });
    return positions;
}

void DwarfSymbols::readUnits()
{
    if (_units.has_value())
        return;
    // A quarter of what is left: the caches that share the rest are of more use. Without room for the least
    // that it takes no function has lines or a name.
    auto const room = (_options.memoryBudget - std::min(_options.memoryBudget, fixedBytes())) / 4;
    if (room < FunctionUnits::leastBytes(_info))
        return;
    _units.emplace(_info, _map, room, _options.readBudget);
    shareOut();
}

std::vector<dwarf::Unit const*> DwarfSymbols::unitsOf(uint32_t function)
{
    readUnits();
    return _units.has_value() ? _units->candidates(function) : std::vector<dwarf::Unit const*> {};
}

std::optional<uint32_t> DwarfSymbols::visitFunction(uint32_t function,
                                                    std::function<void(FunctionLines const&)> const& visitor)
{
    auto const index = lines();
    auto const body = _map.bodyOf(function);
    if (!index.has_value() || !body.has_value())
        return std::nullopt;
    auto& tables = index->get();
    auto readBudget = _options.readBudget;
    // Units may share a table.
    auto seen = std::set<uint32_t> {};
    for (auto const* const unit: unitsOf(function))
    {
        auto const number = tables.tableOf(*unit);
        if (!number.has_value() || !seen.insert(*number).second)
            continue;
        auto const table = *number;
        auto isFound = false;
        auto const read = tables.visit(table, allowance(), readBudget, [&](FunctionLines const& lines) {
            if (isFound || lines.function != function)
                return;
            isFound = true;
            visitor(lines);
        });
        // A table that breaks off behind the function has told all that is asked.
        if (isFound)
            return table;
        if (!read.has_value() && readBudget == 0)
            break;
    }
    return std::nullopt;
}

std::optional<SourcePosition> DwarfSymbols::positionOf(debug::CodeLocation const& where)
{
    auto row = std::optional<SourceRow> {};
    auto const table = visitFunction(where.function, [&](FunctionLines const& lines) {
        auto const behind = std::ranges::upper_bound(lines.rows, where.offset, {}, &SourceRow::offset);
        if (where.offset < lines.body.end && behind != lines.rows.begin())
            row = *std::ranges::prev(behind);
    });
    if (!table.has_value() || !row.has_value() || row->line == 0)
        return std::nullopt;
    return (*_lines)->pathOf(*table, row->file).transform([&row](std::string path) {
        return SourcePosition { .path = std::move(path), .line = row->line, .column = row->column };
    });
}

detail::Room DwarfSymbols::room()
{
    // Without line tables functions still have names.
    auto const index = lines();
    // What they take is kept for good, so the rest is shared out after them.
    readUnits();
    shareOut();
    return { .lines = index.has_value() ? &index->get() : nullptr,
             .allowance = allowance(),
             .rowsOf =
                 [this](uint32_t function, std::function<void(FunctionLines const&)> const& visitor) {
                     return visitFunction(function, visitor);
                 },
             .unitsOf = [this](uint32_t function) { return unitsOf(function); } };
}

std::expected<BreakpointPlaces, SymbolError> DwarfSymbols::placesOfFunction(std::string_view name)
{
    // The names take memory for good, so the rest is shared out after them.
    _functions->readNames(2 * room().allowance);
    return _functions->placesOfFunction(name, room());
}

std::vector<LogicalFrame> DwarfSymbols::stack(IStack& physical)
{
    // A source is asked for the stack each time the guest stops.
    _variables->beginStop();
    return _functions->stack(physical, room());
}

std::optional<debug::OffsetRange> DwarfSymbols::prologueAt(debug::CodeLocation const& where)
{
    return _functions->prologueAt(where, room());
}

StepPlan DwarfSymbols::stepPlan(LogicalFrame const& frame,
                                debug::CodeLocation const& where,
                                debug::ResumeKind kind)
{
    return _functions->stepPlan(frame, where, kind, room());
}

std::optional<StepPlan> DwarfSymbols::finishStep(debug::CodeLocation const& where, debug::ResumeKind kind)
{
    return _functions->finishStep(where, kind, room());
}

std::vector<Scope> DwarfSymbols::scopes(LogicalFrame const& frame)
{
    auto result = _variables->scopes(frame);
    _variables->trim(allowance());
    return result;
}

Children DwarfSymbols::variables(
    LogicalFrame const& frame, Scope const& scope, IGuest& guest, uint64_t first, uint32_t count)
{
    auto const place = detail::placeOf(frame.token);
    if (!place.has_value())
        return {};
    // What the unit of the function calls the file the frame stands in.
    auto files = std::vector<uint64_t> {};
    auto const index = lines();
    auto const* const unit = _info.unitAt(place->function);
    if (index.has_value() && unit != nullptr && frame.position.has_value())
    {
        auto const table = index->get().tableOf(*unit);
        if (auto const file = index->get().files().find(frame.position->path); file.has_value())
            for (auto const& use: file->uses)
                if (use.table == table)
                    files.push_back(use.number);
    }
    auto const offset = _map.codeSectionOffset() + place->pc;
    auto const function = _map.functionAt(offset);
    auto const isInPrologue =
        function.has_value() && prologueAt({ .function = *function, .offset = offset }).has_value();
    auto result = _variables->variables(frame,
                                        std::move(files),
                                        isInPrologue ? detail::FrameBase::NotSet : detail::FrameBase::Set,
                                        scope,
                                        guest,
                                        first,
                                        count);
    _variables->trim(allowance());
    return result;
}

} // namespace isoline::symbols
