// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <initializer_list>
#include <map>
#include <ranges>
#include <string_view>
#include <utility>

#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/testing/SectionBuilder.hpp>

namespace isoline::symbols::testing
{

/// One attribute of an entry, with its value.
struct Given
{
    dwarf::At name = dwarf::At::Null;
    dwarf::Form form = dwarf::Form::Addr;
    dwarf::testing::Bytes value {};
};

/// A name.
[[nodiscard]] inline Given named(std::string_view text, dwarf::At name = dwarf::At::Name)
{
    return { name, dwarf::Form::String, dwarf::testing::Bytes {}.string(text) };
}

/// A number without a sign.
[[nodiscard]] inline Given number(dwarf::At name, uint64_t value)
{
    return { name, dwarf::Form::Udata, dwarf::testing::Bytes {}.uleb(value) };
}

/// A number with a sign.
[[nodiscard]] inline Given negative(dwarf::At name, int64_t value)
{
    return { name, dwarf::Form::Sdata, dwarf::testing::Bytes {}.sleb(value) };
}

/// A flag that is set.
[[nodiscard]] inline Given flag(dwarf::At name)
{
    return { name, dwarf::Form::FlagPresent, {} };
}

/// A reference to an entry of the same or another unit.
[[nodiscard]] inline Given refers(dwarf::At name, uint32_t entry)
{
    return { name, dwarf::Form::RefAddr, dwarf::testing::Bytes {}.u32(entry) };
}

/// The type of an entry.
[[nodiscard]] inline Given ofType(uint32_t type)
{
    return refers(dwarf::At::Type, type);
}

/// An expression.
[[nodiscard]] inline Given expression(dwarf::At name, dwarf::testing::Bytes const& bytes)
{
    return { name, dwarf::Form::Exprloc, dwarf::testing::Bytes {}.uleb(bytes.size()).append(bytes) };
}

/// A place that is a value: a local of 8 bytes divided by -3, as clang writes `x / -3`.
[[nodiscard]] inline dwarf::testing::Bytes quotientOfLocal(uint32_t local)
{
    using dwarf::Op;
    auto const code = [](Op op) {
        return std::to_underlying(op);
    };
    return dwarf::testing::Bytes {}
        .u8(code(Op::WASMLocation))
        .u8(0)
        .uleb(local)
        .u8(code(Op::Consts))
        .sleb(-3)
        .u8(code(Op::Div))
        .u8(code(Op::StackValue));
}

/// Debug information made by hand, entry by entry, in units.
class Description
{
  public:
    /// Begins the first unit, whose root is open.
    /// @param root The attributes of the root.
    explicit Description(dwarf::testing::UnitOptions const& options = {},
                         std::initializer_list<Given> root = {}):
        _options { options }
    {
        unit(root);
    }

    /// An entry of a location list: from where up to where, and the expression.
    struct ListRow
    {
        uint32_t begin = 0;
        uint32_t end = 0;
        dwarf::testing::Bytes expression {};
    };

    /// Adds a location list, in the form of version 4.
    /// @return The attribute that names it.
    [[nodiscard]] Given listed(std::vector<ListRow> const& rows)
    {
        auto& section = _builder.section(dwarf::SectionId::Loc);
        auto const offset = section.size();
        for (auto const& row: rows)
            section.u32(row.begin)
                .u32(row.end)
                .u16(static_cast<uint16_t>(row.expression.size()))
                .append(row.expression);
        section.u32(0).u32(0);
        return { dwarf::At::Location, dwarf::Form::SecOffset, dwarf::testing::Bytes {}.u32(offset) };
    }

    /// Ends the unit and begins another one.
    /// @param root The attributes of its root.
    void unit(std::initializer_list<Given> root = {})
    {
        close();
        _builder.unit(_options);
        begin(dwarf::Tag::CompileUnit, root);
    }

    /// Ends the unit.
    void close()
    {
        while (_open > 0)
            end();
    }

