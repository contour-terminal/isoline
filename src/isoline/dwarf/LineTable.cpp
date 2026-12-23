// SPDX-License-Identifier: Apache-2.0
#include <isoline/dwarf/LineTable.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/dwarf/Attribute.hpp>
#include <isoline/dwarf/ByteReader.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Limits.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/dwarf/Unit.hpp>

namespace isoline::dwarf
{

namespace
{

    /// The opcodes of a line program below the special ones (DW_LNS_*); Extended introduces a
    /// LineExtendedOpcode.
    enum class LineOpcode : uint8_t
    {
        Extended = 0x00,
        Copy = 0x01,
        AdvancePc = 0x02,
        AdvanceLine = 0x03,
        SetFile = 0x04,
        SetColumn = 0x05,
        NegateStatement = 0x06,
        SetBasicBlock = 0x07,
        ConstAddPc = 0x08,
        FixedAdvancePc = 0x09,
        SetPrologueEnd = 0x0a,
        SetEpilogueBegin = 0x0b,
    };

    /// The opcodes with a length (DW_LNE_*) that matter for a row. A file that a program defines (version 4)
    /// is not taken up: no compiler for Wasm writes that, and its rows then name a file that is not there.
    enum class LineExtendedOpcode : uint8_t
    {
        EndSequence = 0x01,
        SetAddress = 0x02,
    };

    /// What a field of a directory or a file is, in version 5 (DW_LNCT_*).
    enum class LineContent : uint8_t
    {
        Path = 0x1,
        DirectoryIndex = 0x2,
    };

    constexpr auto OldestVersion = uint16_t { 4 };
    constexpr auto NewestVersion = uint16_t { 5 };

    /// The highest special opcode, whose advance of the address has an opcode of its own.
    constexpr auto LastSpecialOpcode = uint8_t { 255 };

    /// @p value in 32 bits, or @p otherwise if it does not fit.
    [[nodiscard]] uint32_t narrowed(uint64_t value, uint32_t otherwise) noexcept
    {
        return std::in_range<uint32_t>(value) ? static_cast<uint32_t>(value) : otherwise;
    }

    /// A failure in .debug_line.
    [[nodiscard]] std::unexpected<Error> failure(ErrorCode code, uint64_t offset) noexcept
    {
        return std::unexpected { Error { .code = code, .section = SectionId::Line, .offset = offset } };
    }

    /// How a field of a directory or a file is written.
    struct Field
    {
        uint64_t content; ///< What it is: a LineContent, or something unknown.
        Form form;        ///< Its form.
    };

    /// A directory or a file as its table has it.
    struct NamedEntry
    {
        Expected<std::string_view> name; ///< Its name, or why it cannot be read.
        uint64_t directory = 0;          ///< The number of its directory; for a file only.
        uint64_t offset = 0;             ///< Where it is written.
    };

    /// What the tables of a header hold.
    struct FileTables
    {
        std::vector<NamedEntry> directories; ///< The directories, of which number 0 is the compilation's.
        std::vector<NamedEntry> files;       ///< The files, from the version's first number on.
    };

    /// The directory the unit was compiled in.
    /// @return Its name; empty if the unit does not tell.
    [[nodiscard]] Expected<std::string_view> compilationDirectoryOf(Entry const& root)
    {
        return root.attribute(At::CompDir).and_then([&root](auto const& found) -> Expected<std::string_view> {
            if (!found.has_value())
                return std::string_view {};
            return found->asString(root.unit().limits().pathLength);
        });
    }

    /// Reads how the fields of version 5 are written.
    [[nodiscard]] Expected<std::vector<Field>> readFields(ByteReader& header)
    {
        auto const count = header.readU8();
        if (!count.has_value())
            return std::unexpected { count.error() };
        auto fields = std::vector<Field> {};
        fields.reserve(*count);
        for ([[maybe_unused]] auto const index: std::views::iota(0U, unsigned { *count }))
        {
            auto const content = header.readUleb();
            if (!content.has_value())
                return std::unexpected { content.error() };
            auto const start = header.offset();
            auto const form = header.readUleb();
            if (!form.has_value())
                return std::unexpected { form.error() };
            if (!std::in_range<uint16_t>(*form))
                return failure(ErrorCode::BadForm, start);
            fields.push_back({ .content = *content, .form = Form { static_cast<uint16_t>(*form) } });
        }
        return fields;
    }

