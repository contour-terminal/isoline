// SPDX-License-Identifier: Apache-2.0
#include <isoline/dwarf/detail/Abbreviations.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <limits>
#include <memory>
#include <utility>

#include <isoline/dwarf/ByteReader.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Limits.hpp>
#include <isoline/dwarf/detail/Forms.hpp>

namespace isoline::dwarf::detail
{

namespace
{

    /// Reads a number that fits @p Number, which 0 alone may end a list with.
    template <typename Number>
    [[nodiscard]] Expected<Number> readNumber(ByteReader& section)
    {
        auto const offset = section.offset();
        auto const value = section.readUleb();
        if (!value.has_value())
            return std::unexpected { value.error() };
        if (*value > std::numeric_limits<Number>::max())
            return std::unexpected { Error {
                .code = ErrorCode::BadAbbreviation, .section = section.section(), .offset = offset } };
        return static_cast<Number>(*value);
    }

    /// Adds a value of @p form to the sizes of @p abbreviation.
    void addSize(Abbreviation& abbreviation, Form form) noexcept
    {
        auto const* const row = rowOf(form);
        auto const isKnown =
            row != nullptr && (row->shape == ValueShape::Fixed || row->shape == ValueShape::Address);
        auto const bytes = uint32_t { abbreviation.fixedBytes } + (isKnown ? row->size : 0U);
        // A sum beyond its member, which only raised limits allow, is found by walking too.
        if (!isKnown || bytes > std::numeric_limits<uint16_t>::max()
            || abbreviation.addresses == std::numeric_limits<uint16_t>::max())
        {
            abbreviation.sizes = ValueSizes::Varying;
            return;
        }
        abbreviation.fixedBytes = static_cast<uint16_t>(bytes);
        if (row->shape == ValueShape::Address)
            ++abbreviation.addresses;
    }

    /// Reads the names and forms of @p abbreviation up to their end.
    [[nodiscard]] Expected<void> readSpecifications(ByteReader& section,
                                                    Abbreviation& abbreviation,
                                                    Limits const& limits)
    {
        auto count = 0U;
        while (true)
        {
            auto const offset = section.offset();
            auto const name = readNumber<uint16_t>(section);
            if (!name.has_value())
                return std::unexpected { name.error() };
            auto const form = readNumber<uint16_t>(section);
            if (!form.has_value())
                return std::unexpected { form.error() };
            if (*name == 0 && *form == 0)
                return {};
            if (*name == 0 || *form == 0)
                return std::unexpected { Error {
                    .code = ErrorCode::BadAbbreviation, .section = section.section(), .offset = offset } };
            if (count == limits.entryAttributes)
                return std::unexpected { Error {
                    .code = ErrorCode::LimitReached, .section = section.section(), .offset = offset } };
            ++count;
            if (Form { *form } == Form::ImplicitConst)
                if (auto const value = section.readSleb(); !value.has_value())
                    return std::unexpected { value.error() };
            addSize(abbreviation, Form { *form });
        }
    }

    /// Reads the declaration behind its number, @p code.
    [[nodiscard]] Expected<Abbreviation> readDeclaration(ByteReader& section,
                                                         uint32_t code,
                                                         Limits const& limits)
    {
        auto const tag = readNumber<uint16_t>(section);
        if (!tag.has_value())
            return std::unexpected { tag.error() };
        auto const offset = section.offset();
        auto const children = section.readU8();
        if (!children.has_value())
            return std::unexpected { children.error() };
        if (*children > std::to_underlying(HasChildren::Yes))
            return std::unexpected { Error {
                .code = ErrorCode::BadAbbreviation, .section = section.section(), .offset = offset } };
        auto abbreviation = Abbreviation { .code = code,
                                           .specifications = static_cast<uint32_t>(section.offset()),
                                           .tag = Tag { *tag },
                                           .hasChildren = HasChildren { *children } };
        return readSpecifications(section, abbreviation, limits).transform([&] { return abbreviation; });
    }

} // namespace

AbbreviationTable::Content AbbreviationTable::contentOf(ByteReader section, Limits const& limits)
{
    auto content = Content {};
    while (!section.atEnd())
    {
        auto const code = readNumber<uint32_t>(section);
        if (!code.has_value())
        {
            content.damage = code.error();
            break;
        }
        if (*code == 0)
            break;
        auto const abbreviation = readDeclaration(section, *code, limits);
        if (!abbreviation.has_value())
        {
            content.damage = abbreviation.error();
            break;
        }
        content.rows.push_back(*abbreviation);
    }
    // Compilers number them from 1 upwards.
    if (std::ranges::adjacent_find(content.rows, std::ranges::greater_equal {}, &Abbreviation::code)
        != content.rows.end())
    {
        std::ranges::stable_sort(content.rows, {}, &Abbreviation::code);
        auto const repeated = std::ranges::unique(content.rows, {}, &Abbreviation::code);
        content.rows.erase(repeated.begin(), repeated.end());
    }
    // Last: a number declared again and again must not stay in memory.
    content.rows.shrink_to_fit();
    return content;
}

Expected<Abbreviation const*> AbbreviationTable::find(uint64_t code, ByteReader section, Limits const& limits)
{
    if (_content == nullptr)
        _content = std::make_unique<Content const>(contentOf(section, limits));
    auto const& rows = _content->rows;
    // Without a gap in the numbers, each is at its place.
    if (code != 0 && code <= rows.size())
        if (auto const& row = rows[static_cast<std::size_t>(code - 1)]; row.code == code)
            return &row;
    auto const row = std::ranges::lower_bound(
        rows, code, {}, [](Abbreviation const& candidate) { return uint64_t { candidate.code }; });
    if (row != rows.end() && row->code == code)
        return &*row;
    if (_content->damage.has_value())
        return std::unexpected { *_content->damage };
    return nullptr;
}

uint64_t AbbreviationTable::keptBytes() const noexcept
{
    if (_content == nullptr)
        return 0;
    return sizeof(Content) + (_content->rows.capacity() * sizeof(Abbreviation));
}

} // namespace isoline::dwarf::detail
