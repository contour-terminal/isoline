// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/VariantPart.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include <isoline/dwarf/Attribute.hpp>
#include <isoline/dwarf/ByteReader.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/symbols/detail/Wide.hpp>

namespace isoline::symbols::detail
{

namespace
{

    /// What an item of a DW_AT_discr_list begins with.
    enum class ListItem : uint8_t
    {
        Label = 0, ///< One value follows (DW_DSC_label).
        Range = 1, ///< The first and the last value follow (DW_DSC_range).
    };

    /// A number as the bits of a discriminant; nothing if these are not the same number, with a sign or
    /// without one.
    [[nodiscard]] std::optional<Wide> inBits(Wide const& number, uint32_t bits)
    {
        auto const result = number.lowest(bits);
        auto const isSame = result == number || result.extended(bits, Signedness::Signed) == number;
        return isSame ? std::optional { result } : std::nullopt;
    }

    [[nodiscard]] Wide wideOf(uint64_t number)
    {
        return { .low = number };
    }

    [[nodiscard]] Wide wideOf(int64_t number)
    {
        return Wide { .low = static_cast<uint64_t>(number) }.extended(64, Signedness::Signed);
    }

    /// A number whose order without a sign is that of the values: a sign bit is turned around.
    [[nodiscard]] Wide ordered(Wide value, DiscriminantForm const& form)
    {
        if (form.signedness == Signedness::Signed)
        {
            auto const sign = form.bits - 1;
            (sign < 64 ? value.low : value.high) ^= uint64_t { 1 } << (sign % 64);
        }
        return value;
    }

    [[nodiscard]] bool isLess(Wide const& left, Wide const& right) noexcept
    {
        return std::pair { left.high, left.low } < std::pair { right.high, right.low };
    }

    /// Reads one number of a list.
    [[nodiscard]] std::optional<Wide> readValue(dwarf::ByteReader& reader, DiscriminantForm const& form)
    {
        auto const number = form.signedness == Signedness::Signed
                                ? reader.readSleb().transform([](int64_t value) { return wideOf(value); })
                                : reader.readUleb().transform([](uint64_t value) { return wideOf(value); });
        return number.has_value() ? inBits(*number, form.bits) : std::nullopt;
    }

} // namespace

std::optional<Wide> discriminantValue(dwarf::Attribute const& constant, DiscriminantForm const& form)
{
    if (auto const bytes = constant.asBytes())
    {
        auto whole = std::array<std::byte, Wide::Bits / 8> {};
        if (8 * bytes->size() != form.bits)
            return std::nullopt;
        std::ranges::copy(*bytes, whole.begin());
        return Wide::of(whole);
    }
    // A form of a fixed size does not say whether its highest bit is a sign: the discriminant does.
    auto const withSign = constant.asSigned();
    auto const withoutSign = constant.asUnsigned();
    if (withSign.has_value() && (form.signedness == Signedness::Signed || !withoutSign.has_value()))
        return inBits(wideOf(*withSign), form.bits);
    return withoutSign.has_value() ? inBits(wideOf(*withoutSign), form.bits) : std::nullopt;
}

std::expected<std::vector<DiscriminantRange>, WhyNoVariant> discriminantRanges(dwarf::Attribute const& list,
                                                                               DiscriminantForm const& form,
                                                                               std::size_t most)
{
    auto const bytes = list.asBytes();
    if (!bytes.has_value())
        return std::unexpected { WhyNoVariant::NotRead };
    auto counters = dwarf::ReadCounters {};
    auto reader = dwarf::ByteReader { *bytes, dwarf::SectionId::Info, counters };
    auto result = std::vector<DiscriminantRange> {};
    while (!reader.atEnd())
    {
        if (result.size() == most)
            return std::unexpected { WhyNoVariant::TooMany };
        auto const item = reader.readU8();
        auto const isRange = item == std::to_underlying(ListItem::Range);
        if (!isRange && item != std::to_underlying(ListItem::Label))
            return std::unexpected { WhyNoVariant::NotRead };
        auto const first = readValue(reader, form);
        auto const last = isRange ? readValue(reader, form) : first;
        if (!first.has_value() || !last.has_value())
            return std::unexpected { WhyNoVariant::NotRead };
        result.push_back({ .first = *first, .last = *last });
    }
    return result;
}

std::expected<VariantPart, WhyNoVariant> VariantPart::of(std::optional<Discriminant> const& discriminant,
                                                         std::vector<Variant> const& variants)
{
    auto result = VariantPart {};
    result._discriminant = discriminant;
    auto const form = discriminant.value_or(Discriminant {}).form;
    auto const canBe = [](Variant const& variant) {
        return variant.hasValues != HasValues::No;
    };
    if (auto const count = std::ranges::count_if(variants, canBe); !discriminant.has_value() && count != 1)
        return std::unexpected { count == 0 ? WhyNoVariant::NoValue : WhyNoVariant::NoDiscriminant };
    for (auto const& variant: variants | std::views::filter(canBe))
    {
        if (variant.values.empty() && result._default.has_value())
            return std::unexpected { WhyNoVariant::NotRead };
        if (variant.values.empty())
            result._default = Row { .member = variant.member };
        for (auto const& range: variant.values)
            result._rows.push_back({ .first = ordered(range.first, form),
                                     .last = ordered(range.last, form),
                                     .member = variant.member,
                                     .hasValues = variant.hasValues });
    }
    std::ranges::sort(result._rows, isLess, &Row::first);
    auto const isReversed = [](Row const& row) {
        return isLess(row.last, row.first);
    };
    auto const overlaps = [](Row const& row, Row const& next) {
        return !isLess(row.last, next.first);
    };
    if (std::ranges::any_of(result._rows, isReversed)
        || std::ranges::adjacent_find(result._rows, overlaps) != result._rows.end())
        return std::unexpected { WhyNoVariant::NotRead };
    return result;
}

bool VariantPart::hasDoubts() const noexcept
{
    return _default.has_value() && std::ranges::contains(_rows, HasValues::Unknown, &Row::hasValues);
}

std::expected<uint32_t, WhyNoVariant> VariantPart::memberFor(Wide const& value) const
{
    auto found = _default;
    if (_discriminant.has_value())
    {
        auto const wanted = ordered(value, _discriminant->form);
        // The first one that does not end before the value.
        auto const row = std::ranges::lower_bound(_rows, wanted, isLess, &Row::last);
        if (row != _rows.end() && !isLess(wanted, row->first))
        {
            if (_default.has_value() && row->hasValues == HasValues::Unknown)
                return std::unexpected { WhyNoVariant::MaybeAnother };
            found = *row;
        }
    }
    if (!found.has_value())
        return std::unexpected { WhyNoVariant::NoneFits };
    if (!found->member.has_value())
        return std::unexpected { WhyNoVariant::NotOneMember };
    return *found->member;
}

} // namespace isoline::symbols::detail
