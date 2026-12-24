// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/UnitIndex.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <iterator>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/dwarf/Attribute.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Limits.hpp>
#include <isoline/dwarf/Ranges.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/dwarf/Unit.hpp>
#include <isoline/symbols/detail/Entries.hpp>

namespace isoline::symbols::detail
{

namespace
{

    using dwarf::At;
    using dwarf::Tag;

    /// What an entry of a tag is to the names below it.
    enum class ScopeRole : uint8_t
    {
        None,      ///< Nothing: what is in it belongs to what that is in.
        Namespace, ///< A namespace.
        Type,      ///< A type, whose members are named after it.
        Function,  ///< A function: what is in it is no static of the unit.
    };

    struct ScopeRow
    {
        Tag tag;
        ScopeRole role;
    };

    constexpr auto ScopeTable = std::to_array<ScopeRow>({
        { .tag = Tag::Namespace, .role = ScopeRole::Namespace },
        { .tag = Tag::ClassType, .role = ScopeRole::Type },
        { .tag = Tag::StructureType, .role = ScopeRole::Type },
        { .tag = Tag::UnionType, .role = ScopeRole::Type },
        { .tag = Tag::EnumerationType, .role = ScopeRole::Type },
        { .tag = Tag::InterfaceType, .role = ScopeRole::Type },
        { .tag = Tag::Subprogram, .role = ScopeRole::Function },
    });

    /// Tags beside those of ScopeTable whose entries have a name that belongs to a scope.
    constexpr auto NamedTags = std::to_array<Tag>(
        { Tag::Typedef, Tag::TemplateAlias, Tag::Variable, Tag::ImportedDeclaration, Tag::ImportedModule });

    /// Tags of entries whose names, if they have one, are told by what they are in, are asked for elsewhere,
    /// or hide no other. Any other kind is UnitIndex::others().
    constexpr auto KnownTags = std::to_array<Tag>({ Tag::CompileUnit,
                                                    Tag::PartialUnit,
                                                    Tag::SkeletonUnit,
                                                    Tag::Namespace,
                                                    Tag::ClassType,
                                                    Tag::StructureType,
                                                    Tag::UnionType,
                                                    Tag::EnumerationType,
                                                    Tag::InterfaceType,
                                                    Tag::Subprogram,
                                                    Tag::Typedef,
                                                    Tag::BaseType,
                                                    Tag::Variable,
                                                    Tag::ImportedDeclaration,
                                                    Tag::ImportedModule,
                                                    Tag::ImportedUnit,
                                                    Tag::Enumerator,
                                                    Tag::Member,
                                                    Tag::Inheritance,
                                                    Tag::Friend,
                                                    Tag::FormalParameter,
                                                    Tag::UnspecifiedParameters,
                                                    Tag::TemplateTypeParameter,
                                                    Tag::TemplateValueParameter,
                                                    Tag::GNUTemplateTemplateParam,
                                                    Tag::GNUTemplateParameterPack,
                                                    Tag::GNUFormalParameterPack,
                                                    Tag::Variant,
                                                    Tag::VariantPart,
                                                    Tag::SubrangeType,
                                                    Tag::GenericSubrange,
                                                    Tag::PointerType,
                                                    Tag::ReferenceType,
                                                    Tag::RvalueReferenceType,
                                                    Tag::PtrToMemberType,
                                                    Tag::ArrayType,
                                                    Tag::SubroutineType,
                                                    Tag::ConstType,
                                                    Tag::VolatileType,
                                                    Tag::RestrictType,
                                                    Tag::AtomicType,
                                                    Tag::UnspecifiedType,
                                                    Tag::DwarfProcedure,
                                                    Tag::LexicalBlock,
                                                    Tag::Label,
                                                    Tag::LLVMAnnotation,
                                                    Tag::LLVMPtrauthType });

    /// Tags of what `using` and `namespace A = B` make.
    constexpr auto ImportTags = std::to_array<Tag>({ Tag::ImportedDeclaration, Tag::ImportedModule });

    /// Tags of types beside those of ScopeTable that a type can be looked up by.
    constexpr auto OtherTypeTags = std::to_array<Tag>({ Tag::Typedef, Tag::BaseType });

    /// The most inline namespaces to take out of names: a library has a few.
    constexpr auto InlineNamespaces = std::size_t { 64 };

