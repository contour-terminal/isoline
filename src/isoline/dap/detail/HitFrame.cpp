// SPDX-License-Identifier: Apache-2.0
#include <isoline/dap/detail/HitFrame.hpp>

#include <algorithm>
#include <cstdint>
#include <span>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/symbols/StepDriver.hpp>
#include <isoline/symbols/Target.hpp>

namespace isoline::dap::detail
{

namespace
{
    /// A stack that ends with its newest frame.
    class NewestAlone final: public symbols::IStack
    {
      public:
        explicit NewestAlone(symbols::IStack& all) noexcept: _all { &all } {}

        [[nodiscard]] uint32_t count() const override { return std::min(_all->count(), uint32_t { 1 }); }
        [[nodiscard]] std::optional<debug::CodeLocation> locationOf(uint32_t frame) const override
        {
            return frame == 0 ? _all->locationOf(frame) : std::nullopt;
        }
        [[nodiscard]] symbols::IGuest& guest(uint32_t frame) override
        {                              // uncovered(stack-asks-no-guest)
            return _all->guest(frame); // uncovered(stack-asks-no-guest)
        } // uncovered(stack-asks-no-guest)

      private:
        symbols::IStack* _all;
    };
} // namespace

std::expected<symbols::ExpressionResult, std::string> HitFrame::evaluate(
    symbols::Expression const& expression, symbols::SourcePosition const& line)
{
    if (_source == nullptr)
        return std::unexpected { std::string { "the module has no debug information that can be read" } };
    if (!_stack.has_value())
    {
        _stack.emplace(*_guest, *_module);
        auto newest = NewestAlone { *_stack };
        _frames = _source->stack(newest);
    }
    auto const lines = std::span { &line, line.line != 0 ? std::size_t { 1 } : std::size_t { 0 } };
    auto const shown = symbols::shownFrames(_frames, debug::StopReason::Breakpoint, lines);
    if (shown.empty())
        return std::unexpected { std::string { "no function of the source is known there" } };
    auto const& frame = shown.front();
    return expression.evaluate(*_source, frame, _stack->guest(frame.physicalFrame))
        .transform_error([&](symbols::ExpressionError const& error) {
            return symbols::describe(error, expression.text());
        });
}

} // namespace isoline::dap::detail