    /// Reads a directory or a file of version 5.
    [[nodiscard]] Expected<NamedEntry> readEntry(Unit const& unit,
                                                 ByteReader& header,
                                                 std::span<Field const> fields)
    {
        auto const start = header.offset();
        // Decoded behind the loop: of a field that is there several times the last counts, and costs once.
        auto path = std::optional<Attribute> {};
        auto directory = std::optional<Attribute> {};
        for (auto const& field: fields)
        {
            auto const fieldStart = header.offset();
            auto const value = Attribute::read(unit, header, At::Null, field.form);
            if (!value.has_value())
                return std::unexpected { value.error() };
            // Every field takes a byte at least, so that the header's size bounds the work.
            if (header.offset() == fieldStart)
                return failure(ErrorCode::BadForm, fieldStart);
            if (field.content == std::to_underlying(LineContent::Path))
                path = *value;
            else if (field.content == std::to_underlying(LineContent::DirectoryIndex))
                directory = *value;
        }
        if (!path.has_value())
            return failure(ErrorCode::BadForm, start);
        auto const number = directory.has_value() ? directory->asUnsigned() : Expected<uint64_t> { 0 };
        return number.transform([&](uint64_t value) {
            return NamedEntry { .name = path->asString(unit.limits().pathLength),
                                .directory = value,
                                .offset = start };
        });
    }

    /// Reads the directories or the files of version 5.
    [[nodiscard]] Expected<std::vector<NamedEntry>> readEntries(Unit const& unit, ByteReader& header)
    {
        auto const fields = readFields(header);
        if (!fields.has_value())
            return std::unexpected { fields.error() };
        auto const start = header.offset();
        auto const count = header.readUleb();
        if (!count.has_value())
            return std::unexpected { count.error() };
        if (*count > unit.limits().lineFiles)
            return failure(ErrorCode::LimitReached, start);
        auto entries = std::vector<NamedEntry> {};
        for ([[maybe_unused]] auto const index: std::views::iota(uint64_t { 0 }, *count))
        {
            auto const entry = readEntry(unit, header, *fields);
            if (!entry.has_value())
                return std::unexpected { entry.error() };
            entries.push_back(*entry);
        }
        return entries;
    }

    /// Whether the entries of a table of version 4 have a directory, a time and a size behind the name.
    enum class LegacyEntries : uint8_t
    {
        Directories,
        Files,
    };

    /// Reads the directories or the files of version 4 behind those @p entries has already.
    [[nodiscard]] Expected<std::vector<NamedEntry>> readLegacyEntries(Unit const& unit,
                                                                      ByteReader& header,
                                                                      LegacyEntries kind,
                                                                      std::vector<NamedEntry> entries)
    {
        while (true)
        {
            auto const start = header.offset();
            auto const name = header.readString();
            if (!name.has_value())
                return std::unexpected { name.error() };
            if (name->empty())
                return entries;
            if (entries.size() >= unit.limits().lineFiles)
                return failure(ErrorCode::LimitReached, start);
            auto entry = NamedEntry { .name = *name, .offset = start };
            if (name->size() > unit.limits().pathLength)
                entry.name = failure(ErrorCode::LimitReached, start);
            if (kind == LegacyEntries::Files)
            {
                auto numbers = std::array<uint64_t, 3> {}; // The directory, the time and the size.
                for (auto& number: numbers)
                {
                    auto const value = header.readUleb();
                    if (!value.has_value())
                        return std::unexpected { value.error() };
                    number = *value;
                }
                entry.directory = numbers.front();
            }
            entries.push_back(entry);
        }
    }

    /// Reads the tables of a header.
    [[nodiscard]] Expected<FileTables> readTables(Unit const& unit,
                                                  Entry const& root,
                                                  ByteReader& header,
                                                  uint16_t version)
    {
        auto directories = std::vector<NamedEntry> {};
        if (version >= NewestVersion)
        {
            auto read = readEntries(unit, header);
            if (!read.has_value())
                return std::unexpected { read.error() };
            directories = std::move(*read);
        }
        // Version 4 leaves number 0 out: it is the unit's directory.
        if (directories.empty())
        {
            directories.push_back({ .name = compilationDirectoryOf(root) });
        }
        if (version < NewestVersion)
        {
            auto read = readLegacyEntries(unit, header, LegacyEntries::Directories, std::move(directories));
            if (!read.has_value())
                return std::unexpected { read.error() };
            directories = std::move(*read);
        }
        return (version >= NewestVersion ? readEntries(unit, header)
                                         : readLegacyEntries(unit, header, LegacyEntries::Files, {}))
            .transform([&directories](std::vector<NamedEntry> files) {
                return FileTables { .directories = std::move(directories), .files = std::move(files) };
            });
    }

