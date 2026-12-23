// SPDX-License-Identifier: Apache-2.0
#include <isoline/dwarf/Attribute.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <span>
#include <string_view>

#include <isoline/dwarf/ByteReader.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/dwarf/Unit.hpp>
#include <isoline/dwarf/detail/Forms.hpp>

namespace isoline::dwarf
{

using detail::ValueKind;
using detail::ValueShape;

namespace
{

    /// Steps over a block with a length of @p length.
    [[nodiscard]] Expected<void> skipBlock(ByteReader& values, Expected<uint64_t> const& length)
    {
        return length.and_then([&values](uint64_t count) { return values.skip(count); });
    }

    /// Steps over a value of @p row, which is not indirect.
    [[nodiscard]] Expected<void> skipValue(ByteReader& values,
                                           detail::FormRow const& row,
                                           uint8_t addressSize)
    {
        switch (row.shape)
        {
            case ValueShape::Fixed: return values.skip(row.size);
            case ValueShape::Address: return values.skip(addressSize);
            case ValueShape::Leb: return values.readUleb().transform([](uint64_t) {});
            case ValueShape::SignedLeb: return values.readSleb().transform([](int64_t) {});
            case ValueShape::LebThenFixed:
                return values.readUleb().and_then([&](uint64_t) { return values.skip(row.size); });
            case ValueShape::Text: return values.readString().transform([](std::string_view) {});
            case ValueShape::SizedBlock: return skipBlock(values, values.readWord(row.size));
            case ValueShape::LebBlock: return skipBlock(values, values.readUleb());
            case ValueShape::Indirect: break;
        }
        return std::unexpected { Error {
            .code = ErrorCode::BadForm, .section = values.section(), .offset = values.offset() } };
    }

