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
                               VariableBudgets const& budgets,
                               std::function<std::optional<std::string>(uint64_t)> functionName,
                               Formatters formatters,
                               AskAllUnits allUnits,
                               AskForTypes allTypes,
                               AskForScope scopeOfType):
    _info { &info },
    _formatters { std::move(formatters) },
    _names { limits },
    _completeTypes { info, _names, std::move(allTypes), std::move(scopeOfType) },
    _budgets { budgets },
    _lists { info.counters(), budgets.locations },
    _functionName { std::move(functionName) },
    _allUnits { std::move(allUnits) }
{
    trim(limits.keptBytes);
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
        view->sourceFiles = std::move(standing.sourceFiles);
        view->writes = std::move(standing.writes);
        view->frameBaseLocal = std::move(standing.frameBaseLocal);
    }
    return view;
}

std::shared_ptr<ValueContext const> VariableSource::contextOf(IGuest& guest, uint64_t toComplete)
{
    return std::make_shared<ValueContext const>(ValueContext {
        .types = Types { _names, &_completeTypes, toComplete },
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
    auto const context = contextOf(guest, std::min(_budgets.lookup, Types::BytesToComplete));
    auto const formats = std::make_shared<FormatContext>(_formatters);
    auto reader = VariableReader { context, _lists, view, formats };
    auto const wanted = QualifiedName { name };

    auto const outside = [&](dwarf::Entry const& entry, Origin origin) {
        return VariableReader { context, _lists, {}, formats }.valueOf(entry, origin);
    };
    auto const sources = NameSources { .names = _names,
                                       .info = *_info,
                                       .completeTypes = _completeTypes,
                                       .budget = _budgets.lookup,
                                       .allUnits = &_allUnits,
                                       .addressOf = [&](dwarf::Entry const& entry) {
                                           return outside(entry, Origin::OfTheUnit).address();
                                       } };
    auto answer = findName(sources, *view, wanted);
    auto const finished = [&](std::optional<Value> value) {
        return answer.doubt.empty() ? Lookup { .value = std::move(value) }
                                    : uncertain(std::move(value), std::move(answer.doubt));
    };
    if (!answer.meaning.has_value() || answer.meaning->kind == Meaning::Kind::NoValue)
        return finished(std::nullopt);
    auto const& meaning = *answer.meaning;
    switch (meaning.kind)
    {
        case Meaning::Kind::OfTheFrame: return finished(reader.valueOf(meaning.entry, meaning.origin));
        case Meaning::Kind::OfAnotherFrame: return finished(reader.withoutValue(meaning.entry));
        case Meaning::Kind::Outside: return finished(outside(meaning.entry, meaning.origin));
        case Meaning::Kind::Enumerator:
            return finished(reader.enumeratorOf(meaning.entry, { *meaning.enumeration, meaning.origin }));
        case Meaning::Kind::Member:
        case Meaning::Kind::NoValue: break;
    }
    if (!meaning.object.has_value())
        return uncertain(std::nullopt, "it is a member, and there is no object here");
    auto const own = variablesOf(*view);
    auto const object = std::ranges::find_if(
        own.arguments, [](dwarf::Entry const& entry) { return nameOf(declarationOf(entry)) == "this"; });
    if (object == own.arguments.end())
        return uncertain(std::nullopt, "it is a member, and there is no object here");
    // The members that the language has, not what a rule for the type of the object shows.
    auto const targetOf = [](Value const& pointer) {
        return pointer.raw().child("*").value.transform([](Value const& target) { return target.raw(); });
    };
    auto target = targetOf(reader.valueOf(*object));
    for (auto const& pointer: *meaning.object)
        if (target.has_value())
            target = target->child(pointer).value.and_then(targetOf);
    auto const member = nameOf(meaning.entry);
    if (target.has_value())
        return finished(target->child(member).value);
    return uncertain(meaning.object->empty() ? reader.memberBehind(*object, member).value
                                             : std::optional { reader.withoutValue(meaning.entry) },
                     "it is a member, and `this` cannot be read");
}

} // namespace isoline::symbols::detail
