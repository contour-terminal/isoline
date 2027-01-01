// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Expression.hpp>
#include <isoline/symbols/detail/CompleteTypes.hpp>
#include <isoline/symbols/detail/DwarfValue.hpp>
#include <isoline/symbols/detail/FunctionIndex.hpp>
#include <isoline/symbols/detail/Names.hpp>
#include <isoline/symbols/detail/Place.hpp>
#include <isoline/symbols/detail/ReadMeter.hpp>
#include <isoline/symbols/detail/Type.hpp>
#include <isoline/symbols/testing/Description.hpp>
#include <isoline/symbols/testing/FakeGuest.hpp>

namespace isoline::symbols::testing
{

/// Types made by hand, and a guest whose memory holds values of them.
class Stopped
{
  public:
    /// Whether the other units are asked for a type that a unit only declares.
    enum class OtherUnits : uint8_t
    {
        Unread,
        Asked,
    };

    /// @param description The types. It must outlive this object.
    /// @param others Whether what one unit declares is completed from the others.
    explicit Stopped(Description& description, OtherUnits others = OtherUnits::Unread):
        info { description.open() }
    {
        if (others == OtherUnits::Asked)
        {
            constexpr auto Enough = uint64_t { 1 } << 20U;
            index = detail::FunctionIndex::of(info, detail::ReadMeter { info.counters(), Enough }, Enough);
            complete.emplace(
                info,
                names,
                [this](std::span<std::string_view const> path) {
                    return detail::NamedPlaces { .places = index->types(path),
                                                 .extent = detail::SearchExtent::Whole };
                },
                [this](std::string_view name, uint64_t place) { return index->scopeOfType(name, place); });
        }
        context = std::make_shared<detail::ValueContext const>(detail::ValueContext {
            .types = detail::Types { names, complete.has_value() ? &*complete : nullptr },
            .guest = guest,
            .functionName = [](uint64_t address) -> std::optional<std::string> {
                return address == 0x100 ? std::optional<std::string> { "Point::length" } : std::nullopt;
            },
        });
    }

    /// The values and what completes their types keep the addresses of its members.
    Stopped(Stopped const&) = delete;
    Stopped(Stopped&&) = delete;
    Stopped& operator=(Stopped const&) = delete;
    Stopped& operator=(Stopped&&) = delete;
    ~Stopped() = default;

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
    std::optional<detail::FunctionIndex> index;    ///< Over all units, where they are asked.
    std::optional<detail::CompleteTypes> complete; ///< The same.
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
