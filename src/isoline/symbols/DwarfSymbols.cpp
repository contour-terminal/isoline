// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/DwarfSymbols.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <limits>
#include <memory>
#include <numeric>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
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
#include <isoline/symbols/InlinedCalls.hpp>
#include <isoline/symbols/LineIndex.hpp>
#include <isoline/symbols/LinePlaces.hpp>
#include <isoline/symbols/SourceFiles.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/Target.hpp>
#include <isoline/symbols/detail/Names.hpp>
#include <isoline/symbols/detail/VariableSource.hpp>
#include <isoline/symbols/detail/Variables.hpp>

namespace isoline::symbols
{

namespace
{

    /// The custom section that names the file with the debug information of a module.
    constexpr auto ExternalSection = std::string_view { "external_debug_info" };

    /// How many kinds of decoded things share what the memory budget leaves.
    constexpr auto DecodedKinds = uint64_t { 3 };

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
        detail::NameLimits { .unitBytes = _options.readBudget,
                             .keptBytes = _options.memoryBudget / DecodedKinds },
        _options.formatters) }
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
    auto const allowed = allowance();
    (*_lines)->trim(allowed);
    _calls.trim(allowed);
    _variables->trim(allowed);
    return std::ref(**_lines);
}

uint64_t DwarfSymbols::allowance() const noexcept
{
    auto const fixed =
        _info.keptBytes() + (_lines.has_value() && _lines->has_value() ? (*_lines)->fixedBytes() : 0);
    return fixed >= _options.memoryBudget ? 0 : (_options.memoryBudget - fixed) / DecodedKinds;
}

uint64_t DwarfSymbols::keptBytes() const noexcept
{
    auto const lines =
        _lines.has_value() && _lines->has_value() ? (*_lines)->fixedBytes() + (*_lines)->rowBytes() : 0;
    return _info.keptBytes() + lines + _calls.keptBytes() + _variables->keptBytes();
}

std::vector<std::string> DwarfSymbols::files()
{
    auto const index = lines();
    return index.has_value() ? index->get().files().paths() : std::vector<std::string> {};
}

std::optional<dwarf::Error> DwarfSymbols::visitFile(
    LineIndex& lines,
    SourceFiles::File const& file,
    std::function<void(uint32_t, std::span<SourceFiles::Use const>, FunctionLines const&)> const& visitor)
{
    auto failure = lines.firstFailure();
    auto const allowed = allowance();
    // The uses of one table are next to each other.
    auto rest = file.uses;
    while (!rest.empty())
    {
        auto const table = rest.front().table;
        auto const other =
            std::ranges::find_if(rest, [table](SourceFiles::Use const& use) { return use.table != table; });
        auto const uses = rest.first(static_cast<std::size_t>(other - rest.begin()));
        rest = rest.subspan(uses.size());
        auto const read = lines.visit(
            table, allowed, [&](FunctionLines const& function) { visitor(table, uses, function); });
        if (!read.has_value() && !failure.has_value())
            failure = read.error();
    }
    return failure;
}

std::shared_ptr<InlinedCalls const> DwarfSymbols::callsOf(LineIndex const& lines,
                                                          uint32_t table,
                                                          uint64_t& readBudget)
{
    if (auto known = _calls.find(table))
        return known;
    auto const* const unit = lines.unitOf(table);
    if (unit == nullptr || readBudget == 0)
        return nullptr;
    auto const bytesRead = [this] {
        auto const& bytes = _info.counters().bytes;
        return std::accumulate(bytes.begin(), bytes.end(), uint64_t { 0 });
    };
    auto const before = bytesRead();
    auto calls = InlinedCalls::of(_info, *unit, _map, readBudget);
    readBudget -= std::min(readBudget, bytesRead() - before);
    if (!calls.has_value())
        return nullptr;
    auto kept = std::make_shared<InlinedCalls const>(*std::move(calls));
    _calls.keep(table, kept, kept->keptBytes(), allowance());
    return kept;
}

std::vector<std::expected<BreakpointPlaces, SymbolError>> DwarfSymbols::placesOf(
    std::string_view path, std::span<uint32_t const> lines)
{
    auto answers = std::vector<std::expected<BreakpointPlaces, SymbolError>> {};
    answers.reserve(lines.size());
    for (auto const line: lines)
        answers.push_back(placesOfLine(path, line));
    return answers;
}