    /// Adds an entry without children.
    /// @return Its place.
    uint32_t add(dwarf::Tag tag, std::initializer_list<Given> attributes)
    {
        return write(tag, dwarf::HasChildren::No, attributes);
    }

    /// Adds an entry whose children follow, up to end().
    /// @return Its place.
    uint32_t begin(dwarf::Tag tag, std::initializer_list<Given> attributes)
    {
        ++_open;
        return write(tag, dwarf::HasChildren::Yes, attributes);
    }

    /// Adds many entries without attributes and children, which share an abbreviation.
    void addMany(dwarf::Tag tag, uint32_t count)
    {
        if (count == 0)
            return;
        add(tag, {});
        auto& entries = _builder.section(dwarf::SectionId::Info);
        for ([[maybe_unused]] auto const index: std::views::iota(1U, count))
            entries.uleb(_code);
    }

    /// Ends the children of the entry that began last.
    void end()
    {
        --_open;
        _builder.endChildren();
    }

    /// Lets the last attribute of an entry, a reference, lead elsewhere.
    void retarget(uint32_t entry, uint32_t target)
    {
        _builder.section(dwarf::SectionId::Info).patch(_ends.at(entry) - 4, target, 4);
    }

    /// Adds a base type.
    uint32_t base(std::string_view name, dwarf::Encoding encoding, uint64_t bytes)
    {
        return add(dwarf::Tag::BaseType,
                   { named(name),
                     number(dwarf::At::Encoding, std::to_underlying(encoding)),
                     number(dwarf::At::ByteSize, bytes) });
    }

    /// Adds `int`.
    uint32_t integer() { return base("int", dwarf::Encoding::Signed, 4); }

    /// Adds a type that leads to another: a pointer, `const`, a reference.
    uint32_t leading(dwarf::Tag tag, uint32_t target) { return add(tag, { ofType(target) }); }

    /// Adds an array type.
    uint32_t array(uint32_t element, std::initializer_list<uint64_t> counts)
    {
        auto const entry = begin(dwarf::Tag::ArrayType, { ofType(element) });
        for (auto const count: counts)
            add(dwarf::Tag::SubrangeType, { number(dwarf::At::Count, count) });
        end();
        return entry;
    }

    /// Adds a member at an offset.
    uint32_t member(std::string_view name, uint32_t type, uint64_t offset)
    {
        return add(dwarf::Tag::Member,
                   { named(name), ofType(type), number(dwarf::At::DataMemberLocation, offset) });
    }

    /// The sections, to add to those that entries do not write.
    [[nodiscard]] dwarf::testing::SectionBuilder& builder() noexcept { return _builder; }

    /// Ends all and opens it. The result reads this object, which must stay as it is.
    [[nodiscard]] dwarf::DebugInfo open()
    {
        close();
        auto info = dwarf::DebugInfo::of(_builder.sections());
        REQUIRE(info.has_value());
        return *std::move(info);
    }

  private:
    uint32_t write(dwarf::Tag tag, dwarf::HasChildren children, std::initializer_list<Given> attributes)
    {
        // Each entry has an abbreviation of its own.
        if (_code == 0)
            _builder.abbreviationTable();
        auto& abbreviations = _builder.section(dwarf::SectionId::Abbrev);
        abbreviations.uleb(++_code).uleb(std::to_underlying(tag)).u8(std::to_underlying(children));
        auto values = dwarf::testing::Bytes {};
        for (auto const& each: attributes)
        {
            abbreviations.uleb(std::to_underlying(each.name)).uleb(std::to_underlying(each.form));
            values.append(each.value);
        }
        abbreviations.uleb(0).uleb(0);
        auto const offset = _builder.entry(_code, values);
        _ends[offset] = _builder.section(dwarf::SectionId::Info).size();
        return offset;
    }

    dwarf::testing::UnitOptions _options;
    dwarf::testing::SectionBuilder _builder;
    std::map<uint32_t, uint32_t> _ends; ///< Where each entry ends.
    uint32_t _code = 0;
    uint32_t _open = 0;
};

} // namespace isoline::symbols::testing
