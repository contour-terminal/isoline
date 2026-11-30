// SPDX-License-Identifier: Apache-2.0
#include <isoline/binary/TypeCanon.hpp>

#include <core/Assert.hpp>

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
    /// The mark a reference into its own group is rewritten with, above its position in the group: no
    /// canonical id has it, as no type section holds 2^31 types.
    constexpr auto IntraGroupReference = uint32_t { 1 } << 31;
} // namespace

std::vector<uint32_t> canonicalTypeIds(std::span<SubType const> types, std::span<RecursionGroup const> groups)
{
    auto const sections = std::array { TypeSection { .types = types, .groups = groups } };
    return jointCanonicalTypeIds(sections);
}

std::vector<uint32_t> jointCanonicalTypeIds(std::span<TypeSection const> sections)
{
    auto total = std::size_t { 0 };
    for (auto const& section: sections)
    {
        Require(partitionsTypes(section.groups, section.types.size()));
        total += section.types.size();
    }
    Require(total < IntraGroupReference);
    auto ids = std::vector<uint32_t> {};
    ids.reserve(total);
    // Each group rewritten, mapped to the position of the first type of the first group it was seen at.
    auto firstOf = std::map<std::vector<SubType>, uint32_t> {};
    for (auto const& section: sections)
    {
        auto const sectionStart = static_cast<uint32_t>(ids.size());
        for (auto const& group: section.groups)
        {
            auto const end = group.first + group.count;
            auto const rewrite = [&](uint32_t referenced) {
                Require(referenced < end);
                return referenced < group.first ? ids[sectionStart + referenced]
                                                : IntraGroupReference | (referenced - group.first);
            };
            auto canonical = std::vector<SubType> {};
            canonical.reserve(group.count);
            for (auto const& type: section.types.subspan(group.first, group.count))
                canonical.push_back(mapTypeIndices(type, rewrite));
            auto const first = firstOf.try_emplace(std::move(canonical), sectionStart + group.first).first->second;
            for (auto const position: std::views::iota(uint32_t { 0 }, group.count))
                ids.push_back(first + position);
        }
    }
    return ids;
}

} // namespace isoline::binary
