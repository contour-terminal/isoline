// SPDX-License-Identifier: Apache-2.0
#include <isoline/wit/Version.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <expected>
#include <format>
#include <limits>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>

namespace isoline::wit
{

namespace
{

    /// What a dot-separated identifier of a version may be.
    enum class IdentifierRule : uint8_t
    {
        Numeric,    ///< A major, minor or patch number: digits, no leading zero.
        Prerelease, ///< `[0-9A-Za-z-]+`, and when all digits, no leading zero.
        Build,      ///< `[0-9A-Za-z-]+`.
    };

    [[nodiscard]] constexpr bool isDigit(char character) noexcept
    {
        return character >= '0' && character <= '9';
    }

    [[nodiscard]] constexpr bool isIdentifierCharacter(char character) noexcept
    {
        return isDigit(character) || (character >= 'a' && character <= 'z')
               || (character >= 'A' && character <= 'Z') || character == '-';
    }

    /// Whether one identifier follows its rule.
    [[nodiscard]] bool isValidIdentifier(std::string_view identifier, IdentifierRule rule) noexcept
    {
        if (identifier.empty())
            return false;
        auto const allDigits = std::ranges::all_of(identifier, isDigit);
        switch (rule)
        {
            case IdentifierRule::Numeric:
                return allDigits && (identifier.size() == 1 || identifier.front() != '0');
            case IdentifierRule::Prerelease:
                if (allDigits)
                    return identifier.size() == 1 || identifier.front() != '0';
                return std::ranges::all_of(identifier, isIdentifierCharacter);
            case IdentifierRule::Build: return std::ranges::all_of(identifier, isIdentifierCharacter);
        }
        return false;
    }

    /// Whether every dot-separated identifier of @p text follows @p rule.
    [[nodiscard]] bool isValidList(std::string_view text, IdentifierRule rule) noexcept
    {
        // An empty text is no list: split() would yield no identifier at all, and so nothing to refuse.
        if (text.empty())
            return false;
        return std::ranges::all_of(std::views::split(text, '.'), [rule](auto const& part) {
            return isValidIdentifier(std::string_view { part.begin(), part.end() }, rule);
        });
    }

    /// The value of a numeric identifier.
    /// @return The value, or nothing when it does not fit 64 bits.
    [[nodiscard]] std::optional<uint64_t> numberOf(std::string_view digits) noexcept
    {
        auto value = uint64_t { 0 };
        for (auto const digit: digits)
        {
            auto const units = static_cast<uint64_t>(digit - '0');
            if (value > (std::numeric_limits<uint64_t>::max() - units) / 10)
                return std::nullopt;
            value = (value * 10) + units;
        }
        return value;
    }

} // namespace

WitResult<Version> parseVersion(std::string_view text)
{
    auto const invalid = [text] {
        return std::unexpected { WitError { .code = WitErrorCode::InvalidVersion,
                                            .file = {},
                                            .position = {},
                                            .subject = std::string { text } } };
    };
    auto core = text;
    auto build = std::string_view {};
    if (auto const plus = core.find('+'); plus != std::string_view::npos)
    {
        build = core.substr(plus + 1);
        core = core.substr(0, plus);
        if (!isValidList(build, IdentifierRule::Build))
            return invalid();
    }
    auto prerelease = std::string_view {};
    if (auto const minus = core.find('-'); minus != std::string_view::npos)
    {
        prerelease = core.substr(minus + 1);
        core = core.substr(0, minus);
        if (!isValidList(prerelease, IdentifierRule::Prerelease))
            return invalid();
    }
    auto numbers = std::array<uint64_t, 3> {};
    auto count = std::size_t { 0 };
    for (auto const& part: std::views::split(core, '.'))
    {
        auto const identifier = std::string_view { part.begin(), part.end() };
        if (count == numbers.size() || !isValidIdentifier(identifier, IdentifierRule::Numeric))
            return invalid();
        auto const value = numberOf(identifier);
        if (!value)
            return invalid();
        numbers.at(count++) = *value;
    }
    if (count != numbers.size())
        return invalid();
    return Version { .major = numbers[0],
                     .minor = numbers[1],
                     .patch = numbers[2],
                     .prerelease = std::string { prerelease },
                     .build = std::string { build } };
}

std::string toString(Version const& version)
{
    auto text = std::format("{}.{}.{}", version.major, version.minor, version.patch);
    if (!version.prerelease.empty())
        text += std::format("-{}", version.prerelease);
    if (!version.build.empty())
        text += std::format("+{}", version.build);
    return text;
}

} // namespace isoline::wit
