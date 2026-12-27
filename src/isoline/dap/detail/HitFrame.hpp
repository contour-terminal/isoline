// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <expected>
#include <optional>
#include <string>
#include <vector>

#include <isoline/api/Module.hpp>
#include <isoline/dap/detail/Variables.hpp>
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

/// The frame of a guest that stopped at a breakpoint. Only the newest function is looked up in the sources,
/// with the calls that are inlined where it stands. The guest still lists its whole stack once at each hit
/// (debug::PausedGuest::frames()), so that a hit costs the more the deeper it is.
class HitFrame final: public IHitFrame
{
  public:
    /// @param guest The guest; must outlive it, as the sources must.
    /// @param module The module of the newest function.
    /// @param source The module's source; null for none.
    /// @param machine The machine's view of the module, which names the locals, operands and globals.
    /// @param watch What knows whether the client leaves, which needs no answer then; must outlive it.
    HitFrame(debug::PausedGuest& guest,
             api::Module const& module,
             symbols::ISymbolSource* source,
             symbols::ISymbolSource& machine,
             IRequestWatch& watch) noexcept:
        _guest { &guest }, _module { &module }, _source { source }, _machine { &machine }, _watch { &watch }
    {
    }

    [[nodiscard]] std::expected<symbols::ExpressionResult, std::string> evaluate(
        symbols::Expression const& expression, symbols::SourcePosition const& line) override;

  private:
    debug::PausedGuest* _guest;
    api::Module const* _module;
    symbols::ISymbolSource* _source;
    std::optional<symbols::PausedGuestStack> _stack {}; ///< Made for the first expression.
    symbols::ISymbolSource* _machine;
    IRequestWatch* _watch;
    std::vector<symbols::LogicalFrame> _frames {}; ///< Those of the newest function; none without a source.
    std::vector<symbols::LogicalFrame> _machineFrames {}; ///< The one of the machine.
};

} // namespace isoline::dap::detail
