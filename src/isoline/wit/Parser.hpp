// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string_view>

#include <isoline/wit/Ast.hpp>
#include <isoline/wit/WitError.hpp>
#include <isoline/wit/WitLimits.hpp>

namespace isoline::wit
{

/// Parses one WIT file into its flat syntax tree (WIT.md's `wit-file`).
///
/// The parser checks syntax only: names are not resolved, gates are recorded but not applied, and a
/// fixed-length list or a `map` is kept for the resolver to accept or refuse. Type expressions are
/// parsed with an explicit stack, so nesting costs WitLimits::maxTypeNesting entries of memory, never
/// native stack, and every node counts against WitLimits::maxItems.
/// @param file The file name errors and the document report.
/// @param source The file's text.
/// @param limits The caps on what the file may cost.
/// @return The document, or the first error, positioned in @p file.
[[nodiscard]] WitResult<ast::Document> parseDocument(std::string_view file,
                                                     std::string_view source,
                                                     WitLimits const& limits);

} // namespace isoline::wit
