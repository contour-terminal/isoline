// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/Scalar.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <format>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <isoline/json/Reader.hpp>
#include <isoline/json/Value.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/detail/Characters.hpp>
#include <isoline/symbols/detail/Type.hpp>
#include <isoline/symbols/detail/Wide.hpp>

namespace isoline::symbols::detail
{

namespace
{

    constexpr auto Blanks = std::string_view { " \t" };

    /// Without blanks around it.
    [[nodiscard]] std::string_view trimmed(std::string_view text)
    {
        auto const first = text.find_first_not_of(Blanks);
        return first == std::string_view::npos
                   ? std::string_view {}
                   : text.substr(first, text.find_last_not_of(Blanks) - first + 1);
    }

    [[nodiscard]] std::unexpected<SymbolError> refused(SymbolErrorCode code, std::string detail = {})
    {
        return std::unexpected { SymbolError { .code = code, .detail = std::move(detail) } };
    }

    /// The text of a number that is finite: the shortest that reads back as it.
    template <std::floating_point Float>
    [[nodiscard]] std::string finiteText(Float value)
    {
        // Enough for any double: a sign, 17 digits, a point and an exponent.
        auto digits = std::array<char, 32> {};
        auto const written = std::to_chars(digits.data(), digits.data() + digits.size(), value);
        return std::string { digits.data(), written.ptr };
    }

    template <std::floating_point Float>
    [[nodiscard]] std::string floatText(Float value)
    {
        if (std::isfinite(value))
            return finiteText(value);
        return std::format("{}{}", std::signbit(value) ? "-" : "", std::isnan(value) ? "nan" : "inf");
    }

