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
#include <isoline/symbols/detail/Characters.hpp>
#include <isoline/symbols/detail/CodeFunctions.hpp>
#include <isoline/symbols/detail/Entries.hpp>
#include <isoline/symbols/detail/FrameBaseLocal.hpp>
#include <isoline/symbols/detail/FunctionSearch.hpp>
#include <isoline/symbols/detail/FunctionUnits.hpp>
#include <isoline/symbols/detail/FunctionView.hpp>
#include <isoline/symbols/detail/InlinedCalls.hpp>
#include <isoline/symbols/detail/LineIndex.hpp>
#include <isoline/symbols/detail/LinePlaces.hpp>
#include <isoline/symbols/detail/LocalWrites.hpp>
#include <isoline/symbols/detail/Names.hpp>
#include <isoline/symbols/detail/ReadMeter.hpp>
#include <isoline/symbols/detail/Scalar.hpp>
#include <isoline/symbols/detail/SourceFiles.hpp>
#include <isoline/symbols/detail/VariableSource.hpp>
#include <isoline/symbols/detail/Variables.hpp>

namespace isoline::symbols
{

using detail::CopyCode;
using detail::FunctionLines;
using detail::FunctionUnits;
using detail::InlinedCalls;
using detail::LineCode;
using detail::LineIndex;
using detail::LiveCode;
using detail::RowMark;
using detail::SourceFiles;
using detail::SourceRow;

namespace
{

    /// The kinds of decoded things that share the memory: the rows of line tables, inlined calls, names, the
    /// writes of locals, and what is known of functions.
    constexpr auto Kinds = 4 + detail::CodeFunctions::Kinds;

    /// The custom section that names the file with the debug information of a module.
    constexpr auto ExternalSection = std::string_view { "external_debug_info" };

    /// What BreakpointPlaces::detail says where copies of a line cannot be told apart.
    constexpr auto UnknownCopies = std::string_view {
        "inlined copies are not told apart, so there may be more places than needed, or some missing"
    };

