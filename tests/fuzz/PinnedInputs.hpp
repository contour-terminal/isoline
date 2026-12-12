// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/Features.hpp>

namespace isoline::fuzz
{

/// The file under tests/fuzz/regressions/ that names the feature set of every committed input the generator
/// replays: what its GeneratorMode::Compiled modules draw from (GeneratorLimits::compiledFeatures), so that
/// no row's flip in the compiler's feature table changes the module it generates (docs/fuzzing.md, "Pinned
/// feature sets"). It sits beside the target directories, not in one, which libFuzzer would read as an input.
inline constexpr auto PinnedFeaturesFile = std::string_view { "pinned-features.txt" };

/// One committed input and the features its compiled-mode modules draw from.
struct PinnedInput
{
    std::string path;            ///< `<target>/<file>`, under tests/fuzz/regressions/.
    FeatureSet compiledFeatures; ///< What its GeneratorMode::Compiled modules draw from.
};

/// The pinned inputs a PinnedFeaturesFile's text holds. A line is empty, a comment (`#` first), a named set
/// (`set <name> <feature>…`, by FeatureTable's names), or an input (`input <target>/<file> <set>`), which
/// names a set defined above it. Each input is named once.
/// @param text The file's text.
/// @return The inputs, in file order; or the first line that is wrong, and why.
[[nodiscard]] std::expected<std::vector<PinnedInput>, std::string> parsePinnedInputs(std::string_view text);

/// The features @p path's compiled-mode modules draw from.
/// @param inputs The pinned inputs (parsePinnedInputs()).
/// @param path The input, `<target>/<file>`.
/// @return The features; or none when it is not pinned.
[[nodiscard]] std::optional<FeatureSet> pinnedFeaturesOf(std::vector<PinnedInput> const& inputs,
                                                         std::string_view path);

} // namespace isoline::fuzz
