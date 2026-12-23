// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Sections.hpp>

// Builds debug sections by hand, so that a test says what is in them, wrong things too.

namespace isoline::dwarf::testing
{

/// Bytes written one value after another, little endian. Each function gives the object again, to chain them.
class Bytes
{
  public:
    /// Nothing yet.
    Bytes() = default;

    /// Writes a number of @p size bytes, 1 to 8.
    Bytes& word(uint64_t value, std::size_t size)
    {
        for (auto const index: std::views::iota(std::size_t { 0 }, size))
            _bytes.push_back(static_cast<std::byte>(value >> (8 * index)));
        return *this;
    }

    /// Writes one byte.
    Bytes& u8(uint64_t value) { return word(value, 1); }
    /// Writes 2 bytes.
    Bytes& u16(uint64_t value) { return word(value, 2); }
    /// Writes 4 bytes.
    Bytes& u32(uint64_t value) { return word(value, 4); }
    /// Writes 8 bytes.
    Bytes& u64(uint64_t value) { return word(value, 8); }

    /// Writes an unsigned LEB128 number.
    Bytes& uleb(uint64_t value)
    {
        while (value >= 0x80)
        {
            u8((value & 0x7f) | 0x80);
            value >>= 7U;
        }
        return u8(value);
    }

    /// Writes a signed LEB128 number.
    Bytes& sleb(int64_t value)
    {
        while (value < -0x40 || value >= 0x40)
        {
            u8((static_cast<uint64_t>(value) & 0x7f) | 0x80);
            value >>= 7U;
        }
        return u8(static_cast<uint64_t>(value) & 0x7f);
    }

    /// Writes a string and the zero byte that ends it.
    Bytes& string(std::string_view text)
    {
        for (auto const character: text)
            u8(static_cast<uint8_t>(character));
        return u8(0);
    }

    /// Writes bytes given as numbers.
    Bytes& raw(std::initializer_list<uint8_t> bytes)
    {
        for (auto const byte: bytes)
            u8(byte);
        return *this;
    }

    /// Writes what @p other holds.
    Bytes& append(Bytes const& other)
    {
        for (auto const byte: other._bytes)
            _bytes.push_back(byte);
        return *this;
    }

    /// Overwrites the number of @p size bytes at @p offset, which was written before.
    void patch(std::size_t offset, uint64_t value, std::size_t size)
    {
        for (auto const index: std::views::iota(std::size_t { 0 }, size))
            _bytes[offset + index] = static_cast<std::byte>(value >> (8 * index));
    }

    /// Drops everything from @p size on.
    void truncate(std::size_t size) { _bytes.resize(size); }

    /// How many bytes were written.
    [[nodiscard]] uint32_t size() const noexcept { return static_cast<uint32_t>(_bytes.size()); }

    /// What was written, until more is.
    [[nodiscard]] std::span<std::byte const> view() const noexcept { return _bytes; }

  private:
    std::vector<std::byte> _bytes;
};

/// The name and form of one attribute in an abbreviation.
struct Specification
{
    At name = At::Null;     ///< The name.
    Form form = Form::Addr; ///< The form.
    int64_t implicit = 0;   ///< The value, written for Form::ImplicitConst alone.
};

/// What the header of a unit says.
struct UnitOptions
{
    uint16_t version = 5;                     ///< The version.
    uint8_t addressSize = 4;                  ///< The bytes of an address.
    UnitType type = UnitType::Compile;        ///< The type, written from version 5 on.
    std::optional<uint32_t> abbreviations {}; ///< Its abbreviations; else the table begun last.
};

/// Builds the sections of one module.
///
/// Abbreviations go into a table, begun by abbreviationTable() or by the first abbreviation; entries go into
/// a unit, begun by unit(). Each ends where the next one begins, or at sections(). Lists of children are
/// ended by the test, with endChildren().
class SectionBuilder
{
  public:
    /// The bytes of a section, to write by hand.
    [[nodiscard]] Bytes& section(SectionId id) noexcept { return _sections[std::to_underlying(id)]; }

    /// Begins a table of abbreviations.
    /// @return Its offset.
    uint32_t abbreviationTable()
    {
        endAbbreviations();
        _table = section(SectionId::Abbrev).size();
        return *_table;
    }

