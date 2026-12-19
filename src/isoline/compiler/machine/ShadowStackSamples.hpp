// SPDX-License-Identifier: Apache-2.0
#pragma once

// The encoding oracle's samples of the shadow-stack rows that carry their sequences encoded (arm64's,
// compiler/machine/ShadowStack.hpp): one `hex<TAB>text<TAB>row` line per instruction word, its text the
// row's line with the label dropped and a branch's label resolved to its distance (`#12`), as llvm-mc prints
// it. isoline_arm64_samples prints them for scripts/check-encodings.py --architecture arm64-sequences,
// and tests/encoding/arm64-sequences.golden caches llvm-mc's agreement, which
// ShadowStack.gcsRowMatchesTheOracle checks offline.

#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace isoline::compiler::machine
{

/// The oracle lines of one encoded sequence.
/// @param row The sequence's row name (ArmGcsSave).
/// @param text Its instructions' text, labels included.
/// @param code Its encoding, one 4-byte word per line of @p text.
/// @return Its lines; or why it has none: a word count other than the text's, or a branch to no label.
[[nodiscard]] std::expected<std::vector<std::string>, std::string> fixedWidthSampleLines(
    std::string_view row, std::span<std::string_view const> text, std::span<std::byte const> code);

/// The oracle lines of every encoded sequence of ShadowStackTable, in table order, the save before the
/// unwind.
/// @return The lines; or why one sequence has none.
[[nodiscard]] std::expected<std::vector<std::string>, std::string> shadowStackSampleLines();

} // namespace isoline::compiler::machine