    /// Reads the fixed part of a header, from the length of an instruction to the operand counts.
    [[nodiscard]] Expected<detail::LineEncoding> readEncoding(ByteReader& header, uint8_t addressSize)
    {
        auto const start = header.offset();
        auto const fields = header.readBytes(6);
        if (!fields.has_value())
            return std::unexpected { fields.error() };
        auto const field = [&fields](std::size_t index) {
            return std::to_integer<uint8_t>((*fields)[index]);
        };
        auto const operationsPerInstruction = field(1);
        if (operationsPerInstruction > 1)
            return failure(ErrorCode::UnsupportedUnit, start + 1);
        auto encoding =
            detail::LineEncoding { .operandCounts = {},
                                   .statement = field(2) != 0 ? LineFlags::IsStatement : LineFlags::None,
                                   .instructionLength = field(0),
                                   .lineBase = static_cast<int8_t>(field(3)),
                                   .lineRange = field(4),
                                   .opcodeBase = field(5),
                                   .addressSize = addressSize };
        if (encoding.lineRange == 0)
            return failure(ErrorCode::BadForm, start + 4);
        if (encoding.opcodeBase == 0)
            return failure(ErrorCode::BadForm, start + 5);
        return header.readBytes(encoding.opcodeBase - 1U)
            .transform([&encoding](std::span<std::byte const> counts) {
                encoding.operandCounts = counts;
                return encoding;
            });
    }

    /// Checks what version 5 says about addresses.
    [[nodiscard]] Expected<void> checkAddresses(ByteReader& content, uint8_t addressSize)
    {
        auto const start = content.offset();
        return content.readBytes(2).and_then([&](std::span<std::byte const> sizes) -> Expected<void> {
            // That of an address, and that of a segment, which Wasm has none of.
            if (std::to_integer<uint8_t>(sizes[0]) != addressSize || sizes[1] != std::byte { 0 })
                return failure(ErrorCode::UnsupportedUnit, start);
            return {};
        });
    }

    /// Whether a path begins at a root: `/`, `\` or a drive.
    [[nodiscard]] bool isAbsolute(std::string_view path) noexcept
    {
        return path.starts_with('/') || path.starts_with('\\') || (path.size() > 1 && path[1] == ':');
    }

