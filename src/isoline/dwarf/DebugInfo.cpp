// SPDX-License-Identifier: Apache-2.0
#include <isoline/dwarf/DebugInfo.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include <isoline/dwarf/ByteReader.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Limits.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/dwarf/Unit.hpp>
#include <isoline/dwarf/detail/Abbreviations.hpp>
#include <isoline/dwarf/detail/Context.hpp>

namespace isoline::dwarf
{

namespace
{

    using detail::Context;
    using detail::UnitHeader;

    constexpr auto OldestVersion = uint16_t { 4 };
    constexpr auto NewestVersion = uint16_t { 5 };

    /// Reads the fields behind the version into @p header.
    /// @return Why a field cannot be read, if so.
    [[nodiscard]] Expected<void> readFields(ByteReader& unit, UnitHeader& header)
    {
        // Version 5 puts the type and the address size first.
        if (header.version == NewestVersion)
        {
            auto const type = unit.readU8();
            if (!type.has_value())
                return std::unexpected { type.error() };
            header.type = UnitType { *type };
            auto const addressSize = unit.readU8();
            if (!addressSize.has_value())
                return std::unexpected { addressSize.error() };
            header.addressSize = *addressSize;
        }
        auto const abbreviations = unit.readU32();
        if (!abbreviations.has_value())
            return std::unexpected { abbreviations.error() };
        header.abbreviations = *abbreviations;
        if (header.version == NewestVersion)
            return {};
        return unit.readU8().transform([&header](uint8_t size) { header.addressSize = size; });
    }

    /// Whether the entries of a unit with @p header can be read.
    [[nodiscard]] bool isSupported(UnitHeader const& header) noexcept
    {
        return (header.type == UnitType::Compile || header.type == UnitType::Partial)
               && (header.addressSize == sizeof(uint32_t) || header.addressSize == sizeof(uint64_t));
    }

    /// Reads the header of a unit up to its entries.
    /// @param unit A reader of the unit behind its length.
    /// @param format The format its length chose.
    /// @param offset Where the unit begins.
    /// @param abbreviationsSize The size of .debug_abbrev.
    /// @return The header, whose problem says what is wrong with it.
    [[nodiscard]] UnitHeader readHeader(ByteReader unit,
                                        OffsetFormat format,
                                        uint64_t offset,
                                        uint64_t abbreviationsSize)
    {
        auto header = UnitHeader { .offset = static_cast<uint32_t>(offset),
                                   .end = static_cast<uint32_t>(unit.offset() + unit.remaining()) };
        header.entries = header.end;
        auto const refuse = [&header](Error const& error) {
            header.problem = error;
            return header;
        };
        auto const refuseUnit = [&](ErrorCode code) {
            return refuse(Error { .code = code, .section = SectionId::Info, .offset = offset });
        };
        auto const version = unit.readU16();
        if (!version.has_value())
            return refuse(version.error());
        header.version = *version;
        if (header.version < OldestVersion || header.version > NewestVersion)
            return refuseUnit(ErrorCode::UnsupportedVersion);
        if (format == OffsetFormat::Bits64)
            return refuseUnit(ErrorCode::UnsupportedUnit);
        if (auto const read = readFields(unit, header); !read.has_value())
            return refuse(read.error());
        header.entries = static_cast<uint32_t>(unit.offset());
        if (!isSupported(header))
            return refuseUnit(ErrorCode::UnsupportedUnit);
        if (abbreviationsSize == 0)
            return refuse(Error { .code = ErrorCode::NoSection, .section = SectionId::Abbrev, .offset = 0 });
        if (header.abbreviations >= abbreviationsSize)
            return refuse(Error {
                .code = ErrorCode::BadOffset, .section = SectionId::Abbrev, .offset = header.abbreviations });
        return header;
    }

    /// Reads the headers of all units.
    [[nodiscard]] Expected<std::vector<UnitHeader>> readHeaders(Context& context)
    {
        auto headers = std::vector<UnitHeader> {};
        auto info = ByteReader { context.sections[SectionId::Info], SectionId::Info, context.counters };
        while (!info.atEnd())
        {
            auto const offset = info.offset();
            if (headers.size() == context.limits.units)
                return std::unexpected { Error {
                    .code = ErrorCode::LimitReached, .section = SectionId::Info, .offset = offset } };
            auto const length = info.readInitialLength();
            if (!length.has_value())
                return std::unexpected { length.error() };
            auto const unit = info.take(length->bytes);
            if (!unit.has_value())
                return std::unexpected { Error {
                    .code = unit.error().code, .section = SectionId::Info, .offset = offset } };
            headers.push_back(
                readHeader(*unit, length->format, offset, context.sections[SectionId::Abbrev].size()));
        }
        return headers;
    }

