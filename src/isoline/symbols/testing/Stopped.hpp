// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Expression.hpp>
#include <isoline/symbols/detail/DwarfValue.hpp>
#include <isoline/symbols/detail/Names.hpp>
#include <isoline/symbols/detail/Place.hpp>
#include <isoline/symbols/detail/Type.hpp>
#include <isoline/symbols/testing/Description.hpp>
#include <isoline/symbols/testing/FakeGuest.hpp>

namespace isoline::symbols::testing
{

/// Types made by hand, and a guest whose memory holds values of them.
class Stopped
{
  public:
    /// @param description The types. It must outlive this object.
    explicit Stopped(Description& description): info { description.open() }
    {
        context = std::make_shared<detail::ValueContext const>(detail::ValueContext {
            .types = detail::Types { names },
            .guest = guest,
            .functionName = [](uint64_t address) -> std::optional<std::string> {
                return address == 0x100 ? std::optional<std::string> { "Point::length" } : std::nullopt;
            },
        });
    }

    /// The type at a place.
    [[nodiscard]] detail::Type type(uint32_t place) const
    {
        auto const entry = info.entryAt(place);
        REQUIRE(entry.has_value());
        return context->types.of(*entry);
    }

    /// A value of the type at @p place, somewhere.
    [[nodiscard]] std::shared_ptr<detail::DwarfValue> value(uint32_t place, detail::Place const& where) const
    {
        return std::make_shared<detail::DwarfValue>(context, "value", type(place), where);
    }

    /// A value of the type at @p place, in memory.
    [[nodiscard]] std::shared_ptr<detail::DwarfValue> at(uint32_t place, uint64_t address) const
    {
        return value(place, detail::Place::at(address));
    }

    /// The text of a value of @p bytes bytes, of which these are the low ones.
    [[nodiscard]] std::string text(uint32_t place, uint64_t low, std::size_t bytes = 8)
    {
        guest.put(0x40, 0, 8);
        guest.put(0x48, 0, 8);
        guest.put(0x40, low, bytes);
        return at(place, 0x40)->text();
    }

    dwarf::DebugInfo info;
    FakeGuest guest;
    detail::Names names;
    std::shared_ptr<detail::ValueContext const> context;
};

/// A value with its children, theirs and so on, `{ x = 1, y = { [0] = 2 } }`, as guests.txt writes them.
/// @param depth How deep to go.
[[nodiscard]] inline std::string shown(Value const& value, int depth = 4)
{
    auto text = value.text();
    if (depth == 0 || !text.starts_with('{'))
        return text;
    auto result = std::string { "{" };
    for (auto const& child: value.children(0, 100).values)
        result += (result.size() > 1 ? ", " : " ") + child.name() + " = " + shown(child, depth - 1);
    return result + " }";
}

} // namespace isoline::symbols::testing
