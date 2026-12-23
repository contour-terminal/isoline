// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/VariableSource.hpp>

#include <algorithm>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/symbols/FormatterRules.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/Target.hpp>
#include <isoline/symbols/detail/DwarfValue.hpp>
#include <isoline/symbols/detail/Entries.hpp>
#include <isoline/symbols/detail/NameSearch.hpp>
#include <isoline/symbols/detail/Names.hpp>
#include <isoline/symbols/detail/QualifiedName.hpp>
#include <isoline/symbols/detail/Type.hpp>
#include <isoline/symbols/detail/UnitIndex.hpp>
#include <isoline/symbols/detail/Variables.hpp>

namespace isoline::symbols::detail
{

FrameToken tokenOf(FramePlace const& place) noexcept
{
    return { .first = (uint64_t { place.function } << 32U) | place.scope, .second = place.pc };
}

std::optional<FramePlace> placeOf(FrameToken const& token) noexcept
{
    // No entry of a function lies at 0, where a unit's header is.
    if (token.first == 0)
        return std::nullopt;
    return FramePlace { .scope = static_cast<uint32_t>(token.first),
                        .function = static_cast<uint32_t>(token.first >> 32U),
                        .pc = static_cast<uint32_t>(token.second) };
}

VariableSource::VariableSource(dwarf::DebugInfo const& info,
                               NameLimits const& limits,
                               uint64_t locationBudget,
                               std::function<std::optional<std::string>(uint64_t)> functionName,
                               Formatters formatters):
    _info { &info },
    _formatters { std::move(formatters) },
    _names { limits },
    _locationBudget { locationBudget },
    _lists { info.counters(), locationBudget },
    _functionName { std::move(functionName) }
{
}

std::optional<FrameView> VariableSource::viewOf(LogicalFrame const& frame) const
{
    auto const place = placeOf(frame.token);
    if (!place.has_value())
        return std::nullopt;
    auto const scope = _info->entryAt(place->scope);
    auto const function = _info->entryAt(place->function);
    if (!scope.has_value() || !function.has_value())
        return std::nullopt;
    return FrameView { .scope = *scope,
                       .function = *function,
                       .pc = place->pc,
                       .line = frame.position.has_value() ? frame.position->line : 0 };
}

std::vector<Scope> VariableSource::scopes(LogicalFrame const& frame)
{
    auto result = std::vector<Scope> {};
    auto const add = [&result](std::string name, ScopeKind kind) {
        result.push_back({ .name = std::move(name), .kind = kind });
    };
    auto const view = viewOf(frame);
    if (!view.has_value())
        return result;
    auto const found = variablesOf(*view);
    if (!found.arguments.empty())
        add("Arguments", ScopeKind::Arguments);
    if (!found.locals.empty())
        add("Locals", ScopeKind::Locals);
    if (auto const index = _names.indexOf(view->function.unit());
        index != nullptr && !index->statics().empty())
        add("Statics", ScopeKind::Statics);
    return result;
}

std::optional<FrameView> VariableSource::viewOf(LogicalFrame const& frame, FrameStanding standing) const
{
    auto view = viewOf(frame);
    if (view.has_value())
    {
        view->files = std::move(standing.files);
        view->frameBase = standing.frameBase;
    }
    return view;
}

std::shared_ptr<ValueContext const> VariableSource::contextOf(IGuest& guest)
{
    return std::make_shared<ValueContext const>(ValueContext {
        .types = Types { _names },
        .guest = guest,
        .functionName = _functionName,
    });
}

Children VariableSource::variables(LogicalFrame const& frame,
                                   FrameStanding standing,
                                   Scope const& scope,
                                   IGuest& guest,
                                   uint64_t first,
                                   uint32_t count)
{
    auto view = viewOf(frame, std::move(standing));
    if (!view.has_value())
        return {};
    auto const context = contextOf(guest);
    auto formats = std::make_shared<FormatContext>(_formatters);
    if (scope.kind == ScopeKind::Statics)
    {
        auto const& unit = view->function.unit();
        auto const index = _names.indexOf(unit);
        return index != nullptr ? VariableReader { context, _lists, {}, std::move(formats) }.page(
                                      unit, index->statics(), first, count)
                                : Children {};
    }
    if (scope.kind != ScopeKind::Arguments && scope.kind != ScopeKind::Locals)
        return {};
    auto const found = variablesOf(*view);
    auto reader = VariableReader { context, _lists, std::move(view), std::move(formats) };
    return reader.page(scope.kind == ScopeKind::Arguments ? found.arguments : found.locals, first, count);
}

Lookup VariableSource::lookup(LogicalFrame const& frame,
                              FrameStanding standing,
                              std::string_view name,
                              IGuest& guest)
{
    auto const uncertain = [](std::optional<Value> value, std::string detail) {
        return Lookup { .value = std::move(value),
                        .certainty = Certainty::Uncertain,
                        .detail = std::move(detail) };
    };
    auto const view = viewOf(frame, std::move(standing));
    if (!view.has_value())
        return uncertain(std::nullopt, "nothing is known of the variables here");
    auto const context = contextOf(guest);
    auto const formats = std::make_shared<FormatContext>(_formatters);
    auto reader = VariableReader { context, _lists, view, formats };
    auto const wanted = QualifiedName { name };

    // Those of the function have a name alone.
    auto const own = variablesOf(*view);
    auto const isNamed = [name](dwarf::Entry const& entry) {
        return !name.empty() && nameOf(declarationOf(entry)) == name;
    };
    auto const locals = std::span { own.locals };
    auto const kept = locals.first(locals.size() - own.leftOut);
    auto const notYet = std::ranges::find_if(kept, isNamed);
    auto const leftOut = std::ranges::find_if(locals.last(own.leftOut), isNamed);
    // What is found further out may be hidden by one that the compiler left out: nobody can tell whether the
    // frame stands in its block.
    auto doubt = std::string {}; // Why it may be a member that was not found.
    auto const answer = [&](Lookup found) {
        if (leftOut == locals.end())
            return doubt.empty() || found.certainty == Certainty::Uncertain
                       ? found
                       : uncertain(std::move(found.value), doubt);
        return uncertain(std::move(found.value),
                         "the compiler left out a variable of this name that may be the one meant here");
    };
    auto const inner = std::ranges::find_if(
        kept, [&](dwarf::Entry const& entry) { return isNamed(entry) && !reader.isDeclaredLater(entry); });
    if (inner != kept.end())
        return answer({ .value = reader.valueOf(*inner) });
    if (auto const argument = std::ranges::find_if(own.arguments, isNamed); argument != own.arguments.end())
        return answer({ .value = reader.valueOf(*argument) });

    auto const hits = findNamed(_names, view->scope, wanted);
    auto const nameIn = [this](NamedEntry const& hit) {
        return hit.enumeration.has_value()
                   ? std::format("{}::{}", _names.typeName(hit.enumeration), nameOf(hit.entry))
                   : _names.variableName(hit.entry);
    };
    auto const valueOf = [&](NamedEntry const& hit) {
        return hit.enumeration.has_value()
                   ? reader.enumeratorOf(hit.entry, *hit.enumeration)
                   : VariableReader { context, _lists, {}, formats }.valueOf(hit.entry);
    };
    if (hits.reach != NamedEntries::Reach::Inside)
    {
        // In a function of an object its members are nearer than what is around its type.
        auto const object = std::ranges::find_if(
            own.arguments, [](dwarf::Entry const& entry) { return nameOf(declarationOf(entry)) == "this"; });
        if (object != own.arguments.end() && wanted.parts().size() == 1 && !wanted.isFromTheRoot())
        {
            constexpr auto Unreadable = std::string_view { "`this` cannot be read" };
            auto const target = reader.valueOf(*object).child("*");
            auto member =
                target.value.has_value() ? target.value->child(name) : reader.memberBehind(*object, name);
            if (member.value.has_value())
                return target.value.has_value()
                           ? answer(std::move(member))
                           : uncertain(std::move(member.value),
                                       std::format("it is a member, and {}", Unreadable));
            if (member.certainty == Certainty::Uncertain)
                doubt = target.value.has_value()
                            ? std::format("it may be a member of `this`: {}", member.detail)
                            : std::format("{}, so it may be a member", Unreadable);
        }
    }
    if (!hits.entries.empty())
    {
        auto found = Lookup { .value = valueOf(hits.entries.front()) };
        if (hits.entries.size() > 1)
            found = uncertain(std::move(found.value),
                              std::format("there are {} of this name, and nothing tells which is meant",
                                          hits.entries.size()));
        else if (hits.reach == NamedEntries::Reach::Elsewhere)
            found = uncertain(std::move(found.value),
                              std::format("it is `{}`, which is not in what the function is in",
                                          nameIn(hits.entries.front())));
        return answer(std::move(found));
    }
    if (notYet != kept.end())
        return answer({ .value = reader.valueOf(*notYet) });
    if (leftOut != locals.end())
        return answer({ .value = reader.valueOf(*leftOut) });
    if (_names.indexOf(view->scope.unit()) == nullptr)
        return uncertain(std::nullopt, "there is too much debug information here to look for names");
    if (_info->units().size() > 1)
        return uncertain(std::nullopt, "only what was compiled together with the function was searched");
    return answer({});
}

} // namespace isoline::symbols::detail
