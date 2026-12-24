// SPDX-License-Identifier: Apache-2.0
#include <isoline/dap/detail/References.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include <isoline/meta/Check.hpp>
#include <isoline/symbols/SymbolSource.hpp>

namespace isoline::dap::detail
{

std::expected<int64_t, ReferenceError> References::add(Origin const& origin,
                                                       std::optional<symbols::Value> value)
{
    if (auto const known = _numbers.find(origin); known != _numbers.end())
    {
        _entries[placeOf(known->second)].value = std::move(value);
        return known->second;
    }
    if (!hasRoom())
        return std::unexpected { ReferenceError::StopIsFull };
    auto const number = _first + static_cast<int64_t>(_entries.size());
    if (std::cmp_greater(number, _most))
        return std::unexpected { ReferenceError::SessionIsFull };
    _entries.push_back({ .origin = origin, .value = std::move(value) });
    _numbers.emplace(origin, number);
    return number;
}

std::expected<Origin, ReferenceError> References::find(int64_t reference) const
{
    if (reference < 1 || std::cmp_greater_equal(reference - _first, _entries.size()))
        return std::unexpected { ReferenceError::Unknown };
    if (reference < _first)
        return std::unexpected { ReferenceError::Stale };
    return _entries[placeOf(reference)].origin;
}

std::size_t References::placeOf(int64_t reference) const
{
    ISOLINE_PRECONDITION(reference >= _first && std::cmp_less(reference - _first, _entries.size()));
    return static_cast<std::size_t>(reference - _first);
}

std::optional<symbols::Value> const& References::valueOf(int64_t reference) const
{
    return _entries[placeOf(reference)].value;
}

void References::keep(int64_t reference, symbols::Value value)
{
    _entries[placeOf(reference)].value = std::move(value);
}

std::expected<std::string, ReferenceError> References::nameOf(int64_t container,
                                                              uint64_t index,
                                                              std::string_view own)
{
    auto& names = _names[container];
    if (auto const known = names.shown.find(index); known != names.shown.end())
    {
        if (auto const child = names.children.find(known->second); child->second.own == own)
            return known->second;
        // Another child has the place now, after a write.
        names.children.erase(known->second);
        names.shown.erase(known);
        --_named;
    }
    if (!hasRoom())
        return std::unexpected { ReferenceError::StopIsFull };
    auto shown = std::string { own };
    if (names.children.contains(shown))
    {
        auto& last = names.repetitions.try_emplace(shown, 1).first->second;
        // A child may be called `x (2)` itself.
        while (names.children.contains(shown))
            shown = std::format("{} ({})", own, ++last);
    }
    names.children.emplace(shown, SentChild { .index = index, .own = std::string { own } });
    names.shown.emplace(index, shown);
    ++_named;
    return shown;
}

std::optional<SentChild> References::childNamed(int64_t container, std::string_view shown) const
{
    auto const names = _names.find(container);
    if (names == _names.end())
        return std::nullopt;
    auto const child = names->second.children.find(shown);
    return child != names->second.children.end() ? std::optional { child->second } : std::nullopt;
}

void References::dropValues() noexcept
{
    for (auto& entry: _entries)
        entry.value.reset();
}

void References::clear() noexcept
{
    _first += static_cast<int64_t>(_entries.size());
    _entries.clear();
    _numbers.clear();
    _names.clear();
    _named = 0;
}

} // namespace isoline::dap::detail