    /// What a table says about a file.
    /// @param number The file's number.
    /// @param entry The file.
    /// @param directories All directories; the first one is the compilation's.
    [[nodiscard]] LineFile fileOf(uint32_t number,
                                  NamedEntry const& entry,
                                  std::span<NamedEntry const> directories)
    {
        auto file =
            LineFile { .number = number, .name = entry.name.value_or(std::string_view {}), .directory = {} };
        if (!entry.name.has_value())
        {
            file.problem = entry.name.error();
            return file;
        }
        auto const isThere = entry.directory < directories.size();
        if (isThere && entry.directory != 0)
            file.directory =
                directories[static_cast<std::size_t>(entry.directory)].name.value_or(std::string_view {});
        // What stands before an absolute part does not matter.
        if (isAbsolute(file.name))
            return file;
        if (!isThere)
            file.problem = failure(ErrorCode::BadOffset, entry.offset).error();
        else if (auto const& name = directories[static_cast<std::size_t>(entry.directory)].name;
                 !name.has_value())
            file.problem = name.error();
        else if (auto const& compilation = directories.front().name;
                 !compilation.has_value() && !isAbsolute(file.directory))
            file.problem = compilation.error();
        return file;
    }

} // namespace

Expected<std::optional<LineRow>> LineCursor::next()
{
    if (_failure.has_value())
        return std::unexpected { *_failure };
    auto const step = run();
    if (!step.has_value())
        _failure = step.error();
    return step;
}

Expected<LineCursor::Step> LineCursor::run()
{
    // Without another opcode the program is at its end.
    while (auto const opcode = _program.readU8())
    {
        auto const step = execute(*opcode);
        if (!step.has_value() || step->has_value())
            return step;
    }
    if (_sequence == Sequence::Open)
        return failure(ErrorCode::Truncated, _program.offset());
    return std::nullopt;
}

Expected<LineCursor::Step> LineCursor::execute(uint8_t opcode)
{
    if (opcode >= _encoding.opcodeBase)
    {
        auto const step = advanceSpecial(opcode);
        auto const distance = (opcode - _encoding.opcodeBase) % _encoding.lineRange;
        _registers.line += static_cast<uint64_t>(int64_t { _encoding.lineBase } + distance);
        return step.has_value() ? step : append();
    }
    // Sets a register to an operand.
    auto const setTo = [this](uint64_t& target) {
        return _program.readUleb().transform([&target](uint64_t value) {
            target = value;
            return Step {};
        });
    };
    auto const mark = [this](LineFlags flag) {
        _registers.marks = _registers.marks | flag;
        return Step {};
    };
    switch (LineOpcode { opcode })
    {
        case LineOpcode::Extended: return executeExtended();
        case LineOpcode::Copy: return append();
        case LineOpcode::AdvancePc:
            return _program.readUleb().transform(
                [this](uint64_t count) { return advance(count, _encoding.instructionLength); });
        case LineOpcode::AdvanceLine:
            return _program.readSleb().transform([this](int64_t distance) {
                _registers.line += static_cast<uint64_t>(distance);
                return Step {};
            });
        case LineOpcode::SetFile: return setTo(_registers.file);
        case LineOpcode::SetColumn: return setTo(_registers.column);
        case LineOpcode::NegateStatement:
            _registers.statement =
                _registers.statement == LineFlags::None ? LineFlags::IsStatement : LineFlags::None;
            return Step {};
        case LineOpcode::SetBasicBlock: return mark(LineFlags::BasicBlock);
        case LineOpcode::ConstAddPc: return advanceSpecial(LastSpecialOpcode);
        case LineOpcode::FixedAdvancePc:
            return _program.readU16().transform([this](uint16_t distance) { return advance(distance, 1); });
        case LineOpcode::SetPrologueEnd: return mark(LineFlags::PrologueEnd);
        case LineOpcode::SetEpilogueBegin: return mark(LineFlags::EpilogueBegin);
    }
    return skipOperands(opcode);
}

Expected<LineCursor::Step> LineCursor::executeExtended()
{
    auto const start = _program.offset();
    auto const length = _program.readUleb();
    if (!length.has_value())
        return std::unexpected { length.error() };
    auto content = _program.take(*length);
    if (!content.has_value())
        return std::unexpected { content.error() };
    // One of length 0 has no opcode: zeros that fill up a program.
    auto const opcode = content->readU8();
    if (!opcode.has_value())
        return Step {};
    switch (LineExtendedOpcode { *opcode })
    {
        case LineExtendedOpcode::EndSequence: return endSequence();
        case LineExtendedOpcode::SetAddress: {
            if (content->remaining() != _encoding.addressSize)
                return failure(ErrorCode::BadForm, start);
            return content->readWord(_encoding.addressSize).transform([this](uint64_t address) {
                if (isDeadAddress(address, _encoding.addressSize))
                    return dropSequence();
                _registers.address = address;
                return Step {};
            });
        }
    }
    return Step {};
}

Expected<LineCursor::Step> LineCursor::skipOperands(uint8_t opcode)
{
    auto const count = std::to_integer<unsigned>(_encoding.operandCounts[opcode - 1U]);
    for ([[maybe_unused]] auto const index: std::views::iota(0U, count))
    {
        auto const operand = _program.readUleb();
        if (!operand.has_value())
            return std::unexpected { operand.error() };
    }
    return Step {};
}

LineRow LineCursor::row(LineFlags flags) const noexcept
{
    return LineRow { .address = _registers.address,
                     .file = narrowed(_registers.file, LineRow::NoFile),
                     .line = narrowed(_registers.line, 0),
                     .column = narrowed(_registers.column, 0),
                     .flags = flags };
}

LineCursor::Step LineCursor::append() noexcept
{
    auto const marks = std::exchange(_registers.marks, LineFlags::None);
    if (_sequence == Sequence::Dropped)
        return std::nullopt;
    _sequence = Sequence::Open;
    return row(_registers.statement | marks);
}

LineCursor::Step LineCursor::endSequence() noexcept
{
    _registers.marks = _registers.marks | LineFlags::EndSequence;
    auto const end = append();
    _registers = Registers { .statement = _encoding.statement };
    _sequence = Sequence::Fresh;
    return end;
}

LineCursor::Step LineCursor::dropSequence() noexcept
{
    if (std::exchange(_sequence, Sequence::Dropped) != Sequence::Open)
        return std::nullopt;
    return row(LineFlags::EndSequence);
}

LineCursor::Step LineCursor::advance(uint64_t count, uint8_t size) noexcept
{
    auto const room = std::numeric_limits<uint64_t>::max() - _registers.address;
    if (size != 0 && count > room / size)
        return dropSequence();
    _registers.address += count * size;
    return std::nullopt;
}

LineCursor::Step LineCursor::advanceSpecial(uint8_t opcode) noexcept
{
    auto const count = static_cast<uint64_t>((opcode - _encoding.opcodeBase) / _encoding.lineRange);
    return advance(count, _encoding.instructionLength);
}

Expected<LineTable> LineTable::of(Unit const& unit)
{
    auto const root = unit.root();
    if (!root.has_value())
        return std::unexpected { root.error() };
    auto const place = root->attribute(At::StmtList).and_then([](auto const& found) -> Expected<uint64_t> {
        if (!found.has_value())
            return failure(ErrorCode::NoSection, 0);
        return found->asOffset();
    });
    if (!place.has_value())
        return std::unexpected { place.error() };
    auto section = unit.reader(SectionId::Line, *place);
    if (!section.has_value())
        return std::unexpected { section.error() };

    auto const length = section->readInitialLength();
    if (!length.has_value())
        return std::unexpected { length.error() };
    if (length->format != OffsetFormat::Bits32)
        return failure(ErrorCode::UnsupportedUnit, *place);
    auto content = section->take(length->bytes);
    if (!content.has_value())
        return std::unexpected { content.error() };
    auto const versionStart = content->offset();
    auto const version = content->readU16();
    if (!version.has_value())
        return std::unexpected { version.error() };
    if (*version < OldestVersion || *version > NewestVersion)
        return failure(ErrorCode::UnsupportedVersion, versionStart);
    if (*version >= NewestVersion)
        if (auto const checked = checkAddresses(*content, unit.addressSize()); !checked.has_value())
            return std::unexpected { checked.error() };

    // What the header's tables leave of it is stepped over; the program is the rest of the content.
    auto header = content->readU32().and_then([&content](uint32_t bytes) { return content->take(bytes); });
    if (!header.has_value())
        return std::unexpected { header.error() };
    auto const encoding = readEncoding(*header, unit.addressSize());
    if (!encoding.has_value())
        return std::unexpected { encoding.error() };
    auto const tables = readTables(unit, *root, *header, *version);
    if (!tables.has_value())
        return std::unexpected { tables.error() };

    auto files = std::vector<LineFile> {};
    files.reserve(tables->files.size());
    auto number = *version >= NewestVersion ? uint32_t { 0 } : uint32_t { 1 };
    for (auto const& entry: tables->files)
    {
        files.push_back(fileOf(number, entry, tables->directories));
        ++number;
    }
    return LineTable { *encoding,
                       *content,
                       std::move(files),
                       tables->directories.front().name.value_or(std::string_view {}),
                       unit.limits().pathLength };
}

LineFile const* LineTable::file(uint32_t number) const noexcept
{
    auto const found = std::ranges::lower_bound(_files, number, {}, &LineFile::number);
    return found != _files.end() && found->number == number ? &*found : nullptr;
}

Expected<std::string> LineTable::pathOf(LineFile const& file) const
{
    if (file.problem.has_value() && file.name.empty())
        return std::unexpected { *file.problem };
    // With a problem, what the path counts from is not known: nothing stands for it.
    auto const base = file.problem.has_value() ? std::string_view {} : _compilationDirectory;
    auto path = std::string {};
    for (auto const part: { base, file.directory, file.name })
    {
        if (part.empty())
            continue;
        if (isAbsolute(part))
            path.clear();
        else if (!path.empty() && !path.ends_with('/') && !path.ends_with('\\'))
            path += '/';
        path += part;
    }
    if (path.size() > _pathLength)
        return failure(ErrorCode::LimitReached, _program.offset());
    return path;
}

} // namespace isoline::dwarf
