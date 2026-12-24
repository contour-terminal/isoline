// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <expected>
#include <optional>
#include <string>
#include <vector>

#include <isoline/api/Module.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/symbols/Expression.hpp>
#include <isoline/symbols/PausedGuestStack.hpp>
#include <isoline/symbols/SymbolSource.hpp>

namespace isoline::dap::detail
{

/// Where the guest came to breakpoints, as their conditions and log messages see it.
class IHitFrame
{
  public:
    IHitFrame() = default;
    IHitFrame(IHitFrame const&) = delete;
    IHitFrame(IHitFrame&&) = delete;
    IHitFrame& operator=(IHitFrame const&) = delete;
    IHitFrame& operator=(IHitFrame&&) = delete;
    virtual ~IHitFrame() = default;

    /// Evaluates an expression in the newest frame that a stop there would show.
    /// @param expression The expression.
    /// @param line The line of the breakpoint; line 0 for one without.
    /// @return What it is, as long as this lives; or for a person why that is not known.
    [[nodiscard]] virtual std::expected<symbols::ExpressionResult, std::string> evaluate(
        symbols::Expression const& expression, symbols::SourcePosition const& line) = 0;
};

/// The frame of a guest that stopped at a breakpoint. The stack is not walked: only the newest function
/// counts, with the calls that are inlined where it stands, so that a hit costs the same however deep it is.
class HitFrame final: public IHitFrame
{
  public:
    /// @param guest The guest; must outlive it, as @p source must.
    /// @param module The module of the newest function.
    /// @param source The module's source; null for none.
    HitFrame(debug::PausedGuest& guest, api::Module const& module, symbols::ISymbolSource* source) noexcept:
        _guest { &guest }, _module { &module }, _source { source }
    {
    }

    [[nodiscard]] std::expected<symbols::ExpressionResult, std::string> evaluate(
        symbols::Expression const& expression, symbols::SourcePosition const& line) override;

  private:
    debug::PausedGuest* _guest;
    api::Module const* _module;
    symbols::ISymbolSource* _source;
    std::optional<symbols::PausedGuestStack> _stack {}; ///< Made for the first expression.
    std::vector<symbols::LogicalFrame> _frames {};      ///< Those of the newest function.
};

} // namespace isoline::dap::detail
