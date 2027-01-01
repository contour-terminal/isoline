// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string_view>
#include <vector>

#include <isoline/dwarf/Attribute.hpp>
#include <isoline/symbols/detail/Wide.hpp>

namespace isoline::symbols::detail
{

/// Why it is not known which variant a value has.
enum class WhyNoVariant : uint8_t
{
    NotRead,        ///< The debug information of the variants is damaged, or contradicts itself.
    TooMany,        ///< There are more than may be looked at.
    NoDiscriminant, ///< There are several, and nothing in the value tells which one it is.
    NoneFits,       ///< The discriminant is that of no variant, and there is no default one.
    MaybeAnother,   ///< The discriminant is that of a variant, but the default one may have it, too.
    NoValue,        ///< The type has no variant that a value can have, so it has no values.
    NotOneMember,   ///< It is known, but not described by one structure.
};

/// @param why Why a variant is not known.
/// @return The words for it.
[[nodiscard]] constexpr std::string_view reasonOf(WhyNoVariant why) noexcept
{
    switch (why)
    {
        case WhyNoVariant::NotRead: return "what describes its variants cannot be read";
        case WhyNoVariant::TooMany: return "it has more variants than are read";
        case WhyNoVariant::NoDiscriminant: return "nothing says which variant it is";
        case WhyNoVariant::NoneFits: return "its discriminant is that of no variant";
        case WhyNoVariant::MaybeAnother: return "its discriminant may be that of two variants";
        case WhyNoVariant::NoValue: return "its type has no values";
        case WhyNoVariant::NotOneMember: break;
    }
    return "its variant is not described by one structure";
}

/// Whether a type has any value. `!`, an enum without variants, and what holds one of these have none.
enum class HasValues : uint8_t
{
    Unknown, ///< It cannot be told.
    No,      ///< Surely none.
    Yes,     ///< At least one.
};

/// What a discriminant is.
struct DiscriminantForm
{
    uint32_t bits = 0;                            ///< How many bits it has, 1 to Wide::Bits.
    Signedness signedness = Signedness::Unsigned; ///< Whether the highest of them is a sign.
};

/// Values of a discriminant, all in the bits that it has.
struct DiscriminantRange
{
    Wide first {}; ///< The first one.
    Wide last {};  ///< The last one, which is `first` for a single value.
};

/// Reads the value that picks a variant (DW_AT_discr_value).
/// @param constant The attribute.
/// @param form What the discriminant is.
/// @return The value as the bits of a discriminant; nothing if it cannot be read, or is none that one has.
[[nodiscard]] std::optional<Wide> discriminantValue(dwarf::Attribute const& constant,
                                                    DiscriminantForm const& form);

/// Reads the values that pick a variant (DW_AT_discr_list).
/// @param list The attribute.
/// @param form What the discriminant is.
/// @param most How many ranges there may be.
/// @return Them; none for an empty list, which is that of a default variant.
[[nodiscard]] std::expected<std::vector<DiscriminantRange>, WhyNoVariant> discriminantRanges(
    dwarf::Attribute const& list, DiscriminantForm const& form, std::size_t most);

/// The variants of a type, of which each value has one: a DW_TAG_variant_part, such as that of a Rust enum
/// whose variants have fields. This is the one place that decides which of them a value has.
class VariantPart
{
  public:
    /// One variant.
    struct Variant
    {
        std::vector<DiscriminantRange> values {}; ///< What picks it; empty for the default one.
        std::optional<uint32_t> member {};        ///< Where its member's entry is; nothing unless it has one.
        HasValues hasValues = HasValues::Unknown; ///< Whether a value can have it.
    };

    /// Where the discriminant is.
    struct Discriminant
    {
        uint32_t member = 0;      ///< The place of its entry.
        DiscriminantForm form {}; ///< What it is.
    };

    /// @param discriminant What tells the variants apart; nothing for a type that has only one.
    /// @param variants The variants, in any order. Without a discriminant, that one has no values. Those that
    ///                 no value can have do not count: rustc gives them numbers, too, and such a number may
    ///                 be a value of the default one.
    /// @return The part; NotRead where two variants have the same value, or two are the default one,
    ///         NoDiscriminant where nothing tells them apart, and NoValue where there are none.
    [[nodiscard]] static std::expected<VariantPart, WhyNoVariant> of(
        std::optional<Discriminant> const& discriminant, std::vector<Variant> const& variants);

    /// Where the discriminant is.
    /// @return Its member; nothing if the only variant needs none.
    [[nodiscard]] std::optional<Discriminant> const& discriminant() const noexcept { return _discriminant; }

    /// The member of the variant that a value has.
    /// @param value The bits of its discriminant, with 0 above; any for a part without one.
    /// @return The place of the member's entry, or why there is none.
    [[nodiscard]] std::expected<uint32_t, WhyNoVariant> memberFor(Wide const& value) const;

    /// Whether memberFor() would say more if it were known which variants a value can have.
    /// @return true if there is a default one beside one of which that is not known.
    [[nodiscard]] bool hasDoubts() const noexcept;

    /// How much memory it takes, in bytes.
    [[nodiscard]] uint64_t keptBytes() const noexcept
    {
        return sizeof(VariantPart) + (_rows.capacity() * sizeof(Row));
    }

  private:
    /// Values that pick a variant, as numbers whose order without a sign is that of the values.
    struct Row
    {
        Wide first {};
        Wide last {};
        std::optional<uint32_t> member {};
        HasValues hasValues = HasValues::Unknown;
    };

    VariantPart() = default;

    std::optional<Discriminant> _discriminant {};
    std::vector<Row> _rows {};      ///< Without overlaps, the lowest values first.
    std::optional<Row> _default {}; ///< The variant that counts where no row does: its values mean nothing.
};

} // namespace isoline::symbols::detail
