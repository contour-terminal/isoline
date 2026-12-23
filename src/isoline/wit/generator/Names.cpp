// SPDX-License-Identifier: Apache-2.0
#include <isoline/wit/generator/Names.hpp>

#include <algorithm>
#include <cstddef>
#include <format>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>

namespace isoline::wit::generator
{

namespace
{

    [[nodiscard]] constexpr bool isUpper(char c) noexcept
    {
        return c >= 'A' && c <= 'Z';
    }
    [[nodiscard]] constexpr bool isLower(char c) noexcept
    {
        return c >= 'a' && c <= 'z';
    }
    [[nodiscard]] constexpr char toUpper(char c) noexcept
    {
        return isLower(c) ? static_cast<char>(c - 'a' + 'A') : c;
    }
    [[nodiscard]] constexpr char toLower(char c) noexcept
    {
        return isUpper(c) ? static_cast<char>(c - 'A' + 'a') : c;
    }

    /// Whether @p position's names start with a capital.
    [[nodiscard]] constexpr bool isCamelCase(NamePosition position) noexcept
    {
        return position == NamePosition::Type || position == NamePosition::Enumerator;
    }

} // namespace

std::string cppName(std::string_view witName, NamePosition position)
{
    // A `%` escapes a WIT keyword; the name is what follows.
    if (witName.starts_with('%'))
        witName.remove_prefix(1);
    auto name = std::string {};
    auto first = true;
    for (auto const word: witName | std::views::split('-'))
    {
        auto const text = std::string_view { word.begin(), word.end() };
        if (text.empty())
            continue;
        // A WIT word is all lower case or all upper case: either way, one capital at most.
        auto lowered = std::string {};
        for (auto const c: text)
            lowered.push_back(toLower(c));
        if (!first || isCamelCase(position))
            lowered.front() = toUpper(lowered.front());
        name += lowered;
        first = false;
    }
    auto const isReserved = std::ranges::any_of(ReservedWordRows, [&](ReservedWordRow const& row) {
        return row.word == name && (row.positions & positionSetOf(position)) != 0;
    });
    if (isReserved)
        name += NamePositionRows[static_cast<std::size_t>(position)].escapeSuffix;
    return name;
}

WitResult<std::string> NameScope::claim(std::string_view witName,
                                        NamePosition position,
                                        text::SourcePosition where)
{
    auto name = cppName(witName, position);
    if (auto const found = _claimed.find(name); found != _claimed.end())
    {
        if (found->second == witName)
            return name;
        return std::unexpected { WitError {
            .code = WitErrorCode::NameCollision,
            .file = {},
            .position = where,
            .subject = std::format("{} and {} as {}", found->second, witName, name) } };
    }
    _claimed.emplace(name, std::string { witName });
    return name;
}

WitResult<std::string> NameScope::claimDescriptor(std::string_view typeName,
                                                  std::string_view witName,
                                                  text::SourcePosition where)
{
    auto name = std::format("{}Fields", typeName);
    auto owner = std::format("{}'s descriptor", witName);
    if (auto const found = _claimed.find(name); found != _claimed.end())
        return std::unexpected { WitError {
            .code = WitErrorCode::NameCollision,
            .file = {},
            .position = where,
            .subject = std::format("{} and {} as {}", found->second, owner, name) } };
    _claimed.emplace(name, std::move(owner));
    return name;
}

} // namespace isoline::wit::generator
