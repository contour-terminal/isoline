// SPDX-License-Identifier: Apache-2.0
#include "PinnedInputs.hpp"

#include <algorithm>
#include <cstddef>
#include <format>
#include <ranges>
#include <span>
#include <utility>

namespace isoline::fuzz
{

namespace
{
    /// A named feature set, as a `set` line defines it.
    struct NamedSet
    {
        std::string name;
        FeatureSet features;
    };

    /// What one line of a PinnedFeaturesFile holds: its words, split at spaces.
    [[nodiscard]] std::vector<std::string_view> wordsOf(std::string_view line)
    {
        auto words = std::vector<std::string_view> {};
        for (auto const word: std::views::split(line, ' '))
            if (!word.empty())
                words.emplace_back(word.begin(), word.end());
        return words;
    }

    /// The feature FeatureTable names @p name.
    [[nodiscard]] std::optional<Feature> featureNamed(std::string_view name)
    {
        auto const row = std::ranges::find(FeatureTable, name, &FeatureRow::name);
        if (row == FeatureTable.end())
            return std::nullopt;
        return row->feature;
    }

    /// The set a `set` line's features name.
    [[nodiscard]] std::expected<FeatureSet, std::string> featuresNamed(
        std::span<std::string_view const> names)
    {
        auto features = FeatureSet::none();
        for (auto const name: names)
        {
            auto const feature = featureNamed(name);
            if (!feature)
                return std::unexpected { std::format("'{}' names no feature", name) };
            features = features.with(*feature);
        }
        return features;
    }

    /// The keywords a line starts with.
    constexpr auto SetKeyword = std::string_view { "set" };
    constexpr auto InputKeyword = std::string_view { "input" };
} // namespace

std::expected<std::vector<PinnedInput>, std::string> parsePinnedInputs(std::string_view text)
{
    auto sets = std::vector<NamedSet> {};
    auto inputs = std::vector<PinnedInput> {};
    auto number = std::size_t { 0 };
    for (auto const range: std::views::split(text, '\n'))
    {
        ++number;
        auto const line = std::string_view { range.begin(), range.end() };
        auto const words = wordsOf(line);
        if (words.empty() || words.front().starts_with('#'))
            continue;
        auto const refuse = [&](std::string_view why) {
            return std::unexpected { std::format("line {}: {}", number, why) };
        };
        if (words.front() == SetKeyword && words.size() >= 3)
        {
            if (std::ranges::contains(sets, words[1], &NamedSet::name))
                return refuse(std::format("set '{}' is defined twice", words[1]));
            auto const features = featuresNamed(std::span { words }.subspan(2));
            if (!features)
                return refuse(features.error());
            sets.push_back(NamedSet { .name = std::string { words[1] }, .features = *features });
        }
        else if (words.front() == InputKeyword && words.size() == 3)
        {
            if (std::ranges::contains(inputs, words[1], &PinnedInput::path))
                return refuse(std::format("input '{}' is pinned twice", words[1]));
            auto const set = std::ranges::find(sets, words[2], &NamedSet::name);
            if (set == sets.end())
                return refuse(std::format("'{}' names no set defined above", words[2]));
            inputs.push_back(
                PinnedInput { .path = std::string { words[1] }, .compiledFeatures = set->features });
        }
        else
            return refuse("expected 'set <name> <feature>...' or 'input <target>/<file> <set>'");
    }
    return inputs;
}

std::optional<FeatureSet> pinnedFeaturesOf(std::vector<PinnedInput> const& inputs, std::string_view path)
{
    auto const input = std::ranges::find(inputs, path, &PinnedInput::path);
    if (input == inputs.end())
        return std::nullopt;
    return input->compiledFeatures;
}

} // namespace isoline::fuzz
