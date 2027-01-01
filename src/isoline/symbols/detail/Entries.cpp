// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/Entries.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <expected>
#include <limits>
#include <optional>
#include <ranges>
#include <string_view>

#include <isoline/dwarf/Attribute.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Limits.hpp>
#include <isoline/dwarf/Unit.hpp>

namespace isoline::symbols::detail
{

using dwarf::At;

namespace
{

    /// The entry @p entry completes; nothing if it completes none or if that cannot be read.
    [[nodiscard]] std::optional<dwarf::Entry> completed(dwarf::Entry const& entry)
    {
        for (auto const name: { At::AbstractOrigin, At::Specification })
        {
            auto const attribute = entry.attribute(name);
            if (!attribute.has_value() || !attribute->has_value())
                continue;
            auto const other = (*attribute)->asReference();
            return other.has_value() ? std::optional { *other } : std::nullopt;
        }
        return std::nullopt;
    }

    /// An attribute as attributeOf() finds it, or why one on the way cannot be read.
    [[nodiscard]] dwarf::Expected<std::optional<dwarf::Attribute>> find(dwarf::Entry const& entry, At name)
    {
        auto current = std::optional { entry };
        for ([[maybe_unused]] auto const step: std::views::iota(0U, entry.unit().limits().referenceChain))
        {
            auto const attribute = current->attribute(name);
            if (!attribute.has_value() || attribute->has_value())
                return attribute;
            current = completed(*current);
            if (!current.has_value())
                return std::nullopt;
        }
        return std::nullopt;
    }

} // namespace

std::optional<dwarf::Attribute> attributeOf(dwarf::Entry const& entry, At name)
{
    return find(entry, name).value_or(std::nullopt);
}

dwarf::Entry declarationOf(dwarf::Entry const& entry)
{
    auto current = entry;
    for ([[maybe_unused]] auto const step: std::views::iota(0U, entry.unit().limits().referenceChain))
    {
        auto const next = completed(current);
        if (!next.has_value())
            break;
        current = *next;
    }
    return current;
}

bool hasFlag(dwarf::Entry const& entry, At name)
{
    auto const attribute = entry.attribute(name);
    return attribute.has_value() && attribute->has_value() && (*attribute)->asFlag() == dwarf::FlagState::Set;
}

std::optional<uint64_t> numberOf(dwarf::Entry const& entry, At name)
{
    auto const attribute = entry.attribute(name);
    if (!attribute.has_value() || !attribute->has_value())
        return std::nullopt;
    auto const number = (*attribute)->asUnsigned();
    return number.has_value() ? std::optional { *number } : std::nullopt;
}

std::string_view nameOf(dwarf::Entry const& entry, At name)
{
    auto const attribute = entry.attribute(name);
    return attribute.has_value() && attribute->has_value() ? (*attribute)->asString(LongestName).value_or("")
                                                           : std::string_view {};
}

bool isOfNameless(std::string_view name) noexcept
{
    // What compilers write into such a name.
    constexpr auto Parts = std::to_array<std::string_view>(
        { "(anonymous", "{anonymous", "(unnamed", "<unnamed", "'unnamed", "(lambda", "<lambda", "'lambda" });
    return std::ranges::any_of(Parts, [name](std::string_view part) { return name.contains(part); });
}

dwarf::Expected<std::optional<dwarf::Entry>> typeOf(dwarf::Entry const& entry)
{
    auto const attribute = find(entry, At::Type);
    if (!attribute.has_value())
        return std::unexpected { attribute.error() };
    if (!attribute->has_value())
        return std::nullopt;
    auto const type = (*attribute)->asReference();
    if (!type.has_value())
        return std::unexpected { type.error() };
    return *type;
}

std::optional<uint64_t> elementCountOf(dwarf::Entry const& subrange)
{
    if (auto const count = numberOf(subrange, At::Count))
        return count;
    auto const upper = subrange.attribute(At::UpperBound);
    if (!upper.has_value() || !upper->has_value())
        return std::nullopt;
    // A number of fixed size does not say whether it has a sign. Without elements the bound is -1; any other
    // number is a bound without one.
    auto const lower = numberOf(subrange, At::LowerBound).value_or(0);
    if ((*upper)->asSigned() == int64_t { -1 } && lower == 0)
        return 0;
    auto const last = (*upper)->asUnsigned();
    if (!last.has_value() || *last < lower || *last - lower == std::numeric_limits<uint64_t>::max())
        return std::nullopt;
    return *last - lower + 1;
}

} // namespace isoline::symbols::detail
