// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/NameSearch.hpp>

#include <algorithm>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/symbols/detail/Entries.hpp>
#include <isoline/symbols/detail/Names.hpp>
#include <isoline/symbols/detail/QualifiedName.hpp>
#include <isoline/symbols/detail/UnitIndex.hpp>

namespace isoline::symbols::detail
{

namespace
{

    using dwarf::At;
    using dwarf::Tag;

    /// How deep things may be in each other: far beyond any program.
    constexpr auto MostScopes = 64;

    enum class ScopeSort : uint8_t
    {
        Namespace,
        Type,
        Function,
    };

    /// Whether a name must say that something is in a scope.
    enum class Mention : uint8_t
    {
        Needed,
        Optional,
    };

    /// A namespace, a type or a function that something is in.
    struct ScopePart
    {
        std::string_view name {};
        ScopeSort sort = ScopeSort::Namespace;
        Mention mention = Mention::Needed;
        uint64_t place = 0; ///< Of a function, whose name need not be its own.

        /// Whether two entries are for one scope: a namespace has one wherever it is opened.
        [[nodiscard]] bool isSameAs(ScopePart const& other) const noexcept
        {
            return sort == other.sort
                   && (sort == ScopeSort::Function ? place == other.place : name == other.name);
        }
    };

    [[nodiscard]] ScopePart partOf(dwarf::Entry const& scope)
    {
        auto result = ScopePart { .name = nameOf(scope), .place = scope.offset() };
        switch (scope.tag())
        {
            case Tag::Subprogram: result.sort = ScopeSort::Function; return result;
            case Tag::Namespace:
                if (result.name.empty() || hasFlag(scope, At::ExportSymbols))
                    result.mention = Mention::Optional;
                return result;
            default: break;
        }
        result.sort = ScopeSort::Type;
        if (result.name.empty() || (scope.tag() == Tag::EnumerationType && !hasFlag(scope, At::EnumClass)))
            result.mention = Mention::Optional;
        return result;
    }

    /// The scopes from @p innermost on outwards, the outermost first.
    [[nodiscard]] std::vector<ScopePart> scopesFrom(UnitIndex const& index,
                                                    std::optional<dwarf::Entry> const& innermost)
    {
        auto result = std::vector<ScopePart> {};
        auto scope = innermost;
        for ([[maybe_unused]] auto const step: std::views::iota(0, MostScopes))
        {
            if (!scope.has_value())
                break;
            // A definition stands where its declaration does.
            auto const declared = declarationOf(*scope);
            result.push_back(partOf(declared));
            scope = index.scopeOf(declared);
        }
        std::ranges::reverse(result);
        return result;
    }

    /// Takes the scopes that a name says from the end of those that something is in.
    /// @param said What stands before the last part of the name.
    /// @return The scopes that are left; nothing if it is in others than the name says.
    [[nodiscard]] std::optional<std::span<ScopePart const>> withoutSaid(std::span<ScopePart const> scopes,
                                                                        std::span<std::string const> said)
    {
        while (!said.empty())
        {
            if (scopes.empty())
                return std::nullopt;
            auto const& scope = scopes.back();
            if (scope.name == said.back() || withoutArguments(scope.name) == said.back())
                said = said.first(said.size() - 1);
            else if (scope.mention == Mention::Needed)
                return std::nullopt;
            scopes = scopes.first(scopes.size() - 1);
        }
        return scopes;
    }

    /// How near to a function something is that a name fits: the further the function is in the same scopes,
    /// the nearer.
    struct Nearness
    {
        NamedEntries::Reach reach = NamedEntries::Reach::Elsewhere;
        std::size_t depth = 0;

        [[nodiscard]] auto operator<=>(Nearness const&) const noexcept = default;
    };

    /// @param around The scopes that nothing in the name says.
    /// @param function Those of the function, itself the last.
    /// @return How near; nothing for what the function cannot mean by that name.
    [[nodiscard]] std::optional<Nearness> nearnessOf(std::span<ScopePart const> around,
                                                     std::span<ScopePart const> function)
    {
        auto const isNeeded = [](ScopePart const& part) {
            return part.mention == Mention::Needed;
        };
        auto depth = std::size_t { 0 };
        auto inside = function | std::views::filter(isNeeded);
        auto next = inside.begin();
        auto isAround = true;
        auto reach = NamedEntries::Reach::Around;
        for (auto const& part: around | std::views::filter(isNeeded))
        {
            isAround = isAround && next != inside.end() && next->isSameAs(part);
            if (!isAround && part.sort != ScopeSort::Namespace)
                return std::nullopt;
            if (!isAround)
                continue;
            if (part.sort == ScopeSort::Function)
                reach = NamedEntries::Reach::Inside;
            ++depth;
            ++next;
        }
        return isAround ? Nearness { .reach = reach, .depth = depth } : Nearness {};
    }

} // namespace

NamedEntries findNamed(Names& names, dwarf::Entry const& function, QualifiedName const& name)
{
    auto result = NamedEntries {};
    auto const& parts = name.parts();
    auto const& unit = function.unit();
    auto const index = names.indexOf(unit);
    if (index == nullptr || parts.empty() || name.parameters() == Parameters::Given)
        return result;
    auto const places = names.valuesNamed(unit, parts.back());
    auto const said = std::span { parts }.first(parts.size() - 1);
    auto const own = scopesFrom(*index, function);
    auto const entryAt = [&unit](uint32_t place) -> std::optional<dwarf::Entry> {
        if (place == 0)
            return std::nullopt;
        auto const found = unit.entryAt(place);
        return found.has_value() ? std::optional { *found } : std::nullopt;
    };
    auto nearest = Nearness {};
    for (auto const at: std::views::iota(std::size_t { 0 }, places.size() / 2))
    {
        auto const entry = entryAt(places[2 * at]);
        auto const enumeration = entryAt(places[(2 * at) + 1]);
        auto const scopes = scopesFrom(
            *index,
            enumeration.has_value() ? enumeration : entry.and_then([&index](dwarf::Entry const& found) {
                return index->scopeOf(declarationOf(found));
            }));
        auto const around = withoutSaid(scopes, said);
        auto const isAtRoot = around.has_value() && std::ranges::all_of(*around, [](ScopePart const& part) {
                                  return part.mention == Mention::Optional;
                              });
        if (!entry.has_value() || !around.has_value() || (name.isFromTheRoot() && !isAtRoot))
            continue;
        auto const nearness = nearnessOf(*around, own);
        if (!nearness.has_value() || (!result.entries.empty() && *nearness < nearest))
            continue;
        if (*nearness > nearest)
            result.entries.clear();
        nearest = *nearness;
        result.entries.emplace_back(*entry, enumeration);
    }
    result.reach = nearest.reach;
    return result;
}

} // namespace isoline::symbols::detail
