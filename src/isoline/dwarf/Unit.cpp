// SPDX-License-Identifier: Apache-2.0
#include <isoline/dwarf/Unit.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string_view>

#include <isoline/dwarf/Attribute.hpp>
#include <isoline/dwarf/ByteReader.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Limits.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/dwarf/detail/Abbreviations.hpp>
#include <isoline/dwarf/detail/Context.hpp>

namespace isoline::dwarf
{

namespace detail
{

    /// A section in which each unit has a table of its own, and names its elements by number.
    struct IndexTable
    {
        /// What the elements of a table are.
        enum class Element : uint8_t
        {
            Offset,  ///< Offsets into another section, as many as the table's length says.
            Address, ///< Addresses, as many as the table's length says.
            List,    ///< Offsets from the first of them, as many as a number before it says.
        };

        std::size_t base;   ///< Which of Unit::_bases is the unit's.
        SectionId section;  ///< The section.
        At attribute;       ///< The root's attribute that says where the elements begin.
        uint8_t headerSize; ///< The bytes of the table before them.
        Element element;    ///< What they are.
    };

} // namespace detail

namespace
{

    using detail::IndexTable;

    constexpr auto Strings = IndexTable { .base = 0,
                                          .section = SectionId::StrOffsets,
                                          .attribute = At::StrOffsetsBase,
                                          .headerSize = 8,
                                          .element = IndexTable::Element::Offset };
    constexpr auto Addresses = IndexTable { .base = 1,
                                            .section = SectionId::Addr,
                                            .attribute = At::AddrBase,
                                            .headerSize = 8,
                                            .element = IndexTable::Element::Address };
    constexpr auto RangeLists = IndexTable { .base = 2,
                                             .section = SectionId::RngLists,
                                             .attribute = At::RnglistsBase,
                                             .headerSize = 12,
                                             .element = IndexTable::Element::List };
    constexpr auto LocationLists = IndexTable { .base = 3,
                                                .section = SectionId::LocLists,
                                                .attribute = At::LoclistsBase,
                                                .headerSize = 12,
                                                .element = IndexTable::Element::List };
    constexpr auto IndexTables = std::array { Strings, Addresses, RangeLists, LocationLists };
    static_assert(IndexTables.size() == Unit::IndexTableCount);

    /// The version of the tables, whatever that of the unit.
    constexpr auto IndexTableVersion = uint16_t { 5 };

    /// The elements of a unit's table.
    struct Elements
    {
        uint64_t count = 0; ///< How many there are.
        uint8_t size = 0;   ///< The bytes of one.
    };

    /// Reads the header of a table.
    /// @param header A reader of the header and all behind it.
    /// @param table Which table it is.
    /// @param addressSize The unit's.
    /// @return Its elements; nothing if this is no such header, or its elements do not fit the section.
    [[nodiscard]] std::optional<Elements> elementsOf(ByteReader header,
                                                     IndexTable const& table,
                                                     uint8_t addressSize)
    {
        auto const length = header.readInitialLength();
        if (!length.has_value() || length->format != OffsetFormat::Bits32)
            return std::nullopt;
        auto content = header.take(length->bytes);
        if (!content.has_value() || content->readU16() != IndexTableVersion)
            return std::nullopt;
        if (table.element == IndexTable::Element::Offset)
        {
            constexpr auto Size = uint8_t { sizeof(uint32_t) };
            // Two unused bytes.
            if (!content->readU16().has_value())
                return std::nullopt;
            return Elements { .count = content->remaining() / Size, .size = Size };
        }
        // The address size, and that of a segment, which Wasm has none of.
        if (content->readU8() != addressSize || content->readU8() != uint8_t { 0 })
            return std::nullopt;
        if (table.element == IndexTable::Element::Address)
            return Elements { .count = content->remaining() / addressSize, .size = addressSize };
        constexpr auto Size = uint8_t { sizeof(uint32_t) };
        auto const count = content->readU32();
        if (!count.has_value() || *count > content->remaining() / Size)
            return std::nullopt;
        return Elements { .count = *count, .size = Size };
    }

