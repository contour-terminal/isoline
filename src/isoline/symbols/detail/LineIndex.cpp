// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/LineIndex.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/LineTable.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/dwarf/Unit.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/detail/SourceFiles.hpp>

namespace isoline::symbols::detail
{

namespace
{

    /// What a node of a map from offsets to numbers takes: three links, a colour and the pair.
    constexpr auto NumberBytes = uint64_t { (4 * sizeof(void*)) + 16 };

    /// How many units are read between two looks at how much memory they take, which looks at all units.
    constexpr auto UnitsBetweenLooks = std::size_t { 1024 };

    /// Where the line table of @p unit is; nothing if it names none.
    [[nodiscard]] dwarf::Expected<std::optional<uint64_t>> lineTableOffset(dwarf::Unit const& unit)
    {
        auto const root = unit.root();
        if (!root.has_value())
            return std::unexpected { root.error() };
        auto const attribute = root->attribute(dwarf::At::StmtList);
        if (!attribute.has_value())
            return std::unexpected { attribute.error() };
        if (!attribute->has_value())
            return std::nullopt;
        return (*attribute)->asOffset().transform([](uint64_t offset) { return std::optional { offset }; });
    }

    /// Makes of the rows of a line table those of functions, as LineIndex says what counts.
    class FunctionReader
    {
      public:
        explicit FunctionReader(debug::CodeMap const& map) noexcept: _map { &map } {}

        /// Takes the next row of the table.
        /// @return With the end of a sequence that counts, its rows, good until the next call.
        [[nodiscard]] std::optional<FunctionLines> add(dwarf::LineRow const& row)
        {
            auto const offset = moduleOffset(row.address);
            if (holds(row.flags, dwarf::LineFlags::EndSequence))
            {
                auto const isWhole = _state == State::Open && offset == _lines.body.end;
                _state = State::Fresh;
                if (!isWhole)
                    return std::nullopt;
                _lines.rows = _rows;
                return _lines;
            }
            if (_state == State::Fresh)
                begin(offset);
            else if (_state == State::Open
                     && (!offset || *offset < _rows.back().offset || *offset >= _lines.body.end))
                _state = State::Ignored;
            if (_state == State::Ignored)
                return std::nullopt;

            auto flags = row.flags;
            if (!_rows.empty() && _rows.back().offset == *offset)
            {
                // The row before has no code of its own. But a prologue that ends there ends here, and a
                // statement of the same line begins here.
                auto const& before = _rows.back();
                if (holds(before.flags, dwarf::LineFlags::PrologueEnd))
                    flags = flags | dwarf::LineFlags::PrologueEnd;
                if (holds(before.flags, dwarf::LineFlags::IsStatement) && before.line == row.line
                    && before.file == row.file)
                    flags = flags | dwarf::LineFlags::IsStatement;
                _rows.pop_back();
            }
            _rows.push_back(SourceRow { .offset = *offset,
                                        .file = row.file,
                                        .line = row.line,
                                        .column = row.column,
                                        .flags = flags });
            return std::nullopt;
        }

      private:
        /// How far the current sequence is.
        enum class State : uint8_t
        {
            Fresh,   ///< No row yet.
            Open,    ///< It counts so far.
            Ignored, ///< It does not count.
        };

        /// Begins a sequence at @p offset.
        void begin(std::optional<uint32_t> offset)
        {
            _state = State::Ignored;
            _rows.clear();
            auto const function = offset.and_then([this](uint32_t begin) { return _map->functionAt(begin); });
            if (!function.has_value())
                return;
            _lines =
                FunctionLines { .function = *function, .body = _map->bodyOf(*function).value(), .rows = {} };
            _state = State::Open;
        }

        /// The module offset of an address; nothing beyond any module.
        [[nodiscard]] std::optional<uint32_t> moduleOffset(uint64_t address) const noexcept
        {
            auto const section = _map->codeSectionOffset();
            if (address > std::numeric_limits<uint32_t>::max() - section)
                return std::nullopt;
            return section + static_cast<uint32_t>(address);
        }

