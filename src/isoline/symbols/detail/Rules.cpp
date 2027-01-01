// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/Rules.hpp>

#include <core/Utils.hpp>

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/detail/TypePattern.hpp>

namespace isoline::symbols::detail
{

std::optional<RuleNumber> parseNumber(std::string_view text) noexcept
{
    auto const isNegative = text.starts_with('-');
    auto digits = text.substr(isNegative ? 1 : 0);
    auto const isHex = digits.starts_with("0x") || digits.starts_with("0X");
    digits.remove_prefix(isHex ? 2 : 0);
    auto number = uint64_t { 0 };
    auto const* const begin = digits.data();
    auto const* const end = begin + digits.size();
    auto const [stop, error] = std::from_chars(begin, end, number, isHex ? 16 : 10);
    constexpr auto LeastNegative = uint64_t { 1 } << 63U;
    if (error != std::errc {} || stop != end || (isNegative && number > LeastNegative))
        return std::nullopt;
    return RuleNumber { .bits = isNegative ? uint64_t { 0 } - number : number,
                        .isNegative = isNegative && number != 0 };
}

RuleSet::RuleSet(std::vector<Rule> rules): _rules { std::move(rules) }
{
    for (auto const& [index, rule]: core::views::enumerate(_rules))
        for (auto const& [number, pattern]: core::views::enumerate(rule.types))
            _entries[pattern.key()].push_back(
                { .rule = static_cast<std::size_t>(index), .pattern = static_cast<std::size_t>(number) });
    for (auto& [key, entries]: _entries)
    {
        std::ranges::reverse(entries);
        std::ranges::stable_sort(entries, [this](Entry const& left, Entry const& right) {
            return patternOf(left).exactness() > patternOf(right).exactness();
        });
    }
}

std::optional<RuleSet::Match> RuleSet::find(std::string_view name, SourceLanguage language) const
{
    auto const entries = _entries.find(TypePattern::keyOf(name));
    if (entries == _entries.end())
        return std::nullopt;
    for (auto const& entry: entries->second)
    {
        auto const& rule = _rules[entry.rule];
        if (rule.language.value_or(language) != language)
            continue;
        if (auto arguments = patternOf(entry).match(name))
            return Match { .rule = &rule, .arguments = *std::move(arguments) };
    }
    return std::nullopt;
}

} // namespace isoline::symbols::detail
