// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/VariableSource.hpp>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/symbols/FormatterRules.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/Target.hpp>
#include <isoline/symbols/detail/DwarfValue.hpp>
#include <isoline/symbols/detail/Names.hpp>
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

Children VariableSource::variables(LogicalFrame const& frame,
                                   Surroundings surroundings,
                                   Scope const& scope,
                                   IGuest& guest,
                                   uint64_t first,
                                   uint32_t count)
{
    auto view = viewOf(frame);
    if (!view.has_value())
        return {};
    view->files = std::move(surroundings.files);
    view->frameBase = surroundings.frameBase;
    view->writes = std::move(surroundings.writes);
    view->frameBaseLocal = std::move(surroundings.frameBaseLocal);
    auto const context = std::make_shared<ValueContext const>(ValueContext {
        .types = Types { _names },
        .guest = guest,
        .functionName = _functionName,
    });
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

} // namespace isoline::symbols::detail
