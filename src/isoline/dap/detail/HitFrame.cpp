// SPDX-License-Identifier: Apache-2.0
#include <isoline/dap/detail/HitFrame.hpp>

#include <algorithm>
#include <cstdint>
#include <format>
#include <span>
#include <vector>

#include <isoline/dap/detail/FrameNames.hpp>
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
    if (!_stack.has_value())
    {
        _stack.emplace(*_guest, *_module);
        auto newest = NewestAlone { *_stack };
        if (_source != nullptr)
            _frames = _source->stack(newest);
        _machineFrames = _machine->stack(newest);
    }
    auto const lines = std::span { &line, line.line != 0 ? std::size_t { 1 } : std::size_t { 0 } };
    auto views = std::vector<FrameView> {};
    if (auto const shown = symbols::shownFrames(_frames, debug::StopReason::Breakpoint, lines);
        !shown.empty())
        views.push_back({ .level = FrameView::Level::Program,
                          .source = _source,
                          .frame = &shown.front(),
                          .guest = &_stack->guest(shown.front().physicalFrame) });
    for (auto const& frame: _machineFrames)
        views.push_back({ .level = FrameView::Level::Machine,
                          .source = _machine,
                          .frame = &frame,
                          .guest = &_stack->guest(frame.physicalFrame) });
    if (views.empty())
        return std::unexpected { std::string { "no function is known there" } };
    return evaluateIn(expression, views, [this] { return _watch->isClientGone(); })
        .transform_error([&](symbols::ExpressionError const& error) {
            auto const why = symbols::describe(error, expression.text());
            // Else a person looks for what is wrong with the name.
            return _source == nullptr && error.code == symbols::ExpressionErrorCode::UnknownName
                       ? std::format("{}: the module has no debug information that can be read", why)
                       : why;
        });
}

} // namespace isoline::dap::detail