    /// Declares an abbreviation.
    void abbreviation(uint32_t code,
                      Tag tag,
                      HasChildren children,
                      std::initializer_list<Specification> attributes = {})
    {
        if (!_table.has_value())
            abbreviationTable();
        auto& bytes = section(SectionId::Abbrev);
        bytes.uleb(code).uleb(std::to_underlying(tag)).u8(std::to_underlying(children));
        for (auto const& attribute: attributes)
        {
            bytes.uleb(std::to_underlying(attribute.name)).uleb(std::to_underlying(attribute.form));
            if (attribute.form == Form::ImplicitConst)
                bytes.sleb(attribute.implicit);
        }
        bytes.uleb(0).uleb(0);
    }

    /// Begins a unit.
    /// @return Its offset.
    uint32_t unit(UnitOptions const& options = {})
    {
        endUnit();
        auto& bytes = section(SectionId::Info);
        _unit = bytes.size();
        auto const abbreviations = options.abbreviations.value_or(_table.value_or(0));
        bytes.u32(0).u16(options.version);
        if (options.version >= 5)
            bytes.u8(std::to_underlying(options.type)).u8(options.addressSize).u32(abbreviations);
        else
            bytes.u32(abbreviations).u8(options.addressSize);
        return *_unit;
    }

    /// Writes an entry.
    /// @param code Its abbreviation.
    /// @param values The values of its attributes.
    /// @return Its offset.
    uint32_t entry(uint32_t code, Bytes const& values = {})
    {
        auto& bytes = section(SectionId::Info);
        auto const offset = bytes.size();
        bytes.uleb(code).append(values);
        return offset;
    }

    /// Ends a list of children.
    void endChildren() { section(SectionId::Info).u8(0); }

    /// Writes a string into .debug_str or .debug_line_str.
    /// @return Its offset.
    uint32_t string(std::string_view text, SectionId id = SectionId::Str)
    {
        auto const offset = section(id).size();
        section(id).string(text);
        return offset;
    }

    /// Writes a unit's table of string offsets.
    /// @return Where its elements begin: DW_AT_str_offsets_base.
    uint32_t stringOffsets(std::initializer_list<uint32_t> offsets)
    {
        auto& bytes = section(SectionId::StrOffsets);
        bytes.u32(4 + (4 * offsets.size())).u16(5).u16(0);
        return elements(bytes, offsets, 4);
    }

    /// Writes a unit's table of addresses.
    /// @return Where its elements begin: DW_AT_addr_base.
    uint32_t addresses(uint8_t addressSize, std::initializer_list<uint64_t> values)
    {
        auto& bytes = section(SectionId::Addr);
        bytes.u32(4 + (addressSize * values.size())).u16(5).u8(addressSize).u8(0);
        return elements(bytes, values, addressSize);
    }

    /// Writes a unit's range or location lists.
    /// @param id SectionId::RngLists or SectionId::LocLists.
    /// @param addressSize The bytes of an address.
    /// @param offsets Where each list begins, counted from the first of these offsets.
    /// @param lists The lists.
    /// @return Where the offsets begin: DW_AT_rnglists_base, DW_AT_loclists_base.
    uint32_t lists(SectionId id,
                   uint8_t addressSize,
                   std::initializer_list<uint32_t> offsets,
                   Bytes const& lists)
    {
        auto& bytes = section(id);
        bytes.u32(8 + (4 * offsets.size()) + lists.size()).u16(5).u8(addressSize).u8(0).u32(offsets.size());
        auto const base = elements(bytes, offsets, 4);
        bytes.append(lists);
        return base;
    }

    /// Ends the last table and the last unit.
    /// @return The sections, valid until something more is written or the builder goes.
    [[nodiscard]] Sections sections()
    {
        endAbbreviations();
        endUnit();
        auto result = Sections {};
        for (auto const& row: SectionTable)
            result[row.section] = section(row.section).view();
        return result;
    }

  private:
    template <typename Number>
    static uint32_t elements(Bytes& bytes, std::initializer_list<Number> values, std::size_t size)
    {
        auto const base = bytes.size();
        for (auto const value: values)
            bytes.word(value, size);
        return base;
    }

    void endAbbreviations()
    {
        if (_table.has_value())
            section(SectionId::Abbrev).u8(0);
        _table.reset();
    }

    void endUnit()
    {
        if (_unit.has_value())
            section(SectionId::Info).patch(*_unit, section(SectionId::Info).size() - *_unit - 4, 4);
        _unit.reset();
    }

    std::array<Bytes, SectionCount> _sections {};
    std::optional<uint32_t> _table;
    std::optional<uint32_t> _unit;
};

} // namespace isoline::dwarf::testing
