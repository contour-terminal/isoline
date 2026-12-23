// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/FunctionNames.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Limits.hpp>
#include <isoline/dwarf/Unit.hpp>
#include <isoline/symbols/detail/QualifiedName.hpp>

namespace isoline::symbols::detail
{

namespace
{

    using dwarf::At;
    using dwarf::Tag;

    /// A tag whose entries name what is in them.
    struct ScopeRow
    {
        Tag tag;
        std::string_view nameless; ///< What stands for one without a name.
    };

    constexpr auto ScopeTable = std::to_array<ScopeRow>({
        { .tag = Tag::Namespace, .nameless = AnonymousNamespace },
        { .tag = Tag::ClassType, .nameless = "(anonymous class)" },
        { .tag = Tag::StructureType, .nameless = "(anonymous struct)" },
        { .tag = Tag::UnionType, .nameless = "(anonymous union)" },
        { .tag = Tag::EnumerationType, .nameless = "(anonymous enum)" },
        { .tag = Tag::InterfaceType, .nameless = "(anonymous interface)" },
        { .tag = Tag::Subprogram, .nameless = "(anonymous function)" },
    });

} // namespace

dwarf::Entry declarationOf(dwarf::Entry const& entry)
{
    auto result = entry;
    for ([[maybe_unused]] auto const step: std::views::iota(0U, entry.unit().limits().referenceChain))
    {
        auto next = std::optional<dwarf::Entry> {};
        for (auto const name: { At::Specification, At::AbstractOrigin })
            if (auto const attribute = result.attribute(name);
                !next.has_value() && attribute.has_value() && attribute->has_value())
                if (auto const target = (*attribute)->asReference(); target.has_value())
                    next = *target;
        if (!next.has_value())
            break;
        result = *next;
    }
    return result;
}

bool hasFlag(dwarf::Entry const& entry, dwarf::At name)
{
    auto const attribute = entry.attribute(name);
    return attribute.has_value() && attribute->has_value() && (*attribute)->asFlag().value_or(false);
}

std::string_view nameOf(dwarf::Entry const& entry, dwarf::At name)
{
    auto const attribute = entry.attribute(name);
    if (!attribute.has_value() || !attribute->has_value())
        return {};
    return (*attribute)->asString(LongestName).value_or(std::string_view {});
}

bool isScope(dwarf::Tag tag) noexcept
{
    return std::ranges::contains(ScopeTable, tag, &ScopeRow::tag);
}

std::shared_ptr<FunctionNames::Scopes const> FunctionNames::scopesOf(dwarf::Unit const& unit)
{
    /// A scope around the entry the walk is at.
    struct Open
    {
        uint16_t depth = 0;
        uint32_t offset = 0;
    };

    auto const key = static_cast<uint32_t>(unit.offset());
    if (auto known = _scopes.find(key))
        return known;
    auto scopes = std::make_shared<Scopes>();
    auto open = std::vector<Open> {};
    auto entry = unit.root().transform([](dwarf::Entry const& root) { return std::optional { root }; });
    while (entry.has_value() && entry->has_value())
    {
        auto const& current = **entry;
        if (current.offset() - unit.offset() > _unitBytes
            || scopes->size() * sizeof(Scopes::value_type) > _allowance)
        {
            scopes->clear();
            break;
        }
        // Whatever the entry is, what does not lie above it has ended.
        while (!open.empty() && open.back().depth >= current.depth())
            open.pop_back();
        if (isScope(current.tag()))
        {
            auto const offset = static_cast<uint32_t>(current.offset());
            if (!open.empty())
                scopes->emplace_back(offset, open.back().offset);
            open.push_back({ .depth = current.depth(), .offset = offset });
        }
        entry = current.next();
    }
    // What was read of a damaged unit is right as far as it goes.
    scopes->shrink_to_fit();
    _scopes.keep(key, scopes, sizeof(Scopes) + (scopes->capacity() * sizeof(Scopes::value_type)), _allowance);
    return scopes;
}

std::string FunctionNames::shortName(dwarf::Entry const& function)
{
    auto const declaration = declarationOf(function);
    auto name = nameOf(declaration);
    if (name.empty())
        name = nameOf(declaration, At::LinkageName);
    return std::string { name.empty() ? nameOf(function, At::LinkageName) : name };
}

std::string FunctionNames::functionName(dwarf::Entry const& function, InlineNamespaces inlineOnes)
{
    auto const declaration = declarationOf(function);
    auto name = shortName(function);
    if (nameOf(declaration).empty())
        return name;

    auto const& unit = declaration.unit();
    auto const scopes = scopesOf(unit);
    auto const around = [&](uint64_t offset) -> std::optional<dwarf::Entry> {
        auto const row = std::ranges::lower_bound(*scopes, offset, {}, &Scopes::value_type::first);
        if (row == scopes->end() || row->first != offset)
            return std::nullopt;
        auto const scope = unit.entryAt(row->second);
        return scope.has_value() ? std::optional { *scope } : std::nullopt;
    };
    // Each scope begins before what is in it, so this ends. What is in a function is named without it.
    auto scope = around(declaration.offset());
    while (scope.has_value() && scope->tag() != Tag::Subprogram)
    {
        auto const own = nameOf(*scope);
        if (name.size() + own.size() > LongestName)
            break;
        auto const isLeftOut = inlineOnes == InlineNamespaces::LeftOut && scope->tag() == Tag::Namespace
                               && !own.empty() && hasFlag(*scope, At::ExportSymbols);
        auto const row = std::ranges::find(ScopeTable, scope->tag(), &ScopeRow::tag);
        if (!isLeftOut && row != ScopeTable.end())
            name = std::format("{}::{}", own.empty() ? row->nameless : own, name);
        scope = around(scope->offset());
    }
    return name;
}

} // namespace isoline::symbols::detail