    /// The text of a number of 16 bytes, for which no host type is at hand: as that of a double where one has
    /// the same value, else exactly, in the hexadecimal digits of C++.
    [[nodiscard]] std::string quadText(Wide const& value)
    {
        constexpr auto FractionBits = uint32_t { 48 }; // Those in the upper half: 112 in all.
        constexpr auto Special = uint32_t { 0x7fff };
        constexpr auto Bias = 16'383;
        auto const sign = value.testBit(127) ? "-" : "";
        auto const exponent = static_cast<uint32_t>(value.high >> FractionBits) & Special;
        auto const upper = value.high & ((uint64_t { 1 } << FractionBits) - 1);
        auto const hasFraction = upper != 0 || value.low != 0;
        if (exponent == Special)
            return std::format("{}{}", sign, hasFraction ? "nan" : "inf");
        if (exponent == 0 && !hasFraction)
            return std::format("{}0", sign);

        constexpr auto LostBits = uint32_t { 60 }; // 112 bits of the fraction, of which a double has 52.
        auto const power = static_cast<int>(exponent) - Bias;
        auto const isLossless = (value.low & ((uint64_t { 1 } << LostBits) - 1)) == 0;
        if (isLossless && power >= std::numeric_limits<double>::min_exponent - 1
            && power < std::numeric_limits<double>::max_exponent)
        {
            auto const fraction = (upper << 4U) | (value.low >> LostBits);
            auto const bits = (value.high & (uint64_t { 1 } << 63U))
                              | (static_cast<uint64_t>(power + 1'023) << 52U) | fraction;
            return finiteText(std::bit_cast<double>(bits));
        }
        auto digits = std::format("{:012x}{:016x}", upper, value.low);
        digits.erase(digits.find_last_not_of('0') + 1);
        return std::format("{}0x{}{}{}p{:+}",
                           sign,
                           exponent == 0 ? 0 : 1,
                           digits.empty() ? "" : ".",
                           digits,
                           exponent == 0 ? 1 - Bias : power);
    }

    [[nodiscard]] std::optional<std::string> realText(uint32_t count, Wide const& value)
    {
        switch (count)
        {
            case 32: return floatText(std::bit_cast<float>(static_cast<uint32_t>(value.low)));
            case 64: return floatText(std::bit_cast<double>(value.low));
            case 128: return quadText(value);
            default: return std::nullopt;
        }
    }

    /// Whether a text for an enumeration is a number, if it is anything.
    [[nodiscard]] bool isNumeric(std::string_view text)
    {
        return !text.empty() && std::string_view { "+-0123456789" }.contains(text.front());
    }

    /// Whether an enumerator has a name to show: not one of blanks, which would be no text to write, nor one
    /// that a person would take for a number.
    [[nodiscard]] bool hasName(Enumerator const& enumerator)
    {
        auto const name = trimmed(enumerator.name);
        return !name.empty() && !isNumeric(name);
    }

    /// The enumerators a value is made of, if the enumeration is one of flags: two of its values at least are
    /// single bits, and all others are made of these.
    /// @return Their names joined by `|`; nothing for another enumeration, and for a value with other bits.
    [[nodiscard]] std::optional<std::string> flagsText(std::span<Enumerator const> enumerators,
                                                       Wide const& value)
    {
        auto const isFlag = [](Enumerator const& each) {
            return hasName(each) && std::popcount(each.value.low) + std::popcount(each.value.high) == 1;
        };
        auto all = Wide {};
        for (auto const& flag: enumerators | std::views::filter(isFlag))
            all = { .low = all.low | flag.value.low, .high = all.high | flag.value.high };
        auto const isWithin = [&all](Wide const& bits) {
            return (bits.low & ~all.low) == 0 && (bits.high & ~all.high) == 0;
        };
        if (std::popcount(all.low) + std::popcount(all.high) < 2 || !isWithin(value)
            || !std::ranges::all_of(enumerators, isWithin, &Enumerator::value))
            return std::nullopt;
        auto text = std::string {};
        auto rest = value;
        for (auto const& flag: enumerators | std::views::filter(isFlag))
        {
            // Of two names for one bit the first is taken.
            if ((rest.low & flag.value.low) == 0 && (rest.high & flag.value.high) == 0)
                continue;
            // Nobody could tell where it ends.
            if (flag.name.contains('|'))
                return std::nullopt;
            rest = { .low = rest.low & ~flag.value.low, .high = rest.high & ~flag.value.high };
            text += std::format("{}{}", text.empty() ? "" : " | ", shownName(flag.name));
        }
        return text.empty() ? std::nullopt : std::optional { std::move(text) };
    }

    /// A whole number in decimal or, behind `0x`, in hexadecimal digits.
    [[nodiscard]] std::expected<Wide, SymbolError> parseNumber(std::string_view text,
                                                               uint32_t count,
                                                               Signedness signedness)
    {
        auto const isNegative = text.starts_with('-');
        if (isNegative || text.starts_with('+'))
            text.remove_prefix(1);
        auto const isHexadecimal = text.starts_with("0x") || text.starts_with("0X");
        auto const magnitude = isHexadecimal ? Wide::parse(text.substr(2), 16) : Wide::parse(text, 10);
        if (!magnitude.has_value())
            return refused(SymbolErrorCode::OutOfRange);
        auto const number = isNegative ? magnitude->negated() : *magnitude;
        auto const bits = number.lowest(count);
        auto const isBelowZero = isNegative && !magnitude->isZero();
        // In 128 bits a number of the other sign would look like one that fits.
        auto const hasSign = signedness == Signedness::Signed && number.testBit(Wide::Bits - 1);
        if (bits.extended(count, signedness) != number || hasSign != isBelowZero)
            return refused(SymbolErrorCode::OutOfRange);
        return bits;
    }

    [[nodiscard]] std::expected<Wide, SymbolError> parseCharacterOrNumber(std::string_view text,
                                                                          uint32_t count,
                                                                          Signedness signedness,
                                                                          uint32_t size)
    {
        auto const quote = text.find('\'');
        auto const number = trimmed(text.substr(0, quote));
        if (quote == std::string_view::npos)
            return parseNumber(number, count, signedness);
        auto const character = parseCharacter(text.substr(quote), size);
        if (!character.has_value())
            return refused(SymbolErrorCode::OutOfRange);
        auto const bits = Wide { .low = *character };
        // In a bit field it must be the same character still.
        if (bits.lowest(count) != bits)
            return refused(SymbolErrorCode::OutOfRange);
        // `65 'A'` is one value written twice.
        if (!number.empty() && parseNumber(number, count, signedness) != bits)
            return refused(SymbolErrorCode::OutOfRange);
        return bits;
    }

    /// The float nearest to a number. That nearest to the nearest double may be another.
    /// @param number The number, as JSON writes one, without a sign, and within a double's range.
    /// @return The float; an infinity beyond a float's range.
    [[nodiscard]] float nearestFloat(std::string_view number)
    {
        auto const mark = number.find_first_of("eE");
        auto const mantissa = number.substr(0, mark);
        auto exponent = int64_t { 0 };
        if (mark != std::string_view::npos)
        {
            auto digits = number.substr(mark + 1);
            digits.remove_prefix(digits.starts_with('+') ? 1 : 0);
            // One beyond 64 bits belongs to a 0, or to a number too small for a double.
            if (std::from_chars(digits.data(), digits.data() + digits.size(), exponent).ec != std::errc {})
                return 0;
        }
        // Far beyond what a float has, and what the length of a text can make up for.
        constexpr auto MostExponent = int64_t { 1 } << 40U;
        exponent = std::clamp(exponent, -MostExponent, MostExponent);
        // Without a point std::strtof() reads the same in every locale. std::from_chars() for floats is not
        // in every standard library that is supported.
        auto const point = mantissa.find('.');
        auto text = std::string { mantissa.substr(0, point) };
        if (point != std::string_view::npos)
        {
            auto const fraction = mantissa.substr(point + 1);
            text += fraction;
            exponent -= static_cast<int64_t>(fraction.size());
        }
        text += std::format("e{}", exponent);
        return std::strtof(text.c_str(), nullptr);
    }

    [[nodiscard]] std::expected<Wide, SymbolError> parseReal(std::string_view text, uint32_t count)
    {
        if (count != 32 && count != 64)
            return refused(SymbolErrorCode::NotWritable,
                           std::format("a real number of {} bits is only shown", count));
        auto const isNegative = text.starts_with('-');
        if (isNegative || text.starts_with('+'))
            text.remove_prefix(1);
        auto value = std::optional<double> {};
        if (text == "inf")
            value = std::numeric_limits<double>::infinity();
        else if (text == "nan")
            value = std::numeric_limits<double>::quiet_NaN();
        else if (!text.empty() && text.front() >= '0' && text.front() <= '9')
            // JSON writes numbers as C++ does, and its reader rounds them right on every platform.
            value = json::read(text).transform(&json::Value::asReal).value_or(std::nullopt);
        if (!value.has_value())
            return refused(SymbolErrorCode::OutOfRange);
        auto const number = std::copysign(*value, isNegative ? -1.0 : 1.0);
        if (count == 64)
            return Wide { .low = std::bit_cast<uint64_t>(number) };
        if (!std::isfinite(number))
            return Wide { .low = std::bit_cast<uint32_t>(static_cast<float>(number)) };
        auto const single = nearestFloat(text);
        if (!std::isfinite(single))
            return refused(SymbolErrorCode::OutOfRange);
        return Wide { .low = std::bit_cast<uint32_t>(std::copysign(single, isNegative ? -1.0F : 1.0F)) };
    }

    /// The enumerator whose name is shown as @p text is, so that what is shown can be written as it stands.
    /// @return Its value; nothing if there is none; or that nobody can tell which of several is meant.
    [[nodiscard]] std::expected<std::optional<Wide>, SymbolError> enumeratorShownAs(
        std::span<Enumerator const> enumerators, std::string_view text)
    {
        auto const shown = shownName(text);
        auto result = std::optional<Wide> {};
        for (auto const& each: enumerators)
        {
            // Shown a name gets no shorter, and there may be many long ones.
            if (shown.empty() || trimmed(each.name).size() > shown.size()
                || trimmed(shownName(each.name)) != shown)
                continue;
            if (result.has_value() && *result != each.value)
                return std::unexpected { SymbolError {
                    .code = SymbolErrorCode::OutOfRange,
                    .detail = std::format("several of its enumerators are shown as `{}`", shown) } };
            result = each.value;
        }
        return result;
    }

    /// The enumerator a person means by @p text, which may stand behind the name of its enumeration.
    [[nodiscard]] std::expected<Wide, SymbolError> enumeratorNamed(std::span<Enumerator const> enumerators,
                                                                   std::string_view enumeration,
                                                                   std::string_view text)
    {
        // A damaged name may have a `::` of its own.
        auto value = enumeratorShownAs(enumerators, text);
        auto const colons = text.rfind("::");
        if (value.has_value() && !value->has_value() && colons != std::string_view::npos)
        {
            auto const scope = text.substr(0, colons);
            auto const isTail =
                enumeration.ends_with(scope)
                && (enumeration.size() == scope.size()
                    || enumeration.substr(0, enumeration.size() - scope.size()).ends_with("::"));
            if (isTail)
                value = enumeratorShownAs(enumerators, text.substr(colons + 2));
        }
        if (!value.has_value())
            return std::unexpected { value.error() };
        return value->has_value() ? std::expected<Wide, SymbolError> { **value }
                                  : refused(SymbolErrorCode::OutOfRange);
    }

    /// What @p text means that names enumerators with a `|` between them.
    [[nodiscard]] std::expected<Wide, SymbolError> flagsNamed(std::span<Enumerator const> enumerators,
                                                              std::string_view enumeration,
                                                              std::string_view text)
    {
        if (text.empty())
            return refused(SymbolErrorCode::OutOfRange);
        auto result = Wide {};
        for (auto const part: std::views::split(text, '|'))
        {
            auto const value = enumeratorNamed(
                enumerators, enumeration, trimmed(std::string_view { part.begin(), part.end() }));
            if (!value.has_value())
                return value;
            result = { .low = result.low | value->low, .high = result.high | value->high };
        }
        return result;
    }

    /// What the text of an enumeration means that is no number: enumerators, or one with a `|` in its name.
    [[nodiscard]] std::expected<Wide, SymbolError> enumerationNamed(std::span<Enumerator const> enumerators,
                                                                    std::string_view enumeration,
                                                                    std::string_view text)
    {
        auto result = flagsNamed(enumerators, enumeration, text);
        if (result.has_value() || !text.contains('|'))
            return result;
        if (auto const whole = enumeratorShownAs(enumerators, text); whole.has_value() && whole->has_value())
            return **whole;
        auto const hasBar = [](Enumerator const& each) {
            return each.name.contains('|');
        };
        if (result.error().detail.empty() && std::ranges::any_of(enumerators, hasBar))
            result.error().detail =
                "an enumerator has a `|` in its name, so that nobody can tell where a name "
                "ends: write the number";
        return result;
    }

    /// The text of a value of an enumeration. A damaged name may read as something else: a value is shown by
    /// names only if these mean it, so that what is shown can be written as it stands.
    [[nodiscard]] std::string enumerationText(Types const& types, Type const& type, Wide const& value)
    {
        auto const list = types.enumeratorsOf(type);
        auto const& enumerators = *list;
        auto const bits = value.lowest(type.bits);
        auto const row = std::ranges::find(enumerators, bits, &Enumerator::value);
        auto number = value.decimal(type.signedness);
        if (row == enumerators.end() || !hasName(*row))
            return flagsText(enumerators, bits).value_or(number);
        // One with a `|` may read as others. Each part is looked for among all enumerators, so that one with
        // many, which no compiler writes, would take very long.
        constexpr auto MostBars = 4;
        auto const bars = std::ranges::count(row->name, '|');
        if (bars > MostBars
            || (bars != 0 && enumerationNamed(enumerators, {}, trimmed(shownName(row->name))) != bits))
            return number;
        return shownName(row->name);
    }

    [[nodiscard]] std::expected<Wide, SymbolError> parseEnumeration(Types const& types,
                                                                    Type const& type,
                                                                    uint32_t count,
                                                                    std::string_view text)
    {
        auto const list = types.enumeratorsOf(type);
        auto const& enumerators = *list;
        // Before a damaged name that reads as one.
        if (isNumeric(text))
            if (auto const number = parseNumber(text, count, type.signedness); number.has_value())
                return number;
        auto const enumeration = types.nameOf(Type { .written = type.actual, .actual = type.actual });
        auto const result = enumerationNamed(enumerators, enumeration, text);
        if (!result.has_value())
            return result;
        auto const bits = result->lowest(count);
        // A bit field may be too narrow for the enumerator.
        if (bits.extended(count, type.signedness).lowest(type.bits) != *result)
            return refused(SymbolErrorCode::OutOfRange);
        return bits;
    }

} // namespace

bool isScalar(TypeKind kind) noexcept
{
    switch (kind)
    {
        case TypeKind::Boolean:
        case TypeKind::Character:
        case TypeKind::Integer:
        case TypeKind::Float:
        case TypeKind::Enumeration:
        case TypeKind::Pointer: return true;
        default: return false;
    }
}

std::optional<AnyNumber> realNumber(uint32_t count, Wide const& value) noexcept
{
    switch (count)
    {
        case 32: return std::bit_cast<float>(static_cast<uint32_t>(value.low));
        case 64: return std::bit_cast<double>(value.low);
        default: return std::nullopt;
    }
}

NumberRole pointerRoleOf(std::string_view name) noexcept
{
    struct RoleRow
    {
        std::string_view prefix;
        NumberRole role;
    };
    constexpr auto Roles = std::to_array<RoleRow>({
        { .prefix = "&", .role = NumberRole::Reference },
        { .prefix = "alloc::boxed::Box<", .role = NumberRole::Box },
        { .prefix = "*const ", .role = NumberRole::RawPointer },
        { .prefix = "*mut ", .role = NumberRole::RawPointer },
    });
    auto const row =
        std::ranges::find_if(Roles, [&](RoleRow const& each) { return name.starts_with(each.prefix); });
    return row == Roles.end() ? NumberRole::Plain : row->role;
}

SourceLanguage languageOf(uint64_t code) noexcept
{
    struct LanguageRow
    {
        uint64_t code;
        SourceLanguage language;
    };
    // DWARF 5, table 7.17, and what was registered after it.
    constexpr auto Languages = std::to_array<LanguageRow>({
        { .code = 0x01, .language = SourceLanguage::C },    // C89
        { .code = 0x02, .language = SourceLanguage::C },    // C
        { .code = 0x04, .language = SourceLanguage::C },    // C++
        { .code = 0x0c, .language = SourceLanguage::C },    // C99
        { .code = 0x10, .language = SourceLanguage::C },    // Objective-C
        { .code = 0x11, .language = SourceLanguage::C },    // Objective-C++
        { .code = 0x19, .language = SourceLanguage::C },    // C++03
        { .code = 0x1a, .language = SourceLanguage::C },    // C++11
        { .code = 0x1c, .language = SourceLanguage::Rust }, // Rust
        { .code = 0x1d, .language = SourceLanguage::C },    // C11
        { .code = 0x21, .language = SourceLanguage::C },    // C++14
        { .code = 0x2a, .language = SourceLanguage::C },    // C++17
        { .code = 0x2b, .language = SourceLanguage::C },    // C++20
        { .code = 0x2c, .language = SourceLanguage::C },    // C17
        { .code = 0x3a, .language = SourceLanguage::C },    // C++23
        { .code = 0x3e, .language = SourceLanguage::C },    // C23
    });
    auto const row = std::ranges::find(Languages, code, &LanguageRow::code);
    return row == Languages.end() ? SourceLanguage::Unknown : row->language;
}

std::optional<std::string> scalarText(Types const& types, Type const& type, uint32_t count, Wide const& value)
{
    auto const number = value.extended(count, type.signedness);
    switch (type.kind)
    {
        case TypeKind::Boolean:
            if (value.high == 0 && value.low <= 1)
                return value.low == 0 ? "false" : "true";
            return number.decimal(Signedness::Unsigned);
        case TypeKind::Integer: return number.decimal(type.signedness);
        case TypeKind::Character: {
            auto const size = type.bits / 8;
            return std::format("{} {}",
                               number.decimal(type.signedness),
                               characterText(static_cast<uint32_t>(number.lowest(type.bits).low), size));
        }
        case TypeKind::Float: return realText(count, value);
        case TypeKind::Enumeration: return enumerationText(types, type, number);
        case TypeKind::Pointer:
            return value.isZero() ? std::string { "null" } : std::format("0x{:x}", value.low);
        default: return std::nullopt;
    }
}

std::expected<Wide, SymbolError> parseScalar(Types const& types,
                                             Type const& type,
                                             uint32_t count,
                                             std::string_view text)
{
    auto const written = trimmed(text);
    switch (type.kind)
    {
        case TypeKind::Boolean:
            if (written == "true" || written == "false")
                return Wide { .low = written == "true" ? 1U : 0U };
            return parseNumber(written, 1, Signedness::Unsigned);
        case TypeKind::Integer: return parseNumber(written, count, type.signedness);
        case TypeKind::Character:
            return parseCharacterOrNumber(written, count, type.signedness, type.bits / 8);
        case TypeKind::Float: return parseReal(written, count);
        case TypeKind::Enumeration: return parseEnumeration(types, type, count, written);
        case TypeKind::Pointer:
            if (written == "null" || written == "nullptr")
                return Wide {};
            return parseNumber(written, count, Signedness::Unsigned);
        default: return refused(SymbolErrorCode::NotWritable, "it has no text that could be read as it");
    }
}

std::optional<std::string> realNumberText(uint32_t count, Wide const& value)
{
    return realText(count, value);
}

std::expected<Wide, SymbolError> parseWholeNumber(std::string_view text,
                                                  uint32_t count,
                                                  Signedness signedness)
{
    return parseNumber(trimmed(text), count, signedness);
}

std::expected<Wide, SymbolError> parseRealNumber(std::string_view text, uint32_t count)
{
    return parseReal(trimmed(text), count);
}

} // namespace isoline::symbols::detail
