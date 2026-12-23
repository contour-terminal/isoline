// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/VariableSource.hpp>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <isoline/dwarf/AddressIndex.hpp>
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

VariableSource::VariableSource(dwarf::DebugInfo const& info, NameLimits const& limits, Formatters formatters):
    _info { &info }, _formatters { std::move(formatters) }, _names { limits }, _lists { info.counters() }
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
                                   std::vector<uint64_t> files,
                                   FrameBase frameBase,
                                   Scope const& scope,
                                   IGuest& guest,
                                   uint64_t first,
                                   uint32_t count)
{
    auto view = viewOf(frame);
    if (!view.has_value())
        return {};
    view->files = std::move(files);
    view->frameBase = frameBase;
    auto const context = std::make_shared<ValueContext const>(ValueContext {
        .types = Types { _names },
        .guest = guest,
        .functionName = [this](uint64_t address) { return functionNameAt(address); },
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

std::optional<std::string> VariableSource::functionNameAt(uint64_t address)
{
    if (!_addresses.has_value())
        _addresses = dwarf::AddressIndex::of(*_info);
    auto const* const unit = _addresses->has_value() ? (*_addresses)->unitOf(address) : nullptr;
    auto const index = unit != nullptr ? _names.indexOf(*unit) : nullptr;
    auto const function = index != nullptr ? index->functionAt(address) : std::nullopt;
    if (!function.has_value())
        return std::nullopt;
    auto name = _names.functionName(*function);
    return name.empty() ? std::nullopt : std::optional { std::move(name) };
}

uint64_t VariableSource::keptBytes() const noexcept
{
    auto const addresses = _addresses.has_value() && _addresses->has_value() ? (*_addresses)->keptBytes() : 0;
    return _names.keptBytes() + addresses;
}

void VariableSource::trim(uint64_t allowance)
{
    auto const addresses = keptBytes() - _names.keptBytes();
    if (addresses > allowance)
        _addresses.reset();
    _names.trim(addresses > allowance ? allowance : allowance - addresses);
}

} // namespace isoline::symbols::detail
