// SPDX-License-Identifier: Apache-2.0
#include <isoline/binary/TypeCanon.hpp>

#include <core/Assert.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include <isoline/binary/Types.hpp>

namespace isoline::binary
{

namespace
{
    /// Orders groups in group form lexicographically, type by type, counting each two types compared.
    struct CountingGroupOrder
    {
        uint64_t* comparisons; ///< Incremented for every two types compared; never null.

        [[nodiscard]] bool operator()(std::vector<SubType> const& left,
                                      std::vector<SubType> const& right) const
        {
            return std::ranges::lexicographical_compare(
                left, right, [this](SubType const& a, SubType const& b) {
                    ++*comparisons;
                    return a < b;
                });
        }
    };
} // namespace

std::vector<SubType> resolveGroupForm(std::span<SubType const> form, uint32_t first)
{
    auto const count = static_cast<uint32_t>(form.size());
    auto const resolve = [&](uint32_t reference) -> uint32_t {
        if (reference < IntraGroupReferenceMark)
            return reference;
        auto const position = reference & ~IntraGroupReferenceMark;
        Require(position < count);
        return first + position;
    };
    auto resolved = std::vector<SubType> {};
    resolved.reserve(form.size());
    for (auto const& type: form)
        resolved.push_back(mapTypeIndices(type, resolve));
    return resolved;
}

std::vector<uint32_t> canonicalTypeIds(std::span<SubType const> types, std::span<RecursionGroup const> groups)
{
    auto comparisons = uint64_t { 0 };
    return canonicalTypeIds(types, groups, comparisons);
}

std::vector<uint32_t> canonicalTypeIds(std::span<SubType const> types,
                                       std::span<RecursionGroup const> groups,
                                       uint64_t& comparisons)
{
    auto const sections = std::array { TypeSection { .types = types, .groups = groups } };
    return jointCanonicalTypeIds(sections, comparisons);
}

std::vector<uint32_t> jointCanonicalTypeIds(std::span<TypeSection const> sections)
{
    auto comparisons = uint64_t { 0 };
    return jointCanonicalTypeIds(sections, comparisons);
}

std::vector<uint32_t> jointCanonicalTypeIds(std::span<TypeSection const> sections, uint64_t& comparisons)
{
    auto total = std::size_t { 0 };
    for (auto const& section: sections)
    {
        Require(partitionsTypes(section.groups, section.types.size()));
        total += section.types.size();
    }
    Require(total < IntraGroupReferenceMark);
    auto ids = std::vector<uint32_t> {};
    ids.reserve(total);
    // Each group in group form, mapped to the position of the first type of the first group it was seen
    // at, counted across the sections.
    auto firstOf =
        std::map<std::vector<SubType>, uint32_t, CountingGroupOrder> { CountingGroupOrder { &comparisons } };
    for (auto const& section: sections)
    {
        auto const sectionStart = static_cast<uint32_t>(ids.size());
        for (auto const& group: section.groups)
        {
            auto form =
                groupForm(section.types, group, [&](uint32_t referenced) { return ids[sectionStart + referenced]; });
            auto const first = firstOf.try_emplace(std::move(form), sectionStart + group.first).first->second;
            for (auto const position: std::views::iota(uint32_t { 0 }, group.count))
                ids.push_back(first + position);
        }
    }
    return ids;
}

} // namespace isoline::binary