    /// The name in a section ExternalSection: its length and its bytes, as it can be shown; nothing if it is
    /// malformed or longer than detail::LongestName.
    [[nodiscard]] std::optional<std::string> externalName(std::span<std::byte const> section)
    {
        // Neither the section an error would name nor the count matters here.
        auto counters = dwarf::ReadCounters {};
        auto reader = dwarf::ByteReader { section, dwarf::SectionId::Info, counters };
        auto const name =
            reader.readUleb().and_then([&reader](uint64_t size) { return reader.readBytes(size); });
        if (!name.has_value() || name->empty() || name->size() > detail::LongestName)
            return std::nullopt;
        return detail::shownName({ reinterpret_cast<char const*>(name->data()), name->size() });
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

/// All of DwarfSymbols behind its interface, so that its header, which is installed, names none of the parts.
class DwarfSymbols::Reader
{
  public:
    Reader(debug::CodeMap map, dwarf::DebugInfo info, SymbolOptions options);

    // The questions of ISymbolSource.
    [[nodiscard]] std::vector<std::string> files();
    [[nodiscard]] std::expected<FileFit, SymbolError> fitOf(std::string_view path);
    [[nodiscard]] std::vector<std::expected<BreakpointPlaces, SymbolError>> placesOf(
        std::string_view path, std::span<uint32_t const> lines);
    [[nodiscard]] std::expected<BreakpointPlaces, SymbolError> placesOfFunction(std::string_view name);
    [[nodiscard]] std::expected<std::vector<SourcePosition>, SymbolError> linesWithCode(std::string_view path,
                                                                                        uint32_t firstLine,
                                                                                        uint32_t lastLine);
    [[nodiscard]] std::vector<std::optional<SourcePosition>> positionsOf(
        std::span<debug::CodeLocation const> where);
    [[nodiscard]] std::vector<LogicalFrame> stack(IStack& physical);
    [[nodiscard]] std::optional<debug::OffsetRange> prologueAt(debug::CodeLocation const& where);
    [[nodiscard]] StepPlan stepPlan(LogicalFrame const& frame,
                                    debug::CodeLocation const& where,
                                    debug::ResumeKind kind);
    [[nodiscard]] std::optional<StepPlan> finishStep(debug::CodeLocation const& where,
                                                     debug::ResumeKind kind,
                                                     SteppedFrame begunIn);
    [[nodiscard]] std::vector<Scope> scopes(LogicalFrame const& frame);
    [[nodiscard]] Children variables(
        LogicalFrame const& frame, Scope const& scope, IGuest& guest, uint64_t first, uint32_t count);
    [[nodiscard]] Lookup lookup(LogicalFrame const& frame, std::string_view name, IGuest& guest);

    [[nodiscard]] SourceLanguage languageOf(LogicalFrame const& frame) const;

    [[nodiscard]] uint32_t addressBits() const noexcept
    {
        // A unit that cannot be read may say anything.
        auto const isWide = [](dwarf::Unit const& unit) {
            return !unit.problem().has_value() && unit.addressSize() == sizeof(uint64_t);
        };
        return std::ranges::any_of(_info.units(), isWide) ? 64 : 32;
    }

    /// DwarfSymbols::counters().
    [[nodiscard]] dwarf::ReadCounters const& counters() const noexcept { return _info.counters(); }

    /// DwarfSymbols::keptBytes().
    [[nodiscard]] uint64_t keptBytes() const noexcept;

  private:
    /// The line tables, whose files are read by the first call.
    /// @return The index; NoCode if there are no line tables, or TooLarge.
    [[nodiscard]] std::expected<std::reference_wrapper<LineIndex>, SymbolError> lines();

    /// A file that was found, and the line tables that name it.
    struct FileInTables
    {
        std::reference_wrapper<LineIndex> lines;                ///< The tables.
        std::string path;                                       ///< Its path, in the client's form.
        std::vector<std::span<SourceFiles::Use const>> uses {}; ///< For each table what it calls the file.
    };

    /// What one question of the client may still do, and what it did not learn.
    struct Question
    {
        uint64_t tableBytes; ///< How many bytes of .debug_line may be decoded.
        uint64_t entryBytes; ///< How many bytes may be decoded for entries.
        uint64_t steps;      ///< How many instructions may be looked at.
        std::string lost;    ///< What could not be read first: BreakpointPlaces::detail.
        /// The table whose unit callsOf() read whole last, and its calls: they may be too large to be kept
        /// for the next question.
        std::optional<uint32_t> callsTable {};
        std::shared_ptr<InlinedCalls const> calls {};
        /// The table in whose unit functions were searched for last, and how many.
        std::optional<uint32_t> searchedTable {};
        uint64_t searches = 0;

        /// A question that may do @p budget of each.
        Question(uint64_t budget, std::string lostBefore):
            tableBytes { budget }, entryBytes { budget }, steps { budget }, lost { std::move(lostBefore) }
        {
        }

        /// Notes what could not be read, unless something was noted before.
        void lose(std::string what)
        {
            if (lost.empty())
                lost = std::move(what);
        }
    };

    /// Finds the file a client means.
    /// @return It; an error that says why not.
    [[nodiscard]] std::expected<FileInTables, SymbolError> fileOf(std::string_view path);

    /// A function that positionsOf() is asked about.
    struct AskedFunction
    {
        /// Whether its rows were found.
        enum class Rows : uint8_t
        {
            Sought,
            Found,
        };

        std::vector<std::size_t> places {}; ///< Which of the locations are in it.
        std::vector<uint32_t> tables {};    ///< The line tables that may have its rows, the likeliest first.
        Rows rows = Rows::Sought;

        /// Whether its rows are looked for in a table.
        /// @param round How many tables were tried before.
        [[nodiscard]] bool isSoughtIn(uint32_t table, std::size_t round) const
        {
            return rows == Rows::Sought && round < tables.size() && tables[round] == table;
        }
    };
    using AskedFunctions = std::map<uint32_t, AskedFunction>;

    /// The functions that locations are in.
    [[nodiscard]] AskedFunctions functionsOf(std::span<debug::CodeLocation const> where,
                                             LineIndex const& tables);

    /// The rows of locations, as one table has them.
    /// @param table The table, which is walked once.
    /// @param round How many tables were tried before.
    /// @param functions The functions, of which those found are marked.
    /// @param where The locations.
    /// @param readBudget As for LineIndex::visit().
    /// @return Each with its place among the locations.
    [[nodiscard]] std::vector<std::pair<std::size_t, SourceRow>> rowsIn(
        uint32_t table,
        std::size_t round,
        AskedFunctions& functions,
        std::span<debug::CodeLocation const> where,
        uint64_t& readBudget);

    /// Gives the rows of every function that the tables of a file describe, table by table, together with
    /// what the file is called there.
    /// @param file The file.
    /// @param question What may be read, which notes tables that cannot be.
    /// @param visitor Is called with the file's uses in the table and the rows.
    /// @return Nothing; TooLarge if the question may not read as much.
    [[nodiscard]] std::expected<void, SymbolError> visitFile(
        FileInTables const& file,
        Question& question,
        std::function<void(std::span<SourceFiles::Use const>, FunctionLines const&)> const& visitor);

    /// The first line with code from each of @p lines on, over all functions.
    /// @param file The file, afterwards with those tables alone that have code of these lines.
    /// @return The lines, rising, each once; TooLarge.
    [[nodiscard]] std::expected<std::vector<uint32_t>, SymbolError> nearestLines(
        FileInTables& file, std::span<uint32_t const> lines, Question& question);

    /// The places of lines with code.
    /// @param lines The lines, rising.
    /// @return For each line its places; TooLarge.
    [[nodiscard]] std::expected<std::map<uint32_t, std::vector<debug::CodeLocation>>, SymbolError>
    placesByLine(FileInTables const& file, std::span<uint32_t const> lines, Question& question);

    /// The code in a function where lines begin, with its copies told apart only if a line would have none
    /// otherwise.
    /// @param table The function's line table.
    /// @param function The function.
    /// @param code The code of the lines.
    /// @return The code that counts: copiesIn().
    [[nodiscard]] std::vector<CopyCode> beginningsIn(LineIndex const& lines,
                                                     uint32_t table,
                                                     FunctionLines const& function,
                                                     std::span<LineCode const> code,
                                                     Question& question);

    /// The inlined calls in a function. Its own entries are read, if they can be found, and not those of its
    /// unit; but once several functions of a unit were asked for, reading it whole is cheaper.
    /// @param table The line table of the function's rows.
    /// @param function The function.
    /// @return The calls, good for its code; null if they cannot be told, which @p question notes.
    [[nodiscard]] std::shared_ptr<InlinedCalls const> callsOf(LineIndex const& lines,
                                                              uint32_t table,
                                                              FunctionLines const& function,
                                                              Question& question);

    /// The inlined calls in the function alone.
    /// @return The calls; nothing if its entry is not found, or not to be searched for.
    [[nodiscard]] std::optional<dwarf::Expected<InlinedCalls>> searchCalls(dwarf::Unit const& unit,
                                                                           uint32_t table,
                                                                           FunctionLines const& function,
                                                                           Question& question);

    /// Reads the ranges of the units, once.
    void readUnits();

    /// Lets go of decoded things until each kind takes no more than its share of the memory.
    void shareOut();

    /// The units that may describe a function, whose ranges are read by the first call.
    /// @param function The function, which the module defines.
    /// @return The units, in their order.
    [[nodiscard]] std::vector<dwarf::Unit const*> unitsOf(uint32_t function);

    /// Gives the rows of a function: those of the first unit whose rows count (LineIndex), so the same that
    /// places are taken from.
    /// @param function The function.
    /// @param visitor Is called with the rows, once, if there are some. They are good until it returns.
    /// @return The number of their line table; nothing for a function without rows.
    std::optional<uint32_t> visitFunction(uint32_t function,
                                          std::function<void(FunctionLines const&)> const& visitor);

    /// What the token of a frame does not say.
    /// @param place What it says.
    [[nodiscard]] detail::FrameStanding standingOf(LogicalFrame const& frame,
                                                   detail::FramePlace const& place);

    /// Where a function writes its locals.
    [[nodiscard]] std::shared_ptr<detail::LocalWrites const> writesOf(uint32_t function);

    /// What a question about functions may use.
    [[nodiscard]] detail::Room room();

    /// What is kept that never goes.
    [[nodiscard]] uint64_t fixedBytes() const noexcept;

    /// What each of the kinds of decoded things may take: rows, inlined calls, and what variables need.
    [[nodiscard]] uint64_t allowance() const noexcept;

    debug::CodeMap _map;
    SymbolOptions _options;
    dwarf::DebugInfo _info;
    std::optional<std::expected<LineIndex, SymbolError>> _lines; ///< Nothing before the first question.
    std::optional<FunctionUnits> _units;                         ///< As _lines.
    detail::RecentlyUsed<InlinedCalls> _calls;                   ///< By the number of the line table.
    detail::RecentlyUsed<detail::LocalWrites> _writes;           ///< By function.
    std::unique_ptr<detail::VariableSource> _variables;          ///< Never null.
    std::unique_ptr<detail::FunctionView> _functions; ///< Functions, the stack and steps; never null.
};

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
        std::make_unique<Reader>(std::move(map), *std::move(info), std::move(options)) } };
}

