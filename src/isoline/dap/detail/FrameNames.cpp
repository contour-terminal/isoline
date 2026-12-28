// SPDX-License-Identifier: Apache-2.0
#include <isoline/dap/detail/FrameNames.hpp>

#include <expected>
#include <functional>
#include <span>
#include <string_view>
#include <utility>

namespace isoline::dap::detail
{

namespace
{
    /// Whether a source knows nothing of the function that a frame is in.
    [[nodiscard]] bool isWithoutSource(FrameView const& view)
    {
        return !view.frame->position.has_value() && view.source->scopes(*view.frame).empty();
    }
} // namespace

symbols::Lookup lookupIn(std::span<FrameView const> views, std::string_view name, symbols::NameWalk& walk)
{
    auto answer = symbols::Lookup {};
    for (auto const& view: views)
    {
        auto found = view.source->lookup(*view.frame, name, *view.guest, walk);
        if (found.value.has_value())
            return found;
        // Of a name that no view has the first one that is in doubt tells most.
        if (answer.certainty == symbols::Certainty::Certain)
            answer = found;
        if (found.certainty == symbols::Certainty::Uncertain && !isWithoutSource(view))
            break;
    }
    return answer;
}

std::expected<symbols::ExpressionResult, symbols::ExpressionError> evaluateIn(
    symbols::Expression const& expression, std::span<FrameView const> views, std::function<bool()> isGivenUp)
{
    auto const& first = views.front();
    return expression.evaluate(
        [views](std::string_view name, symbols::NameWalk& walk) { return lookupIn(views, name, walk); },
        first.source->languageOf(*first.frame),
        first.source->addressBits(),
        symbols::NameWalk { symbols::MostSearchedInExpression, std::move(isGivenUp) });
}

} // namespace isoline::dap::detail