std::expected<BreakpointPlaces, SymbolError> DwarfSymbols::placesOfLine(std::string_view path, uint32_t line)
{
    auto const index = lines();
    if (!index.has_value())
        return std::unexpected { index.error() };
    auto& tables = index->get();
    auto const file = tables.files().find(path);
    if (!file.has_value())
    {
        auto error = file.error();
        error.detail = detailOf(tables.firstFailure());
        return std::unexpected { std::move(error) };
    }

    // First which line has code, the same for all functions, then where that is.
    auto nearest = std::optional<uint32_t> {};
    auto const failure = visitFile(
        tables, *file, [&](uint32_t, std::span<SourceFiles::Use const> uses, FunctionLines const& function) {
            auto const wanted = WantedLines {
                .files = uses,
                .first = std::max(line, 1U),
                .last = nearest.value_or(std::numeric_limits<uint32_t>::max()),
            };
            for (auto const& place: placesIn(function, wanted, _map))
                nearest = std::min(place.line, nearest.value_or(place.line));
        });
    if (!nearest.has_value())
        return std::unexpected { SymbolError { .code = SymbolErrorCode::NoCode,
                                               .detail = detailOf(failure) } };

    auto result = BreakpointPlaces { .position = { .path = file->path, .line = *nearest },
                                     .detail = detailOf(failure) };
    // Code that several units describe, such as an instance of a template that their sources share, is taken
    // from the first of them.
    auto described = std::unordered_set<uint32_t> {};
    auto readBudget = _options.readBudget;
    // The calls of the table looked at last, which may be too many to be kept from one question to the next.
    auto calls = std::shared_ptr<InlinedCalls const> {};
    auto callsTable = std::optional<uint32_t> {};
    static_cast<void>(
        visitFile(tables,
                  *file,
                  [&](uint32_t table, std::span<SourceFiles::Use const> uses, FunctionLines const& function) {
                      if (described.contains(function.function))
                          return;
                      auto const wanted = WantedLines { .files = uses, .first = *nearest, .last = *nearest };
                      auto const places = placesIn(function, wanted, _map);
                      if (places.empty())
                          return;
                      described.insert(function.function);
                      // One place needs no telling apart, and so no entry.
                      if (places.size() > 1 && callsTable != table)
                      {
                          calls = callsOf(tables, table, readBudget);
                          callsTable = table;
                      }
                      for (auto const offset: onePerCopy(places, callsTable == table ? calls.get() : nullptr))
                          result.places.push_back({ .function = function.function, .offset = offset });
                  }));
    std::ranges::sort(result.places, {}, &debug::CodeLocation::offset);
    return result;
}

std::expected<std::vector<SourcePosition>, SymbolError> DwarfSymbols::linesWithCode(std::string_view path,
                                                                                    uint32_t firstLine,
                                                                                    uint32_t lastLine)
{
    auto const index = lines();
    if (!index.has_value())
        return std::unexpected { index.error() };
    auto& tables = index->get();
    auto const file = tables.files().find(path);
    if (!file.has_value())
    {
        auto error = file.error();
        error.detail = detailOf(tables.firstFailure());
        return std::unexpected { std::move(error) };
    }

    auto found = std::set<uint32_t> {};
    static_cast<void>(visitFile(
        tables, *file, [&](uint32_t, std::span<SourceFiles::Use const> uses, FunctionLines const& function) {
            auto const wanted =
                WantedLines { .files = uses, .first = std::max(firstLine, 1U), .last = lastLine };
            for (auto const& place: placesIn(function, wanted, _map))
                found.insert(place.line);
        }));
    if (found.size() * (sizeof(SourcePosition) + file->path.size()) > _options.memoryBudget)
        return std::unexpected { SymbolError { .code = SymbolErrorCode::TooLarge } };
    auto positions = std::vector<SourcePosition> {};
    positions.reserve(found.size());
    for (auto const line: found)
        positions.push_back(SourcePosition { .path = file->path, .line = line });
    return positions;
}

std::expected<BreakpointPlaces, SymbolError> DwarfSymbols::placesOfFunction(std::string_view /*name*/)
{
    return std::unexpected { SymbolError { .code = SymbolErrorCode::NoSuchFunction } };
}

std::optional<SourcePosition> DwarfSymbols::positionOf(debug::CodeLocation const& /*where*/)
{
    return std::nullopt;
}

std::vector<LogicalFrame> DwarfSymbols::stack(IStack& physical)
{
    // A source is asked for the stack each time the guest stops.
    _variables->beginStop();
    auto frames = std::vector<LogicalFrame> {};
    for (auto const frame: std::views::iota(0U, physical.count()))
        frames.push_back(LogicalFrame { .physicalFrame = frame });
    return frames;
}

std::optional<debug::OffsetRange> DwarfSymbols::prologueAt(debug::CodeLocation const& /*where*/)
{
    return std::nullopt;
}

StepPlan DwarfSymbols::stepPlan(LogicalFrame const& /*frame*/,
                                debug::CodeLocation const& /*where*/,
                                debug::ResumeKind kind)
{
    return StepPlan { .kind = kind };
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
