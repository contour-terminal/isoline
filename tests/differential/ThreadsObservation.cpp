// SPDX-License-Identifier: Apache-2.0
#include "ThreadsObservation.hpp"

#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>

namespace isoline::differential
{

FieldMask everyThreadsField() noexcept
{
    auto mask = FieldMask {};
    for (auto const& row: ThreadsFields)
        mask = mask.with(row.field);
    return mask;
}

FieldMask scheduleIndependentFields() noexcept
{
    auto mask = FieldMask {};
    for (auto const& row: ThreadsFields)
        if (row.dependence == ScheduleDependence::Independent)
            mask = mask.with(row.field);
    return mask;
}

std::optional<Divergence> compareThreads(ThreadsObservation const& expected,
                                         ThreadsObservation const& actual,
                                         FieldMask mask,
                                         std::string_view participant)
{
    auto const divergence = [&](std::string field, uint64_t want, uint64_t have) {
        return Divergence { .participant = std::string { participant },
                            .field = std::move(field),
                            .expected = std::format("{:#x}", want),
                            .actual = std::format("{:#x}", have) };
    };
    for (auto const& row: ThreadsFields)
        if (mask.contains(row.field) && row.runValue != nullptr
            && row.runValue(expected) != row.runValue(actual))
            return divergence(std::string { row.name }, row.runValue(expected), row.runValue(actual));
    if (expected.agents.size() != actual.agents.size())
        return divergence("agents", expected.agents.size(), actual.agents.size());
    for (auto const agent: std::views::iota(std::size_t { 0 }, expected.agents.size()))
        for (auto const& row: ThreadsFields)
            if (mask.contains(row.field) && row.agentValue != nullptr
                && row.agentValue(expected.agents[agent]) != row.agentValue(actual.agents[agent]))
                return divergence(std::format("agent {} {}", agent, row.name),
                                  row.agentValue(expected.agents[agent]),
                                  row.agentValue(actual.agents[agent]));
    return std::nullopt;
}

uint64_t digestOf(std::span<std::byte const> bytes) noexcept
{
    auto digest = uint64_t { 0xCBF2'9CE4'8422'2325 };
    for (auto const byte: bytes)
        digest = (digest ^ std::to_integer<uint64_t>(byte)) * uint64_t { 0x100'0000'01B3 };
    return digest;
}

} // namespace isoline::differential
