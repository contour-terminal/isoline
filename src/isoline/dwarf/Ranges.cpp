// SPDX-License-Identifier: Apache-2.0
#include <isoline/dwarf/Ranges.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <span>
#include <vector>

#include <isoline/dwarf/Attribute.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Limits.hpp>
#include <isoline/dwarf/Unit.hpp>
#include <isoline/dwarf/detail/AddressList.hpp>
#include <isoline/dwarf/detail/Forms.hpp>

namespace isoline::dwarf
{

Expected<std::vector<AddressRange>> rangesOf(Entry const& entry)
{
    auto collector = detail::RangeCollector { entry.unit().limits(), detail::Joining::No };
    return detail::readRanges(entry, collector).and_then([&] { return collector.take(entry.unit()); });
}

Expected<void> visitLocations(Attribute const& location,
                              std::function<Walk(LocationAt const&)> const& visitor)
{
    if (detail::rowOf(location.form())->kind == detail::ValueKind::Expression)
        return location.asExpression().transform(
            [&](auto const& expression) { static_cast<void>(visitor({ .expression = expression })); });
    auto cursor = location.asOffset().and_then([&location](uint64_t offset) {
        return detail::AddressListCursor::of(location.unit(), detail::ListKind::Locations, offset);
    });
    if (!cursor.has_value())
        return std::unexpected { cursor.error() };
    while (true)
    {
        auto const entry = cursor->next();
        if (!entry.has_value())
            return std::unexpected { entry.error() };
        if (!entry->has_value())
            return {};
        if ((*entry)->kind == detail::ListEntryKind::Nothing)
            continue;
        auto found = LocationAt { .expression = (*entry)->expression };
        if ((*entry)->kind == detail::ListEntryKind::Range)
            found.range = (*entry)->range;
        if (visitor(found) == Walk::Stop)
            return {};
    }
}

Expected<std::optional<LocationAt>> locationAt(Attribute const& location, uint64_t pc)
{
    auto result = std::optional<LocationAt> {};
    return visitLocations(location,
                          [&](LocationAt const& each) {
                              if (each.range.has_value() && !each.range->contains(pc))
                                  return Walk::GoOn;
                              result = each;
                              // One without a range holds where no other does, which may still come.
                              return each.range.has_value() ? Walk::Stop : Walk::GoOn;
                          })
        .transform([&] { return result; });
}

Expected<std::optional<std::span<std::byte const>>> expressionAt(Attribute const& location, uint64_t pc)
{
    return locationAt(location, pc).transform([](std::optional<LocationAt> const& found) {
        return found.transform([](LocationAt const& at) { return at.expression; });
    });
}

} // namespace isoline::dwarf
