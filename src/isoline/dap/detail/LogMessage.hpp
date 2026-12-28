// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/dap/detail/HitFrame.hpp>
#include <isoline/symbols/Expression.hpp>
#include <isoline/symbols/SymbolSource.hpp>

namespace isoline::dap::detail
{

/// What a breakpoint writes in place of a stop: a client's `logMessage`, such as `x is {x}`.
class LogMessage
{
  public:
    /// Reads one. `{` begins an expression, up to its `}`, and `\{` is a brace.
    /// @param text It.
    /// @return It; or what is wrong with one of the expressions, for a person, with its place in @p text.
    [[nodiscard]] static std::expected<LogMessage, std::string> read(std::string_view text);

    /// What it says at a hit. In place of an expression stands its value without control characters, behind
    /// it in braces why that may be another variable's; or in braces why there is none.
    /// @param frame Where the guest is.
    /// @param line The line of the breakpoint, as for IHitFrame::evaluate().
    /// @param most The most bytes; past them it is cut, and ends in `...`.
    /// @return The text.
    [[nodiscard]] std::string written(IHitFrame& frame,
                                      symbols::SourcePosition const& line,
                                      std::size_t most) const;

  private:
    /// Some text, and the expression behind it.
    struct Part
    {
        std::string text {};
        std::optional<symbols::Expression> expression {};
    };

    std::vector<Part> _parts {};
};

} // namespace isoline::dap::detail
