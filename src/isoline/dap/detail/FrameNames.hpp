// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <functional>
#include <span>
#include <string_view>

#include <isoline/symbols/Expression.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/Target.hpp>

namespace isoline::dap::detail
{

/// A frame of the stop that is shown, and what its variables are read by. All of it lives until the guest
/// goes on.
struct FrameView
{
    /// What it is a view of.
    enum class Level : uint8_t
    {
        Program, ///< The program as its source has it.
        Machine, ///< The machine under it: locals, operands and globals by their numbers.
    };

    Level level;                        ///< Which.
    symbols::ISymbolSource* source;     ///< What shows it; never null.
    symbols::LogicalFrame const* frame; ///< The frame, as the source gave it.
    symbols::IGuest* guest;             ///< The guest as the frame sees it.
};

/// What a name means in a frame: a variable of the program, or else one of the machine, `local0`.
///
/// The machine answers where the program is sure to have none of the name, and where the frame has no debug
/// information, so that nothing there has a name in the program. Where the source is in doubt, the doubt is
/// the answer: a value of the machine could be taken for a variable that is there and was not found.
/// @param views The views of the frame, the program's first.
/// @param name The name.
/// @param walk What walks may take.
/// @return As symbols::ISymbolSource::lookup().
[[nodiscard]] symbols::Lookup lookupIn(std::span<FrameView const> views,
                                       std::string_view name,
                                       symbols::NameWalk& walk);

/// Evaluates an expression whose names are those of lookupIn(), in the language of the frame.
/// @param expression The expression.
/// @param views The views of the frame, the program's first; one at least.
/// @param isGivenUp Whether nobody waits for the result any more.
/// @return As symbols::Expression::evaluate().
[[nodiscard]] std::expected<symbols::ExpressionResult, symbols::ExpressionError> evaluateIn(
    symbols::Expression const& expression, std::span<FrameView const> views, std::function<bool()> isGivenUp);

} // namespace isoline::dap::detail
