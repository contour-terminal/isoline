// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/TypedEntry.hpp>

#include <core/Utils.hpp>

#include <algorithm>
#include <cstddef>
#include <ranges>
#include <utility>
#include <variant>

#include <isoline/compiler/CompiledCode.hpp>

namespace isoline::compiler
{

namespace
{
    constexpr auto WordBytes = uint64_t { 8 };

    [[nodiscard]] constexpr uint64_t alignedTo16(uint64_t bytes) noexcept
    {
        return (bytes + 15) / 16 * 16;
    }
} // namespace

std::vector<uint32_t> hostCallTargetsOf(uint32_t trampolineOffset,
                                        std::span<uint32_t const> typedEntryOffsets)
{
    auto targets = std::vector<uint32_t> { trampolineOffset };
    for (auto const offset: typedEntryOffsets)
        if (offset > targets.back())
            targets.push_back(offset);
    return targets;
}

std::optional<TypedEntryLayout> typedEntryLayoutOf(std::span<intermediate::Type const> parameters,
                                                   std::span<intermediate::Type const> results,
                                                   machine::ConventionRow const& internalRow,
                                                   machine::ConventionRow const& hostRow,
                                                   std::pmr::memory_resource& memory)
{
    // Refused before a signature of any size is laid out: each argument keeps a word, as each result has one.
    if ((parameters.size() + 1) * WordBytes > TypedEntryAreaLimit
        || results.size() * WordBytes > TypedEntryAreaLimit
        || !std::ranges::all_of(results, [](auto type) { return typedEntryArgumentOf(type).has_value(); }))
        return std::nullopt;
    auto hostParameters = std::pmr::vector<intermediate::Type> { &memory };
    hostParameters.push_back(intermediate::Type::Pointer);
    for (auto const parameter: parameters)
    {
        auto const crossing = typedEntryArgumentOf(parameter);
        if (!crossing)
            return std::nullopt;
        hostParameters.push_back(*crossing);
    }
    auto internal = machine::assignCall(internalRow, parameters, results, memory);
    auto host = machine::assignArguments(hostRow, hostParameters, memory);
    auto const resultArea = uint64_t { internal.arguments.memoryBytes };
    auto const wordsAt = alignedTo16(resultArea + internal.results.memoryBytes);
    auto const areaBytes = alignedTo16(wordsAt + (hostParameters.size() * WordBytes));
    if (areaBytes > TypedEntryAreaLimit)
        return std::nullopt;
    auto const result = typedEntryResultOf(results);
    return TypedEntryLayout { .parameters = { parameters.begin(), parameters.end(), &memory },
                              .results = { results.begin(), results.end(), &memory },
                              .hostParameters = std::move(hostParameters),
                              .internal = std::move(internal),
                              .host = std::move(host),
                              .result = result,
                              .resultArea = resultArea,
                              .wordsAt = wordsAt,
                              .areaBytes = areaBytes };
}

bool movesInRegisters(TypedEntryLayout const& layout) noexcept
{
    if (layout.result == TypedEntryResult::Cells || layout.internal.arguments.memoryBytes != 0)
        return false;
    for (auto const [index, parameter]: core::views::enumerate(layout.parameters))
    {
        auto const position = static_cast<std::size_t>(index);
        if (parameter == intermediate::Type::V128
            || !std::holds_alternative<machine::PhysicalRegister>(layout.host.locations[position + 1]))
            return false;
        auto const& target = layout.internal.arguments.locations[position];
        if (std::ranges::contains(layout.host.locations | std::views::drop(position + 2), target))
            return false;
    }
    return true;
}

} // namespace isoline::compiler
