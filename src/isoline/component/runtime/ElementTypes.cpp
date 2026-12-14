// SPDX-License-Identifier: Apache-2.0
#include <isoline/component/runtime/ElementTypes.hpp>

#include <core/FNV.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <ranges>
#include <set>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/component/Limits.hpp>
#include <isoline/component/runtime/ComponentStore.hpp>
#include <isoline/component/runtime/Resources.hpp>

namespace isoline::component::runtime
{

namespace
{
    /// 64-bit FNV-1a.
    constexpr auto DigestOf =
        core::FNV<char, uint64_t> { uint64_t { 0x100'0000'01b3 }, uint64_t { 0xcbf2'9ce4'8422'2325 } };

    /// The steps reading @p label costs.
    [[nodiscard]] uint64_t stepsOf(std::string_view label) noexcept
    {
        return 1 + (label.size() / LabelBytesPerStep);
    }

    /// The identity of an inner type in @p bindings, or NoElement for an absent one (a case without a
    /// payload, a result's missing half, a stream or a future without one).
    [[nodiscard]] ElementTypeId childOf(ResourceBindings const& bindings,
                                        std::optional<types::TypeId> child) noexcept
    {
        return child ? bindings.elementTypeOf(*child) : NoElement;
    }

    /// The runtime type of the resource an own or a borrow of @p type names in @p bindings; none for any
    /// other type.
    [[nodiscard]] std::optional<ResourceTypeIndex> resourceOf(ResourceBindings const& bindings,
                                                              types::DefinedType const& type) noexcept
    {
        if (!type.resource)
            return std::nullopt;
        return bindings[*type.resource];
    }

    /// The digest of @p type's structure, its labels charged to @p meter; its fields and children are
    /// charged with the visit.
    [[nodiscard]] std::expected<uint64_t, InstantiationFailure> digestOf(types::DefinedType const& type,
                                                                         ResourceBindings const& bindings,
                                                                         IIdentificationMeter& meter)
    {
        auto const resource = resourceOf(bindings, type);
        auto digest = DigestOf(DigestOf.basis(), static_cast<uint32_t>(type.kind));
        digest = DigestOf(digest, type.length);
        digest = DigestOf(digest, resource ? resource->value : 0U);
        for (auto const& child: type.children)
            digest = DigestOf(digest, childOf(bindings, child).value);
        for (auto const& label: type.labels)
        {
            if (auto charged = meter.charge(stepsOf(label.str())); !charged)
                return std::unexpected { std::move(charged.error()) };
            // Its length parts it from the next one.
            digest =
                DigestOf(DigestOf(digest, std::string_view { label.str() }), uint64_t { label.str().size() });
        }
        return digest;
    }

    /// Whether two types are of one structure, their inner types compared by identity; every child and label
    /// compared is charged to @p meter.
    [[nodiscard]] std::expected<bool, InstantiationFailure> oneStructure(types::DefinedType const& lhs,
                                                                         ResourceBindings const& lhsBindings,
                                                                         types::DefinedType const& rhs,
                                                                         ResourceBindings const& rhsBindings,
                                                                         IIdentificationMeter& meter)
    {
        if (auto charged = meter.charge(1 + lhs.children.size()); !charged)
            return std::unexpected { std::move(charged.error()) };
        if (lhs.kind != rhs.kind || lhs.length != rhs.length || lhs.labels.size() != rhs.labels.size()
            || resourceOf(lhsBindings, lhs) != resourceOf(rhsBindings, rhs)
            || !std::ranges::equal(lhs.children, rhs.children, [&](auto const& left, auto const& right) {
                   return childOf(lhsBindings, left) == childOf(rhsBindings, right);
               }))
            return false;
        for (auto const index: std::views::iota(std::size_t { 0 }, lhs.labels.size()))
        {
            auto const& left = lhs.labels[index].str();
            if (auto charged = meter.charge(stepsOf(left)); !charged)
                return std::unexpected { std::move(charged.error()) };
            if (left != rhs.labels[index].str())
                return false;
        }
        return true;
    }
} // namespace

ElementTypeTable::~ElementTypeTable()
{
    _budget->release(_heldBytes);
}

std::expected<void, InstantiationFailure> ElementTypeTable::hold(uint64_t bytes)
{
    if (!_budget->charge(bytes))
        return std::unexpected { InstantiationFailure { .kind = InstantiationFailureKind::LimitExceeded,
                                                        .detail = ComponentLimit::LiveValueBytes } };
    _heldBytes += bytes;
    return {};
}

std::expected<void, InstantiationFailure> ElementTypeTable::identify(types::TypeArena const& arena,
                                                                     types::TypeId root,
                                                                     ResourceBindings& bindings,
                                                                     IIdentificationMeter& meter)
{
    // The types to identify, each found once: `pending` is the part of them whose inner types are to be
    // looked at. What is found is charged first, so the two hold no more than the budget and the steps let.
    auto found = std::set<types::TypeId> {};
    auto pending = std::vector<types::TypeId> {};
    auto const visit = [&](types::TypeId type) -> std::expected<void, InstantiationFailure> {
        if (bindings.isElementTypeBound(type) || found.contains(type))
            return {};
        if (auto held = hold(BytesPerType); !held)
            return held;
        found.insert(type);
        pending.push_back(type);
        return {};
    };
    if (auto visited = visit(root); !visited)
        return visited;
    while (!pending.empty())
    {
        auto const& type = arena[pending.back()];
        pending.pop_back();
        if (auto charged = meter.charge(1 + type.children.size()); !charged)
            return charged;
        for (auto const& child: type.children)
            if (child)
                if (auto visited = visit(*child); !visited)
                    return visited;
    }
    // An arena interns a type after its inner types, so their ids are the lower ones (canonical::LayoutTable
    // rests on it too).
    for (auto const type: found)
    {
        auto identity = identityOf(arena, type, bindings, meter);
        if (!identity)
            return std::unexpected { std::move(identity.error()) };
        bindings.bindElementType(type, *identity);
    }
    return {};
}

std::expected<ElementTypeId, InstantiationFailure> ElementTypeTable::identityOf(
    types::TypeArena const& arena,
    types::TypeId type,
    ResourceBindings const& bindings,
    IIdentificationMeter& meter)
{
    auto const& defined = arena[type];
    auto digest = digestOf(defined, bindings, meter);
    if (!digest)
        return std::unexpected { std::move(digest.error()) };
    *digest &= _digestMask;
    auto const [first, last] = _structures.equal_range(*digest);
    for (auto const& entry: std::ranges::subrange(first, last))
    {
        auto const& held = entry.second;
        auto same = oneStructure(defined, bindings, (*held.arena)[held.type], *held.bindings, meter);
        if (!same)
            return std::unexpected { std::move(same.error()) };
        if (*same)
            return held.id;
    }
    if (auto taken = hold(BytesPerStructure); !taken)
        return std::unexpected { std::move(taken.error()) };
    auto const id = ElementTypeId { .value = NoElement.value + 1 + _structures.size() };
    _structures.emplace_hint(
        last, *digest, Structure { .arena = &arena, .type = type, .bindings = &bindings, .id = id });
    return id;
}

} // namespace isoline::component::runtime
