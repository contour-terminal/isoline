// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <expected>
#include <string>
#include <string_view>

// The tool's reference for the documentation (docs/cli.md): Markdown generated from the rows the tool itself
// runs by, so that what the page says of a verb or an option cannot drift from what the command line accepts.
// The isoline_cli_reference program prints a block; scripts/generated-blocks.txt names the page each goes to.
namespace isoline::cli
{

/// The names of the blocks renderReferenceBlock() writes: the verbs (Verbs), and the options (VerbOptions)
/// with the values each accepts, and the keys of a launch of `debug` (describeLaunchKeys()). The exit
/// statuses are docs/cli.md's `exit-codes` table, which tests/cache-doc writes from Refusals.
inline constexpr auto ReferenceBlocks =
    std::to_array<std::string_view>({ "cli-verbs", "cli-options", "launch-keys" });

/// The CLI reference block @p block as Markdown, generated from the tool's rows.
/// @param block One of ReferenceBlocks.
/// @return The block's Markdown, ending in a newline, or the reason no block has that name.
[[nodiscard]] std::expected<std::string, std::string> renderReferenceBlock(std::string_view block);

} // namespace isoline::cli