DwarfSymbols::Reader::Reader(debug::CodeMap map, dwarf::DebugInfo info, SymbolOptions options):
    _map { std::move(map) },
    _options { std::move(options) },
    _info { std::move(info) },
    _variables { std::make_unique<detail::VariableSource>(
        _info,
        detail::NameLimits { .unitBytes = _options.readBudget, .keptBytes = _options.memoryBudget / Kinds },
        detail::VariableBudgets { .locations = _options.locationBudget, .lookup = _options.lookupBudget },
        [this](uint64_t address) { return _functions->nameAt(address, room()); },
        _options.formatters,
        [this](detail::QualifiedName const& name) {
            _functions->readNames(2 * room().allowance);
            return _functions->named(name);
        },
        [this](std::span<std::string_view const> path) {
            _functions->readNames(2 * room().allowance);
            return _functions->typesNamed(path);
        },
        [this](std::string_view name, uint64_t place) { return _functions->scopeOfType(name, place); }) },
    _functions { std::make_unique<detail::FunctionView>(
        _info,
        _map,
        _variables->names(),
        detail::FunctionLimits { .readBudget = _options.readBudget,
                                 .nameBudget = _options.nameBudget,
                                 .answerBytes = _options.memoryBudget }) }
{
}

std::expected<std::reference_wrapper<LineIndex>, SymbolError> DwarfSymbols::Reader::lines()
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

