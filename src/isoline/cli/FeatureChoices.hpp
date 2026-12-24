// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include <isoline/Features.hpp>
#include <isoline/meta/EnumRows.hpp>

// The proposals a verb accepts, as `--features` names them: a header of their own, as both the verbs
// (Verbs.hpp) and the option rows (VerbArguments.hpp), whose `--features` choices they are, read them.
namespace isoline::cli
{

/// The proposals a verb accepts, as `--features` names them.
enum class FeatureChoice : uint8_t
{
    All,   ///< Every proposal Isoline implements: FeatureSet::all().
    Wasm3, ///< WebAssembly 3.0: FeatureSet::wasm3().
};

/// The last FeatureChoice enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastFeatureChoice = FeatureChoice::Wasm3;

/// One row of FeatureChoices: a `--features` value and the proposals it names.
struct FeatureChoiceRow
{
    std::string_view name;                    ///< The value on the command line.
    FeatureChoice choice;                     ///< What it chooses, at its enumerator's index.
    FeatureSet features = FeatureSet::none(); ///< The proposals, closed over their prerequisites.
};

/// Every `--features` value. Adding a set is adding a row.
inline constexpr auto FeatureChoices = std::to_array<FeatureChoiceRow>({
    { .name = "all", .choice = FeatureChoice::All, .features = FeatureSet::all().withPrerequisites() },
    { .name = "wasm3", .choice = FeatureChoice::Wasm3, .features = FeatureSet::wasm3().withPrerequisites() },
});

static_assert(meta::firstMisplacedRow<LastFeatureChoice>(FeatureChoices, &FeatureChoiceRow::choice)
                  == meta::NoMisplacedRow,
              "FeatureChoices must hold one row per FeatureChoice, at the index of its enumerator");
static_assert(
    meta::firstRepeatedKey(FeatureChoices, &FeatureChoiceRow::name) == meta::NoRepeatedKey,
    "FeatureChoices must name each --features value once, as the parser takes the first row it names");

/// The `--features` values, in FeatureChoices' order: the choices of its option row.
inline constexpr auto FeatureChoiceNames = [] {
    auto names = std::array<std::string_view, FeatureChoices.size()> {};
    std::ranges::transform(FeatureChoices, names.begin(), &FeatureChoiceRow::name);
    return names;
}();

/// The proposals a FeatureChoice names.
/// @param choice The choice.
/// @return Its row's feature set, closed over its prerequisites.
[[nodiscard]] constexpr FeatureSet featuresOf(FeatureChoice choice) noexcept
{
    return FeatureChoices[static_cast<std::size_t>(choice)].features;
}

/// The FeatureChoices row named @p name. parseVerbArguments() refused every name outside the option
/// row's choices, which are FeatureChoices' names, so only the rows before the last are searched: a
/// name none of them has is the last row's.
/// @param name A `--features` value, one of FeatureChoiceNames.
/// @return Its choice.
[[nodiscard]] constexpr FeatureChoice featureChoiceNamed(std::string_view name)
{
    auto const earlier = std::span { FeatureChoices }.first(FeatureChoices.size() - 1);
    auto const index =
        std::ranges::distance(earlier.begin(), std::ranges::find(earlier, name, &FeatureChoiceRow::name));
    return FeatureChoices[static_cast<std::size_t>(index)].choice;
}

} // namespace isoline::cli