        debug::CodeMap const* _map;
        State _state = State::Fresh;
        FunctionLines _lines {};
        std::vector<SourceRow> _rows; ///< No more than the body has bytes.
    };

} // namespace

std::optional<debug::OffsetRange> prologueOf(FunctionLines const& lines) noexcept
{
    auto end = std::ranges::find_if(
        lines.rows, [](SourceRow const& row) { return holds(row.flags, dwarf::LineFlags::PrologueEnd); });
    if (end == lines.rows.end() && lines.rows.size() > 1)
        end = lines.rows.begin() + 1;
    if (end == lines.rows.end())
        return std::nullopt;
    return debug::OffsetRange { .begin = lines.body.begin, .end = end->offset };
}

LineIndex::LineIndex(dwarf::DebugInfo const& info,
                     debug::CodeMap const& map,
                     std::span<PathPrefix const> prefixes):
    _info { &info }, _map { &map }, _files { prefixes }
{
}

std::expected<LineIndex, SymbolError> LineIndex::of(dwarf::DebugInfo const& info,
                                                    debug::CodeMap const& map,
                                                    std::span<PathPrefix const> prefixes,
                                                    uint64_t memoryBudget)
{
    auto index = LineIndex { info, map, prefixes };
    auto untilLook = UnitsBetweenLooks;
    for (auto const& unit: info.units())
    {
        if (auto const added = index.add(unit); !added.has_value() && !index._firstFailure.has_value())
            index._firstFailure = added.error();
        // Adding up what the units keep takes a look at each of them, the files' memory is at hand.
        --untilLook;
        if (index.fixedBytes() > memoryBudget
            || (untilLook == 0 && index.fixedBytes() + info.keptBytes() > memoryBudget))
            return std::unexpected { SymbolError { .code = SymbolErrorCode::TooLarge } };
        if (untilLook == 0)
            untilLook = UnitsBetweenLooks;
    }
    if (index.fixedBytes() + info.keptBytes() > memoryBudget)
        return std::unexpected { SymbolError { .code = SymbolErrorCode::TooLarge } };
    return index;
}

dwarf::Expected<void> LineIndex::add(dwarf::Unit const& unit)
{
    auto const offset = lineTableOffset(unit);
    if (!offset.has_value())
        return std::unexpected { offset.error() };
    if (!offset->has_value())
        return {};
    if (auto const known = _numbers.find(**offset); known != _numbers.end())
    {
        _tables[known->second].use = TableUse::Shared;
        return {};
    }
    auto const table = dwarf::LineTable::of(unit);
    if (!table.has_value())
        return std::unexpected { table.error() };

    auto const number = static_cast<uint32_t>(_tables.size());
    _numbers.emplace(**offset, number);
    _tables.push_back(Table { .unit = &unit, .rows = table->rows() });
    auto result = dwarf::Expected<void> {};
    for (auto const& file: table->files())
    {
        // Of a file with a problem only a part of the path is known, which may be that of another file too.
        auto const path = file.problem.has_value()
                              ? dwarf::Expected<std::string> { std::unexpect, *file.problem }
                              : table->pathOf(file);
        if (path.has_value())
            _files.add(*path, SourceFiles::Use { .table = number, .number = file.number });
        else if (result.has_value())
            result = std::unexpected { path.error() };
    }
    return result;
}

std::optional<uint32_t> LineIndex::tableOf(dwarf::Unit const& unit) const
{
    auto const offset = lineTableOffset(unit);
    if (!offset.has_value() || !offset->has_value())
        return std::nullopt;
    auto const number = _numbers.find(**offset);
    return number == _numbers.end() ? std::nullopt : std::optional { number->second };
}

std::optional<std::string> LineIndex::pathOf(uint32_t table, uint32_t number) const
{
    auto const header = headerOf(table);
    return header.has_value() ? pathOf(*header, number) : std::nullopt;
}

dwarf::Expected<dwarf::LineTable> LineIndex::headerOf(uint32_t table) const
{
    return dwarf::LineTable::of(*_tables[table].unit);
}

std::optional<std::string> LineIndex::pathOf(dwarf::LineTable const& header, uint32_t number) const
{
    auto const* const file = header.file(number);
    if (file == nullptr || file->problem.has_value())
        return std::nullopt;
    auto const path = header.pathOf(*file);
    return path.has_value() ? std::optional { _files.clientPathFor(*path) } : std::nullopt;
}

dwarf::Expected<void> LineIndex::visit(uint32_t table,
                                       uint64_t allowance,
                                       uint64_t& readBudget,
                                       std::function<void(FunctionLines const&)> const& visitor)
{
    if (auto const decoded = _decoded.find(table))
    {
        auto begin = std::size_t { 0 };
        for (auto const& function: decoded->functions)
        {
            visitor(FunctionLines {
                .function = function.function,
                .body = function.body,
                .rows = std::span { decoded->rows }.subspan(begin, function.rowsEnd - begin),
            });
            begin = function.rowsEnd;
        }
        return decoded->end;
    }

    auto decoded = std::make_shared<Decoded>();
    auto reader = FunctionReader { *_map };
    auto cursor = _tables[table].rows;
    auto end = dwarf::Expected<void> {};
    auto const& read = _info->counters()[dwarf::SectionId::Line];
    auto const begin = read;
    while (true)
    {
        auto const row = cursor.next();
        if (read - begin > readBudget)
        {
            readBudget = 0;
            return std::unexpected { dwarf::Error { .code = dwarf::ErrorCode::LimitReached,
                                                    .section = dwarf::SectionId::Line } };
        }
        if (!row.has_value())
            end = std::unexpected { row.error() };
        if (!row.has_value() || !row->has_value())
            break;
        auto const lines = reader.add(**row);
        if (!lines.has_value())
            continue;
        visitor(*lines);
        if (decoded == nullptr)
            continue;
        decoded->rows.insert(decoded->rows.end(), lines->rows.begin(), lines->rows.end());
        decoded->functions.push_back(Decoded::Function {
            .function = lines->function, .body = lines->body, .rowsEnd = decoded->rows.size() });
        // More than may be kept: from here on the rows are only given.
        if (decoded->keptBytes() > allowance)
            decoded.reset();
    }
    readBudget -= read - begin;
    if (decoded != nullptr)
    {
        decoded->rows.shrink_to_fit();
        decoded->functions.shrink_to_fit();
        decoded->end = end;
        auto const bytes = decoded->keptBytes();
        _decoded.keep(table, std::move(decoded), bytes, allowance);
    }
    return end;
}

uint64_t LineIndex::fixedBytes() const noexcept
{
    return _files.keptBytes() + (_tables.capacity() * sizeof(Table)) + (_numbers.size() * NumberBytes);
}

} // namespace isoline::symbols::detail