void DwarfSymbols::Reader::shareOut()
{
    auto const allowed = allowance();
    if (_lines.has_value() && _lines->has_value())
        (*_lines)->trim(allowed);
    _calls.trim(allowed);
    _writes.trim(allowed);
    _functions->trim(allowed);
    _variables->trim(allowed);
}

uint64_t DwarfSymbols::Reader::fixedBytes() const noexcept
{
    auto bytes = _info.keptBytes() + _functions->fixedBytes();
    if (_lines.has_value() && _lines->has_value())
        bytes += (*_lines)->fixedBytes();
    if (_units.has_value())
        bytes += _units->keptBytes();
    return bytes;
}

uint64_t DwarfSymbols::Reader::allowance() const noexcept
{
    auto const fixed = fixedBytes();
    return fixed >= _options.memoryBudget ? 0 : (_options.memoryBudget - fixed) / Kinds;
}

uint64_t DwarfSymbols::Reader::keptBytes() const noexcept
{
    auto const rows = _lines.has_value() && _lines->has_value() ? (*_lines)->rowBytes() : 0;
    return fixedBytes() + rows + _calls.keptBytes() + _writes.keptBytes() + _variables->keptBytes()
           + _functions->decodedBytes();
}

std::vector<std::string> DwarfSymbols::Reader::files()
{
    auto const index = lines();
    return index.has_value() ? index->get().files().paths() : std::vector<std::string> {};
}

std::expected<FileFit, SymbolError> DwarfSymbols::Reader::fitOf(std::string_view path)
{
    auto const index = lines();
    if (!index.has_value())
        return std::unexpected { index.error() };
    auto& tables = index->get();
    auto fit = tables.files().fitOf(path);
    // The file may be among those that could not be read, which fileOf() tells.
    if (fit.sharedParts == 0 && tables.firstFailure().has_value())
        fit.sharedParts.reset();
    return fit;
}

std::expected<DwarfSymbols::Reader::FileInTables, SymbolError> DwarfSymbols::Reader::fileOf(
    std::string_view path)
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