    /// A failure to look something up.
    [[nodiscard]] std::unexpected<Error> lookupFailure(ErrorCode code,
                                                       SectionId section,
                                                       uint64_t offset) noexcept
    {
        return std::unexpected { Error { .code = code, .section = section, .offset = offset } };
    }

} // namespace

Limits const& Unit::limits() const noexcept
{
    return _context->limits;
}

uint32_t Unit::abbreviationsEnd() const noexcept
{
    return _context->abbreviations[_abbreviationTable].end();
}

ByteReader Unit::readerWithin(SectionId section, uint64_t begin, uint64_t end) const noexcept
{
    return ByteReader { _context->sections[section], section, _context->counters, begin, end };
}

Expected<ByteReader> Unit::reader(SectionId section, uint64_t offset) const
{
    auto const size = uint64_t { _context->sections[section].size() };
    if (size == 0)
        return lookupFailure(ErrorCode::NoSection, section, offset);
    if (offset > size)
        return lookupFailure(ErrorCode::BadOffset, section, offset);
    return readerWithin(section, offset, size);
}

Expected<std::string_view> Unit::text(SectionId section, uint64_t offset, uint64_t longest) const
{
    return reader(section, offset).and_then([&](ByteReader bytes) -> Expected<std::string_view> {
        if (bytes.atEnd())
            return lookupFailure(ErrorCode::BadOffset, section, offset);
        return bytes.readString(std::min(longest, uint64_t { limits().stringLength }));
    });
}

Expected<Unit::Step> Unit::stepAt(uint32_t offset, uint32_t depth) const
{
    auto info = readerWithin(SectionId::Info, offset, _header.end);
    auto const code = info.readUleb();
    if (!code.has_value())
        return std::unexpected { code.error() };
    auto const behind = static_cast<uint32_t>(info.offset());
    if (*code == 0)
        return Step { .entry = std::nullopt, .next = behind };
    if (depth > limits().entryDepth)
        return lookupFailure(ErrorCode::TooDeep, SectionId::Info, offset);
    auto& table = _context->abbreviations[_abbreviationTable];
    auto const abbreviation =
        table.find(*code, readerWithin(SectionId::Abbrev, table.begin(), table.end()), limits());
    if (!abbreviation.has_value())
        return std::unexpected { abbreviation.error() };
    if (*abbreviation == nullptr)
        return lookupFailure(ErrorCode::BadAbbreviation, SectionId::Info, offset);
    return Step { .entry = Entry { *this, offset, behind, static_cast<uint16_t>(depth), **abbreviation },
                  .next = behind };
}

Expected<Entry> Unit::entryAt(uint64_t offset) const
{
    if (_header.problem.has_value())
        return std::unexpected { *_header.problem };
    if (offset < _header.entries || offset >= _header.end)
        return lookupFailure(ErrorCode::BadOffset, SectionId::Info, offset);
    return stepAt(static_cast<uint32_t>(offset), 1).and_then([offset](Step const& step) -> Expected<Entry> {
        if (!step.entry.has_value())
            return lookupFailure(ErrorCode::BadOffset, SectionId::Info, offset);
        return *step.entry;
    });
}

Expected<Entry> Unit::root() const
{
    return entryAt(_header.entries);
}

Expected<Entry> Unit::entryInAnyUnit(uint64_t offset) const
{
    return _context->entryAt(offset);
}

void Unit::readBases() const
{
    if (_basesRead == Bases::Read)
        return;
    _basesRead = Bases::Read;
    auto const entry = root();
    if (!entry.has_value())
    {
        _baseAddress = std::unexpected { entry.error() };
        return;
    }
    auto cursor = entry->attributes();
    auto low = std::optional<Attribute> {};
    auto attribute = cursor.next();
    while (attribute.has_value() && attribute->has_value())
    {
        auto const name = (*attribute)->name();
        auto const table = std::ranges::find(IndexTables, name, &IndexTable::attribute);
        if (table != IndexTables.end() && (*attribute)->form() == Form::SecOffset)
            _bases[table->base] = static_cast<uint32_t>((*attribute)->asOffset().value_or(0));
        if (name == At::LowPc && !low.has_value())
            low = *attribute;
        attribute = cursor.next();
    }
    // What stands before an attribute that cannot be read counts. The address may be an index, which needs
    // the tables.
    if (low.has_value())
        _baseAddress = low->asAddress();
    else if (!attribute.has_value())
        _baseAddress = std::unexpected { attribute.error() };
}

Expected<uint64_t> Unit::baseAddress() const
{
    readBases();
    return _baseAddress;
}

Expected<uint64_t> Unit::indexed(detail::IndexTable const& table, uint64_t index) const
{
    if (_header.problem.has_value())
        return std::unexpected { *_header.problem };
    if (_context->sections[table.section].empty())
        return lookupFailure(ErrorCode::NoSection, table.section, 0);
    readBases();
    auto const base = _bases[table.base];
    if (base < table.headerSize)
        return lookupFailure(ErrorCode::BadOffset, table.section, base);
    auto const elements = reader(table.section, base - table.headerSize).transform([&](ByteReader header) {
        return elementsOf(header, table, addressSize());
    });
    if (!elements.has_value() || !elements->has_value() || index >= (*elements)->count)
        return lookupFailure(ErrorCode::BadOffset, table.section, base);
    auto const size = (*elements)->size;
    auto const end = uint64_t { _context->sections[table.section].size() };
    auto const value = readerWithin(table.section, base + (index * size), end).readWord(size);
    if (table.element != IndexTable::Element::List || !value.has_value())
        return value;
    if (*value >= end - base)
        return lookupFailure(ErrorCode::BadOffset, table.section, base + (index * size));
    return base + *value;
}

Expected<uint64_t> Unit::addressAt(uint64_t index) const
{
    return indexed(Addresses, index);
}

Expected<std::string_view> Unit::stringAt(uint64_t index, uint64_t longest) const
{
    return indexed(Strings, index).and_then([this, longest](uint64_t offset) {
        return text(SectionId::Str, offset, longest);
    });
}

Expected<uint64_t> Unit::rangeListAt(uint64_t index) const
{
    return indexed(RangeLists, index);
}

Expected<uint64_t> Unit::locationListAt(uint64_t index) const
{
    return indexed(LocationLists, index);
}

} // namespace isoline::dwarf
