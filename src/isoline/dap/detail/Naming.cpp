// SPDX-License-Identifier: Apache-2.0
#include <isoline/dap/detail/Naming.hpp>

#include <cstdint>
#include <format>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/symbols/Expression.hpp>

namespace isoline::dap::detail
{

namespace
{
    /// The container's name while a step from it is tried: one that no language lets a program use.
    constexpr auto Container = std::string_view { "\u00a7" };

    /// Whether two values are kept in one place, and are of one type.
    [[nodiscard]] bool isSamePlace(symbols::Value const& left, symbols::Value const& right)
    {
        // An address is told without a look at the rule that shows the value, which costs far more.
        if (auto const address = left.address(); address.has_value())
            return address == right.address() && left.typeName() == right.typeName();
        auto const place = left.place();
        return place.has_value() && place == right.place();
    }

    /// What a pointer's target is called.
    constexpr auto Target = std::string_view { "*" };
} // namespace

Naming Naming::ofScope(std::vector<FrameView> views, Limits const& limits, std::function<bool()> isGivenUp)
{
    // Read before the views are moved: MSVC does not hold to the order of a braced list here.
    auto const step = views.empty() ? Step::None : Step::Alone;
    return { step, std::move(views), limits, std::move(isGivenUp) };
}

Naming Naming::ofValue(std::vector<FrameView> views,
                       Limits const& limits,
                       std::string_view text,
                       symbols::Value const& value,
                       Proof proof,
                       std::function<bool()> isGivenUp)
{
    return proven(Step::Dot, std::move(views), limits, text, value, proof, std::move(isGivenUp));
}

Naming Naming::ofTarget(std::vector<FrameView> views,
                        Limits const& limits,
                        std::string_view text,
                        symbols::Value const& pointer,
                        Proof proof,
                        std::function<bool()> isGivenUp)
{
    return proven(Step::Arrow, std::move(views), limits, text, pointer, proof, std::move(isGivenUp));
}

Naming Naming::proven(Step step,
                      std::vector<FrameView> views,
                      Limits const& limits,
                      std::string_view text,
                      symbols::Value const& value,
                      Proof proof,
                      std::function<bool()> isGivenUp)
{
    auto const lookup = [&](std::string_view name, symbols::NameWalk& walk) {
        return lookupIn(views, name, walk);
    };
    if (views.empty() || text.empty())
        return {};
    if (proof == Proof::Needed && !leadsTo(value, text, lookup, views, isGivenUp))
        return {};
    auto naming = Naming { step, std::move(views), limits, std::move(isGivenUp) };
    naming._text = text;
    naming._base = value;
    return naming;
}

std::optional<std::string> Naming::nameOf(uint64_t index,
                                          std::string_view own,
                                          symbols::Value const& child) const
{
    // A name that is cut is shown as another, and to find a child by its name can be a walk over those
    // before.
    if (_step == Step::None || own.empty() || own.size() > _limits.nameBytes)
        return std::nullopt;
    if (_step == Step::Alone)
    {
        auto const lookup = [this](std::string_view name, symbols::NameWalk& walk) {
            return lookupIn(_views, name, walk);
        };
        return leadsTo(child, own, lookup, _views, _isGivenUp) ? std::optional { std::string { own } }
                                                               : std::nullopt;
    }
    auto const isElement = own == std::format("[{}]", index);
    if (index >= (isElement ? _limits.namedElements : _limits.namedChildren))
        return std::nullopt;
    auto name = stepFrom(_text, own);
    if (name.size() > _limits.evaluateNameBytes)
        return std::nullopt;
    // A key may be an enumerator, whose name is the program's.
    auto const lookup = [this](std::string_view name, symbols::NameWalk& walk) {
        return name == Container ? symbols::Lookup { .value = _base } : lookupIn(_views, name, walk);
    };
    return leadsTo(child, stepFrom(Container, own), lookup, _views, _isGivenUp)
               ? std::optional { std::move(name) }
               : std::nullopt;
}

std::string Naming::stepFrom(std::string_view text, std::string_view own) const
{
    if (own == Target)
        return std::format("{}{}", _step == Step::Arrow ? "**" : "*", text);
    // What stands before an expression binds looser than what follows it.
    auto const container = text.starts_with(Target) ? std::format("({})", text) : std::string { text };
    if (own.starts_with('['))
        return _step == Step::Arrow ? std::format("(*{}){}", container, own)
                                    : container + std::string { own };
    return std::format("{}{}{}", container, _step == Step::Arrow ? "->" : ".", own);
}

bool Naming::leadsTo(symbols::Value const& value,
                     std::string_view text,
                     symbols::NameLookup const& lookup,
                     std::vector<FrameView> const& views,
                     std::function<bool()> const& isGivenUp)
{
    auto const expression = symbols::Expression::parse(text);
    if (!expression.has_value())
        return false;
    auto const& first = views.front();
    auto const result =
        expression->evaluate(lookup,
                             first.source->languageOf(*first.frame),
                             first.source->addressBits(),
                             symbols::NameWalk { symbols::MostSearchedInExpression, isGivenUp });
    return result.has_value() && result->value().has_value() && result->doubt().empty()
           && isSamePlace(*result->value(), value);
}

} // namespace isoline::dap::detail