std::expected<void, SymbolError> DwarfSymbols::Reader::visitFile(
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

std::vector<CopyCode> DwarfSymbols::Reader::beginningsIn(LineIndex const& lines,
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

std::optional<dwarf::Expected<InlinedCalls>> DwarfSymbols::Reader::searchCalls(dwarf::Unit const& unit,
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

std::shared_ptr<InlinedCalls const> DwarfSymbols::Reader::callsOf(LineIndex const& lines,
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

std::vector<std::expected<BreakpointPlaces, SymbolError>> DwarfSymbols::Reader::placesOf(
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

std::expected<std::vector<uint32_t>, SymbolError> DwarfSymbols::Reader::nearestLines(
    FileInTables& file, std::span<uint32_t const> lines, Question& question)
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

std::expected<std::map<uint32_t, std::vector<debug::CodeLocation>>, SymbolError> DwarfSymbols::Reader::
    placesByLine(FileInTables const& file, std::span<uint32_t const> lines, Question& question)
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
            auto const places = detail::placesOf(function, copiesIn(code, calls.get()), _map, question.steps);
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

std::expected<std::vector<SourcePosition>, SymbolError> DwarfSymbols::Reader::linesWithCode(
    std::string_view path, uint32_t firstLine, uint32_t lastLine)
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

void DwarfSymbols::Reader::readUnits()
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

std::vector<dwarf::Unit const*> DwarfSymbols::Reader::unitsOf(uint32_t function)
{
    readUnits();
    return _units.has_value() ? _units->candidates(function) : std::vector<dwarf::Unit const*> {};
}

std::optional<uint32_t> DwarfSymbols::Reader::visitFunction(
    uint32_t function, std::function<void(FunctionLines const&)> const& visitor)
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

DwarfSymbols::Reader::AskedFunctions DwarfSymbols::Reader::functionsOf(
    std::span<debug::CodeLocation const> where, LineIndex const& tables)
{
    auto functions = AskedFunctions {};
    for (auto const place: std::views::iota(std::size_t { 0 }, where.size()))
        functions[where[place].function].places.push_back(place);
    for (auto& [function, asked]: functions)
    {
        if (!_map.bodyOf(function).has_value())
            continue;
        // Units may share a table.
        for (auto const* const unit: unitsOf(function))
            if (auto const table = tables.tableOf(*unit);
                table.has_value() && !std::ranges::contains(asked.tables, *table))
                asked.tables.push_back(*table);
    }
    return functions;
}

std::vector<std::pair<std::size_t, SourceRow>> DwarfSymbols::Reader::rowsIn(
    uint32_t table,
    std::size_t round,
    AskedFunctions& functions,
    std::span<debug::CodeLocation const> where,
    uint64_t& readBudget)
{
    auto rows = std::vector<std::pair<std::size_t, SourceRow>> {};
    // A table that breaks off has told what comes before.
    [[maybe_unused]] auto const read =
        (*_lines)->visit(table, allowance(), readBudget, [&](FunctionLines const& lines) {
            auto const found = functions.find(lines.function);
            if (found == functions.end() || !found->second.isSoughtIn(table, round))
                return;
            found->second.rows = AskedFunction::Rows::Found;
            for (auto const place: found->second.places)
            {
                auto const offset = where[place].offset;
                auto const behind = std::ranges::upper_bound(lines.rows, offset, {}, &SourceRow::offset);
                if (offset < lines.body.end && behind != lines.rows.begin())
                    rows.emplace_back(place, *std::ranges::prev(behind));
            }
        });
    return rows;
}

std::vector<std::optional<SourcePosition>> DwarfSymbols::Reader::positionsOf(
    std::span<debug::CodeLocation const> where)
{
    auto positions = std::vector<std::optional<SourcePosition>>(where.size());
    auto const index = lines();
    if (!index.has_value())
        return positions;
    auto const& tables = index->get();
    auto functions = functionsOf(where, tables);
    auto rounds = std::size_t { 0 };
    for (auto const& [function, asked]: functions)
        rounds = std::max(rounds, asked.tables.size());

    // A table is walked once for all functions that are looked for in it next, mostly in the first round.
    auto readBudget = _options.readBudget;
    for (auto const round: std::views::iota(std::size_t { 0 }, rounds))
    {
        auto sought = std::set<uint32_t> {};
        for (auto const& [function, asked]: functions)
            if (asked.rows == AskedFunction::Rows::Sought && round < asked.tables.size())
                sought.insert(asked.tables[round]);
        for (auto const table: sought)
        {
            auto const rows = rowsIn(table, round, functions, where, readBudget);
            // The header is read once too: it takes as long as it has files.
            auto const header = tables.headerOf(table);
            auto paths = std::map<uint32_t, std::optional<std::string>> {};
            for (auto const& [place, row]: rows)
            {
                if (row.line == 0 || !header.has_value())
                    continue;
                auto const [path, isNew] = paths.try_emplace(row.file);
                if (isNew)
                    path->second = tables.pathOf(*header, row.file);
                positions[place] = path->second.transform([&row](std::string const& file) {
                    return SourcePosition { .path = file, .line = row.line, .column = row.column };
                });
            }
        }
    }
    return positions;
}

detail::Room DwarfSymbols::Reader::room()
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

std::expected<BreakpointPlaces, SymbolError> DwarfSymbols::Reader::placesOfFunction(std::string_view name)
{
    // The names take memory for good, so the rest is shared out after them.
    _functions->readNames(2 * room().allowance);
    return _functions->placesOfFunction(name, room());
}

std::vector<LogicalFrame> DwarfSymbols::Reader::stack(IStack& physical)
{
    // A source is asked for the stack each time the guest stops.
    _variables->beginStop();
    return _functions->stack(physical, room());
}

std::optional<debug::OffsetRange> DwarfSymbols::Reader::prologueAt(debug::CodeLocation const& where)
{
    return _functions->prologueAt(where, room());
}

StepPlan DwarfSymbols::Reader::stepPlan(LogicalFrame const& frame,
                                        debug::CodeLocation const& where,
                                        debug::ResumeKind kind)
{
    return _functions->stepPlan(frame, where, kind, room());
}

std::optional<StepPlan> DwarfSymbols::Reader::finishStep(debug::CodeLocation const& where,
                                                         debug::ResumeKind kind,
                                                         SteppedFrame begunIn)
{
    return _functions->finishStep(where, kind, begunIn, room());
}

std::vector<Scope> DwarfSymbols::Reader::scopes(LogicalFrame const& frame)
{
    auto result = _variables->scopes(frame);
    _variables->trim(allowance());
    return result;
}

detail::FrameStanding DwarfSymbols::Reader::standingOf(LogicalFrame const& frame,
                                                       detail::FramePlace const& place)
{
    auto result = detail::FrameStanding {};
    // What the unit of the function calls the file the frame stands in.
    auto const index = lines();
    auto const* const unit = _info.unitAt(place.function);
    if (index.has_value() && unit != nullptr && frame.position.has_value())
    {
        auto const table = index->get().tableOf(*unit);
        auto const addNumbers = [&](std::string_view path, std::vector<uint64_t>& numbers) {
            if (auto const file = index->get().files().find(path); file.has_value())
                for (auto const& use: file->uses)
                    if (use.table == table)
                        numbers.push_back(use.number);
        };
        addNumbers(frame.position->path, result.files);
        if (auto const root = unit->root(); root.has_value())
            addNumbers(detail::nameOf(*root), result.sourceFiles);
    }
    auto const offset = _map.codeSectionOffset() + place.pc;
    auto const function = _map.functionAt(offset);
    if (function.has_value() && prologueAt({ .function = *function, .offset = offset }).has_value())
        result.frameBase = detail::FrameBase::NotSet;
    if (function.has_value())
    {
        result.writes = [this, function = *function] {
            return writesOf(function);
        };
        result.frameBaseLocal = [this, function = *function, pc = place.pc](uint32_t local) {
            return detail::frameBaseLocalAt(
                _map.codeOf(function).value(), _map.codeSectionOffset(), local, pc);
        };
    }
    return result;
}

std::shared_ptr<detail::LocalWrites const> DwarfSymbols::Reader::writesOf(uint32_t function)
{
    if (auto kept = _writes.find(function))
        return kept;
    auto const code = _map.codeOf(function).value();
    // Of one with too many writes just that is kept, so that nobody looks again.
    auto result = std::make_shared<detail::LocalWrites const>(
        detail::LocalWrites::of(code.get(), _map.codeSectionOffset(), allowance()));
    _writes.keep(function, result, result->keptBytes(), allowance());
    return result;
}

Children DwarfSymbols::Reader::variables(
    LogicalFrame const& frame, Scope const& scope, IGuest& guest, uint64_t first, uint32_t count)
{
    auto const place = detail::placeOf(frame.token);
    if (!place.has_value())
        return {};
    auto result = _variables->variables(frame, standingOf(frame, *place), scope, guest, first, count);
    _variables->trim(allowance());
    return result;
}

Lookup DwarfSymbols::Reader::lookup(LogicalFrame const& frame, std::string_view name, IGuest& guest)
{
    auto const place = detail::placeOf(frame.token);
    auto standing = place.has_value() ? standingOf(frame, *place) : detail::FrameStanding {};
    auto result = _variables->lookup(frame, std::move(standing), name, guest);
    _variables->trim(allowance());
    return result;
}

SourceLanguage DwarfSymbols::Reader::languageOf(LogicalFrame const& frame) const
{
    auto const place = detail::placeOf(frame.token);
    if (!place.has_value())
        return SourceLanguage::Unknown;
    // The copy of an inlined function stands in the unit of its caller, which may be of another language.
    auto const scope = _info.entryAt(place->scope);
    if (!scope.has_value())
        return SourceLanguage::Unknown;
    auto const root = detail::declarationOf(*scope).unit().root();
    auto const language = root.has_value() ? root->attribute(dwarf::At::Language)
                                           : std::expected<std::optional<dwarf::Attribute>, dwarf::Error> {};
    if (!language.has_value() || !language->has_value())
        return SourceLanguage::Unknown;
    return detail::languageOf((*language)->asUnsigned().value_or(0));
}

DwarfSymbols::DwarfSymbols(std::unique_ptr<Reader> reader) noexcept: _reader { std::move(reader) }
{
}

DwarfSymbols::~DwarfSymbols() = default;

std::vector<std::string> DwarfSymbols::files()
{
    return _reader->files();
}

std::expected<FileFit, SymbolError> DwarfSymbols::fitOf(std::string_view path)
{
    return _reader->fitOf(path);
}

std::vector<std::expected<BreakpointPlaces, SymbolError>> DwarfSymbols::placesOf(
    std::string_view path, std::span<uint32_t const> lines)
{
    return _reader->placesOf(path, lines);
}

std::expected<BreakpointPlaces, SymbolError> DwarfSymbols::placesOfFunction(std::string_view name)
{
    return _reader->placesOfFunction(name);
}

std::expected<std::vector<SourcePosition>, SymbolError> DwarfSymbols::linesWithCode(std::string_view path,
                                                                                    uint32_t firstLine,
                                                                                    uint32_t lastLine)
{
    return _reader->linesWithCode(path, firstLine, lastLine);
}

std::optional<SourcePosition> DwarfSymbols::positionOf(debug::CodeLocation const& where)
{
    return _reader->positionsOf(std::span { &where, 1 }).front();
}

std::vector<std::optional<SourcePosition>> DwarfSymbols::positionsOf(
    std::span<debug::CodeLocation const> where)
{
    return _reader->positionsOf(where);
}

std::vector<LogicalFrame> DwarfSymbols::stack(IStack& physical)
{
    return _reader->stack(physical);
}

std::optional<debug::OffsetRange> DwarfSymbols::prologueAt(debug::CodeLocation const& where)
{
    return _reader->prologueAt(where);
}

StepPlan DwarfSymbols::stepPlan(LogicalFrame const& frame,
                                debug::CodeLocation const& where,
                                debug::ResumeKind kind)
{
    return _reader->stepPlan(frame, where, kind);
}

std::optional<StepPlan> DwarfSymbols::finishStep(debug::CodeLocation const& where,
                                                 debug::ResumeKind kind,
                                                 SteppedFrame begunIn)
{
    return _reader->finishStep(where, kind, begunIn);
}

std::vector<Scope> DwarfSymbols::scopes(LogicalFrame const& frame)
{
    return _reader->scopes(frame);
}

Children DwarfSymbols::variables(
    LogicalFrame const& frame, Scope const& scope, IGuest& guest, uint64_t first, uint32_t count)
{
    return _reader->variables(frame, scope, guest, first, count);
}

Lookup DwarfSymbols::lookup(LogicalFrame const& frame,
                            std::string_view name,
                            IGuest& guest,
                            NameWalk& /*walk*/)
{
    return _reader->lookup(frame, name, guest);
}

SourceLanguage DwarfSymbols::languageOf(LogicalFrame const& frame)
{
    return _reader->languageOf(frame);
}

uint32_t DwarfSymbols::addressBits() const noexcept
{
    return _reader->addressBits();
}

dwarf::ReadCounters const& DwarfSymbols::counters() const noexcept
{
    return _reader->counters();
}

uint64_t DwarfSymbols::keptBytes() const noexcept
{
    return _reader->keptBytes();
}

} // namespace isoline::symbols