    /// The tables that the units with @p headers name, each up to the next one.
    [[nodiscard]] std::vector<detail::AbbreviationTable> tablesOf(std::span<UnitHeader const> headers,
                                                                  uint32_t sectionSize)
    {
        auto begins = std::vector<uint32_t> {};
        for (auto const& header: headers)
            if (!header.problem.has_value())
                begins.push_back(header.abbreviations);
        std::ranges::sort(begins);
        auto const repeated = std::ranges::unique(begins);
        begins.erase(repeated.begin(), repeated.end());
        auto tables = std::vector<detail::AbbreviationTable> {};
        tables.reserve(begins.size());
        for (auto const index: std::views::iota(std::size_t { 0 }, begins.size()))
            tables.emplace_back(begins[index], index + 1 < begins.size() ? begins[index + 1] : sectionSize);
        return tables;
    }

} // namespace

Unit const* detail::Context::unitAt(uint64_t offset) const noexcept
{
    // Units follow one another without a gap.
    auto const unit = std::ranges::upper_bound(units, offset, {}, &Unit::endOffset);
    return unit != units.end() ? &*unit : nullptr;
}

Expected<Entry> detail::Context::entryAt(uint64_t offset) const
{
    auto const* const unit = unitAt(offset);
    if (unit == nullptr)
        return std::unexpected { Error {
            .code = ErrorCode::BadOffset, .section = SectionId::Info, .offset = offset } };
    return unit->entryAt(offset);
}

Expected<DebugInfo> DebugInfo::of(Sections const& sections, Limits const& limits)
{
    for (auto const& row: SectionTable)
        if (sections[row.section].size() > limits.sectionSize)
            return std::unexpected { Error {
                .code = ErrorCode::LimitReached, .section = row.section, .offset = limits.sectionSize } };
    if (sections[SectionId::Info].empty())
        return std::unexpected { Error {
            .code = ErrorCode::NoSection, .section = SectionId::Info, .offset = 0 } };
    auto context = std::make_unique<Context>(sections, limits);
    auto const headers = readHeaders(*context);
    if (!headers.has_value())
        return std::unexpected { headers.error() };
    auto& tables = context->abbreviations;
    tables = tablesOf(*headers, static_cast<uint32_t>(sections[SectionId::Abbrev].size()));
    context->units.reserve(headers->size());
    for (auto const& header: *headers)
    {
        // For a unit with a problem any table does: none of its entries is read.
        auto const table =
            std::ranges::lower_bound(tables, header.abbreviations, {}, &detail::AbbreviationTable::begin);
        context->units.push_back(
            Unit { *context, header, static_cast<uint32_t>(std::ranges::distance(tables.begin(), table)) });
    }
    return DebugInfo { std::move(context) };
}

DebugInfo::DebugInfo(std::unique_ptr<detail::Context> context) noexcept: _context { std::move(context) }
{
}

DebugInfo::DebugInfo(DebugInfo&& other) noexcept = default;
DebugInfo& DebugInfo::operator=(DebugInfo&& other) noexcept = default;
DebugInfo::~DebugInfo() = default;

std::span<Unit const> DebugInfo::units() const noexcept
{
    return _context->units;
}

Unit const* DebugInfo::unitAt(uint64_t offset) const noexcept
{
    return _context->unitAt(offset);
}

Expected<Entry> DebugInfo::entryAt(uint64_t offset) const
{
    return _context->entryAt(offset);
}

Sections const& DebugInfo::sections() const noexcept
{
    return _context->sections;
}

ReadCounters const& DebugInfo::counters() const noexcept
{
    return _context->counters;
}

uint64_t DebugInfo::keptBytes() const noexcept
{
    auto bytes = uint64_t { sizeof(Context) } + (_context->units.capacity() * sizeof(Unit))
                 + (_context->abbreviations.capacity() * sizeof(detail::AbbreviationTable));
    for (auto const& table: _context->abbreviations)
        bytes += table.keptBytes();
    return bytes;
}

} // namespace isoline::dwarf