    /// Whether the form @p number, read from the entry, may stand there: its value must follow it.
    [[nodiscard]] bool isDirect(uint64_t number) noexcept
    {
        return number <= std::numeric_limits<uint16_t>::max()
               && Form { static_cast<uint16_t>(number) } != Form::ImplicitConst;
    }

} // namespace

Expected<Attribute> Attribute::read(
    Unit const& unit, ByteReader& values, At name, Form form, int64_t implicit)
{
    auto ahead = values;
    if (form == Form::Indirect)
    {
        auto const start = ahead.offset();
        auto const number = ahead.readUleb();
        if (!number.has_value())
            return std::unexpected { number.error() };
        if (!isDirect(*number))
            return std::unexpected { Error {
                .code = ErrorCode::BadForm, .section = values.section(), .offset = start } };
        form = Form { static_cast<uint16_t>(*number) };
    }
    auto const start = ahead.offset();
    auto const* const row = detail::rowOf(form);
    if (row == nullptr)
        return std::unexpected { Error {
            .code = ErrorCode::BadForm, .section = values.section(), .offset = start } };
    if (auto const skipped = skipValue(ahead, *row, unit.addressSize()); !skipped.has_value())
        return std::unexpected { skipped.error() };
    values = ahead;
    return Attribute { unit, values.section(), static_cast<uint32_t>(start), name, form, implicit };
}

std::unexpected<Error> Attribute::failure(ErrorCode code) const noexcept
{
    return std::unexpected { Error { .code = code, .section = _section, .offset = _offset } };
}

std::unexpected<Error> Attribute::otherKind() const noexcept
{
    return failure(detail::rowOf(_form)->kind == ValueKind::Unsupported ? ErrorCode::UnsupportedForm
                                                                        : ErrorCode::BadForm);
}

ByteReader Attribute::reader() const noexcept
{
    return _unit->readerWithin(_section, _offset, std::numeric_limits<uint64_t>::max());
}

Expected<uint64_t> Attribute::number() const
{
    auto const* const row = detail::rowOf(_form);
    if (row->shape == ValueShape::Leb)
        return reader().readUleb();
    return reader().readWord(row->size);
}

Expected<uint64_t> Attribute::asUnsigned() const
{
    switch (detail::rowOf(_form)->kind)
    {
        case ValueKind::Data:
        case ValueKind::UnsignedNumber: return number();
        case ValueKind::SignedNumber:
        case ValueKind::ImplicitNumber:
            return asSigned().and_then([this](int64_t value) -> Expected<uint64_t> {
                if (value < 0)
                    return failure(ErrorCode::BadForm);
                return static_cast<uint64_t>(value);
            });
        default: return otherKind();
    }
}

Expected<int64_t> Attribute::asSigned() const
{
    auto const* const row = detail::rowOf(_form);
    switch (row->kind)
    {
        case ValueKind::Data:
            return number().transform([row](uint64_t value) {
                auto const unused = 8U * static_cast<unsigned>(sizeof(value) - row->size);
                return static_cast<int64_t>(value << unused) >> unused;
            });
        case ValueKind::SignedNumber: return reader().readSleb();
        case ValueKind::ImplicitNumber: return _implicit;
        case ValueKind::UnsignedNumber:
            return number().and_then([this](uint64_t value) -> Expected<int64_t> {
                if (value > static_cast<uint64_t>(std::numeric_limits<int64_t>::max()))
                    return failure(ErrorCode::BadForm);
                return static_cast<int64_t>(value);
            });
        default: return otherKind();
    }
}

Expected<std::string_view> Attribute::asString(uint64_t longest) const
{
    switch (detail::rowOf(_form)->kind)
    {
        case ValueKind::Text: return _unit->text(_section, _offset, longest);
        case ValueKind::TextOffset:
            return number().and_then(
                [this, longest](uint64_t offset) { return _unit->text(SectionId::Str, offset, longest); });
        case ValueKind::LineText:
            return number().and_then([this, longest](uint64_t offset) {
                return _unit->text(SectionId::LineStr, offset, longest);
            });
        case ValueKind::TextIndex:
            return number().and_then(
                [this, longest](uint64_t index) { return _unit->stringAt(index, longest); });
        default: return otherKind();
    }
}

Expected<uint64_t> Attribute::asAddress() const
{
    switch (detail::rowOf(_form)->kind)
    {
        case ValueKind::Address: return reader().readWord(_unit->addressSize());
        case ValueKind::AddressIndex:
            return number().and_then([this](uint64_t index) { return _unit->addressAt(index); });
        default: return otherKind();
    }
}

Expected<Entry> Attribute::asReference() const
{
    switch (detail::rowOf(_form)->kind)
    {
        case ValueKind::UnitReference:
            return number().and_then([this](uint64_t distance) -> Expected<Entry> {
                // Compared before it is added: the distance may be any number of 64 bits.
                if (distance >= _unit->endOffset() - _unit->offset())
                    return failure(ErrorCode::BadOffset);
                return _unit->entryAt(_unit->offset() + distance);
            });
        case ValueKind::InfoReference:
            return number().and_then([this](uint64_t offset) { return _unit->entryInAnyUnit(offset); });
        default: return otherKind();
    }
}

Expected<std::span<std::byte const>> Attribute::asExpression() const
{
    if (detail::rowOf(_form)->kind != ValueKind::Expression)
        return otherKind();
    auto values = reader();
    return values.readUleb().and_then([&values](uint64_t count) { return values.readBytes(count); });
}

Expected<std::span<std::byte const>> Attribute::asBytes() const
{
    auto const* const row = detail::rowOf(_form);
    if (row->kind != ValueKind::Bytes)
        return otherKind();
    auto values = reader();
    if (row->shape == ValueShape::Fixed)
        return values.readBytes(row->size);
    auto const count = row->shape == ValueShape::LebBlock ? values.readUleb() : values.readWord(row->size);
    return count.and_then([&values](uint64_t bytes) { return values.readBytes(bytes); });
}

FlagState Attribute::asFlag() const noexcept
{
    switch (detail::rowOf(_form)->kind)
    {
        // Its byte is there: read() stepped over it.
        case ValueKind::Flag: return number().value_or(0) != 0 ? FlagState::Set : FlagState::Clear;
        case ValueKind::FlagPresent: return FlagState::Set;
        default: return FlagState::NoFlag;
    }
}

Expected<uint64_t> Attribute::asOffset() const
{
    switch (detail::rowOf(_form)->kind)
    {
        case ValueKind::Offset: return number();
        case ValueKind::RangeListIndex:
            return number().and_then([this](uint64_t index) { return _unit->rangeListAt(index); });
        case ValueKind::LocationListIndex:
            return number().and_then([this](uint64_t index) { return _unit->locationListAt(index); });
        default: return otherKind();
    }
}

} // namespace isoline::dwarf