    [[nodiscard]] ScopeRole roleOf(Tag tag) noexcept
    {
        auto const row = std::ranges::find(ScopeTable, tag, &ScopeRow::tag);
        return row != ScopeTable.end() ? row->role : ScopeRole::None;
    }

} // namespace

bool isScope(dwarf::Tag tag) noexcept
{
    return roleOf(tag) != ScopeRole::None;
}

dwarf::Expected<UnitIndex> UnitIndex::of(dwarf::Unit const& unit, uint64_t readBudget)
{
    /// An entry around the one the walk is at.
    struct Open
    {
        uint16_t depth = 0;
        uint32_t offset = 0;
        Within inner = Within::Unit; ///< What is in it is within: a function, if it is one or in one.
    };

    auto index = UnitIndex { unit };
    auto open = std::vector<Open> {};
    auto inlineNamespaces = std::vector<uint32_t> {};
    auto entry = unit.root().transform([](dwarf::Entry const& root) { return std::optional { root }; });
    while (entry.has_value() && entry->has_value())
    {
        auto const& current = **entry;
        if (current.offset() - unit.offset() > readBudget)
            return std::unexpected { dwarf::Error { .code = dwarf::ErrorCode::LimitReached,
                                                    .section = dwarf::SectionId::Info,
                                                    .offset = current.offset() } };
        while (!open.empty() && open.back().depth >= current.depth())
            open.pop_back();
        auto const within = open.empty() ? Within::Unit : open.back().inner;
        index.add(current, open.empty() ? std::nullopt : std::optional { open.back().offset }, within);
        auto const role = roleOf(current.tag());
        if (role != ScopeRole::None)
            open.push_back({ .depth = current.depth(),
                             .offset = static_cast<uint32_t>(current.offset()),
                             .inner = role == ScopeRole::Function ? Within::Function : within });
        if (role == ScopeRole::Namespace && inlineNamespaces.size() < InlineNamespaces
            && hasFlag(current, At::ExportSymbols))
            inlineNamespaces.push_back(static_cast<uint32_t>(current.offset()));
        entry = current.next();
    }
    if (!entry.has_value())
        return std::unexpected { entry.error() };
    // The walk goes by rising places, but a definition may stand before or behind what it defines.
    std::ranges::stable_sort(index._definitions, {}, &Link::from);
    index.nameInlineNamespaces(inlineNamespaces);
    return index;
}

void UnitIndex::add(dwarf::Entry const& entry, std::optional<uint32_t> scope, Within within)
{
    auto const tag = entry.tag();
    auto const offset = static_cast<uint32_t>(entry.offset());
    auto const role = roleOf(tag);
    // DWARF 4 declares a static member as a member.
    auto const isStaticMember = tag == Tag::Member && hasFlag(entry, At::Declaration);
    auto const isOther =
        within == Within::Unit && !std::ranges::contains(KnownTags, tag) && !nameOf(entry).empty();
    if (isOther)
        _others.push_back(offset);
    if (scope.has_value()
        && (role != ScopeRole::None || isStaticMember || isOther || std::ranges::contains(NamedTags, tag)))
        _scopes.push_back({ .from = offset, .to = *scope });

    if (role == ScopeRole::Type || std::ranges::contains(OtherTypeTags, tag))
    {
        if (!nameOf(entry).empty())
            (hasFlag(entry, At::Declaration) ? _declaredTypes : _types).push_back(offset);
    }
    if (tag == Tag::EnumerationType && !hasFlag(entry, At::Declaration))
        _enumerations.push_back(offset);
    if (role == ScopeRole::Namespace)
        _namespaces.push_back(offset);
    if (within == Within::Unit && std::ranges::contains(ImportTags, tag))
        _imports.push_back(offset);
    if (tag != Tag::Variable || hasFlag(entry, At::Declaration))
        return;
    auto const specification = entry.attribute(At::Specification);
    if (specification.has_value() && specification->has_value())
    {
        auto const declared = (*specification)->asReference();
        if (declared.has_value() && &declared->unit() == _unit)
            _definitions.push_back({ .from = static_cast<uint32_t>(declared->offset()), .to = offset });
    }
    // One without a name is a string literal of the program, and an artificial one the compiler's own.
    auto const declaration = declarationOf(entry);
    if (within == Within::Unit && !nameOf(declaration).empty() && !hasFlag(entry, At::Artificial)
        && !hasFlag(declaration, At::Artificial))
        _statics.push_back(offset);
}

std::optional<dwarf::Entry> UnitIndex::follow(std::span<Link const> links, dwarf::Entry const& entry) const
{
    auto const row = std::ranges::lower_bound(links, entry.offset(), {}, &Link::from);
    if (row == links.end() || row->from != entry.offset())
        return std::nullopt;
    auto const other = _unit->entryAt(row->to);
    return other.has_value() ? std::optional { *other } : std::nullopt;
}

std::optional<dwarf::Entry> UnitIndex::scopeOf(dwarf::Entry const& entry) const
{
    return follow(_scopes, entry);
}

std::optional<dwarf::Entry> UnitIndex::definitionOf(dwarf::Entry const& declaration) const
{
    return follow(_definitions, declaration);
}

void UnitIndex::nameInlineNamespaces(std::span<uint32_t const> places)
{
    // No real one is longer.
    constexpr auto LongestNamespace = std::size_t { 256 };
    for (auto const place: places)
    {
        auto name = std::string {};
        auto isNamed = true;
        auto const found = _unit->entryAt(place);
        auto entry = found.has_value() ? std::optional { *found } : std::nullopt;
        while (entry.has_value() && isNamed)
        {
            // The namespace without a name exports its symbols, too, and is no part to take out.
            auto const text = nameOf(*entry);
            isNamed = !text.empty() && name.size() + text.size() < LongestNamespace;
            name.insert(0, std::string { text } + (name.empty() ? "" : "::"));
            entry = scopeOf(*entry);
        }
        if (isNamed && !std::ranges::contains(_inlineNamespaces, name))
            _inlineNamespaces.push_back(std::move(name));
    }
    std::ranges::stable_sort(_inlineNamespaces, std::ranges::greater {}, &std::string::size);
}

uint64_t UnitIndex::keptBytes() const noexcept
{
    auto total =
        sizeof(UnitIndex) + ((_scopes.capacity() + _definitions.capacity()) * sizeof(Link))
        + ((_statics.capacity() + _types.capacity() + _declaredTypes.capacity() + _enumerations.capacity()
            + _namespaces.capacity() + _imports.capacity() + _others.capacity())
           * sizeof(uint32_t));
    for (auto const& name: _inlineNamespaces)
        total += sizeof(std::string) + name.capacity();
    return total;
}

} // namespace isoline::symbols::detail
