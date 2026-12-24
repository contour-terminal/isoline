// SPDX-License-Identifier: Apache-2.0
#include "FuzzRowOptions.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <expected>
#include <format>
#include <iterator>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <Corpus.hpp>
#include <DifferentialRunner.hpp>
#include <Observation.hpp>
#include <WorkBudget.hpp>
#include <isoline/execution/CompiledExecutor.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/interpreter/Dispatch.hpp>
#include <isoline/runtime/MemoryLayout.hpp>

namespace isoline::fuzz
{

namespace
{

    /// A refusal of kind @p kind.
    [[nodiscard]] std::unexpected<FuzzRowOptionsError> refused(FuzzRowOptionsErrorKind kind,
                                                               std::string message)
    {
        return std::unexpected { FuzzRowOptionsError { .kind = kind, .message = std::move(message) } };
    }

    /// The spellings of @p rows, separated by commas: what a refusal lists as the values a flag takes.
    template <typename Row, std::size_t Count>
    [[nodiscard]] std::string spellingsOf(std::array<Row, Count> const& rows)
    {
        auto text = std::string {};
        for (auto const& row: rows)
            text += std::format("{}{}", text.empty() ? "" : ", ", row.spelling);
        return text;
    }

    /// The row of @p rows spelled @p spelling, or none.
    template <typename Row, std::size_t Count>
    [[nodiscard]] Row const* rowSpelled(std::array<Row, Count> const& rows,
                                        std::string_view spelling) noexcept
    {
        auto const row = std::ranges::find(rows, spelling, &Row::spelling);
        return row == rows.end() ? nullptr : &*row;
    }

    /// The lanes a -isoline_lane= value names.
    [[nodiscard]] std::optional<LaneSelection> laneSelectionNamed(std::string_view value) noexcept
    {
        auto const lane = differential::laneNamed(value);
        if (!lane)
            return std::nullopt;
        return *lane == differential::Lane::Deterministic ? LaneSelection::Deterministic
                                                          : LaneSelection::Production;
    }

    /// Parses a -isoline_participants= value into @p options.
    [[nodiscard]] std::expected<void, FuzzRowOptionsError> parseParticipants(std::string_view value,
                                                                             FuzzRowOptions& options)
    {
        if (value == "every")
            return {};
        for (auto const part: value | std::views::split(','))
        {
            auto const spelling = std::string_view { part.begin(), part.end() };
            auto const* row = rowSpelled(ParticipantNames, spelling);
            if (row == nullptr)
                return refused(
                    FuzzRowOptionsErrorKind::UnknownValue,
                    std::format("-isoline_participants names no participant '{}'; it takes every, or "
                                "a comma-separated list of {}",
                                spelling,
                                spellingsOf(ParticipantNames)));
            if (std::ranges::contains(options.participants, row->name))
                return refused(FuzzRowOptionsErrorKind::RepeatedParticipant,
                               std::format("-isoline_participants names '{}' twice", spelling));
            options.participants.push_back(row->name);
        }
        if (options.participants.front() != ParticipantName::Reference)
            return refused(
                FuzzRowOptionsErrorKind::NoReference,
                std::format("-isoline_participants must name reference first, the expected side: '{}'",
                            value));
        return {};
    }

    /// Parses @p value of @p flag into @p options.
    [[nodiscard]] std::expected<void, FuzzRowOptionsError> parseFlag(FuzzRowFlag flag,
                                                                     std::string_view value,
                                                                     FuzzRowOptions& options)
    {
        switch (flag)
        {
            case FuzzRowFlag::Participants: return parseParticipants(value, options);
            case FuzzRowFlag::Lane:
                if (auto const lanes = laneSelectionNamed(value))
                {
                    options.lanes = *lanes;
                    return {};
                }
                return refused(
                    FuzzRowOptionsErrorKind::UnknownValue,
                    std::format("-isoline_lane names no lane '{}'; it takes deterministic or production",
                                value));
            case FuzzRowFlag::Features:
                if (auto const* row = rowSpelled(FeatureSets, value))
                {
                    options.features = row->name;
                    return {};
                }
                return refused(FuzzRowOptionsErrorKind::UnknownValue,
                               std::format("-isoline_features names no feature set '{}'; it takes {}",
                                           value,
                                           spellingsOf(FeatureSets)));
            case FuzzRowFlag::Collector: {
                auto const row = std::ranges::find(
                    differential::ParticipantCollectors, value, &differential::ParticipantCollectorRow::name);
                if (row != differential::ParticipantCollectors.end())
                {
                    options.collector = row->collector;
                    return {};
                }
                return refused(
                    FuzzRowOptionsErrorKind::UnknownValue,
                    std::format("-isoline_collector names no collector '{}'; it takes copying or stress",
                                value));
            }
        }
        return refused(FuzzRowOptionsErrorKind::UnknownFlag, "an unknown row flag");
    }

    /// Why @p host cannot run a participant that needs @p need, or none when it can.
    [[nodiscard]] std::optional<std::string> missing(ParticipantNeed need, ParticipantHost const& host)
    {
        switch (need)
        {
            case ParticipantNeed::Nothing: return std::nullopt;
            case ParticipantNeed::CompiledCode:
                if (host.compiledCode == HostCapability::Absent)
                    return "this host runs no compiled code";
                return std::nullopt;
            case ParticipantNeed::GuardPageCode:
                if (host.compiledCode == HostCapability::Absent)
                    return "this host runs no compiled code";
                if (host.guardPageCode == HostCapability::Absent)
                    return "this host's backend withholds guard-page code";
                if (!host.sanitizer.empty())
                    return std::format("guard pages run without a sanitizer (spec §7), and this build has {}",
                                       host.sanitizer);
                if (host.engines != EngineSet::WithGuardPages)
                    return "guard pages run in the guard-page target alone "
                           "(isoline_differential_guard_fuzzer)";
                return std::nullopt;
        }
        return "an unknown need";
    }

} // namespace

std::vector<differential::Participant> referenceParticipants(differential::Lane /*lane*/)
{
    return { differential::referenceParticipant() };
}

std::vector<differential::Participant> interpreterParticipants(differential::Lane /*lane*/)
{
    auto participants = std::vector<differential::Participant> {};
    for (auto const dispatch: interpreter::availableDispatches())
        participants.push_back(differential::interpreterParticipant(dispatch));
    return participants;
}

std::vector<differential::Participant> compiledExplicitParticipants(differential::Lane lane)
{
    return { differential::compiledParticipant(differential::modeOf(lane),
                                               execution::HostCpuFeatureProbe {}.features()) };
}

std::vector<differential::Participant> compiledTypedParticipants(differential::Lane lane)
{
    return { differential::typedParticipant(differential::modeOf(lane),
                                            execution::HostCpuFeatureProbe {}.features(),
                                            std::make_shared<std::atomic<uint64_t>>(0)) };
}

std::vector<differential::Participant> compiledGuardParticipants(differential::Lane lane)
{
    auto const features = execution::HostCpuFeatureProbe {}.features();
    auto participants = std::vector<differential::Participant> {};
    for (auto const& layout: runtime::MemoryLayoutTable)
        participants.push_back(
            differential::compiledGuardParticipant(differential::modeOf(lane), features, layout.row));
    return participants;
}

std::expected<FuzzRowOptions, FuzzRowOptionsError> parseFuzzRowOptions(
    std::span<std::string_view const> arguments)
{
    auto options = FuzzRowOptions {};
    auto given = std::array<bool, FuzzRowFlags.size()> {};
    for (auto const argument: arguments)
    {
        if (!argument.starts_with(FuzzRowFlagPrefix))
            continue;
        auto const equals = argument.find('=');
        auto const spelling = argument.substr(0, equals);
        auto const* row = rowSpelled(FuzzRowFlags, spelling);
        if (row == nullptr || equals == std::string_view::npos)
            return refused(FuzzRowOptionsErrorKind::UnknownFlag,
                           std::format("'{}' is no row flag; they are {}, each -isoline_<name>=<value>",
                                       spelling,
                                       spellingsOf(FuzzRowFlags)));
        auto& seen = given[static_cast<std::size_t>(row->flag)];
        if (seen)
            return refused(FuzzRowOptionsErrorKind::RepeatedFlag, std::format("{} is given twice", spelling));
        seen = true;
        auto const value = argument.substr(equals + 1);
        if (value.empty())
            return refused(FuzzRowOptionsErrorKind::UnknownValue,
                           std::format("{} is given no value", spelling));
        if (auto const parsed = parseFlag(row->flag, value, options); !parsed)
            return std::unexpected { parsed.error() };
    }
    return options;
}

ParticipantHost thisParticipantHost(EngineSet engines) noexcept
{
    auto const compiled = differential::hasCompiledEngine();
    return ParticipantHost {
        .sanitizer = differential::thisBuild().sanitizer,
        .engines = engines,
        .compiledCode = compiled ? HostCapability::Present : HostCapability::Absent,
        .guardPageCode =
            compiled && execution::hostRunsGuardPageCode() ? HostCapability::Present : HostCapability::Absent,
    };
}

std::expected<void, FuzzRowOptionsError> checkParticipants(FuzzRowOptions const& options,
                                                           ParticipantHost const& host)
{
    auto const withGarbageCollection =
        featureSetRow(options.features).garbageCollection == GarbageCollectionSupport::Runs;
    if (withGarbageCollection && options.participants.empty())
        return refused(FuzzRowOptionsErrorKind::GarbageCollectionDeferred,
                       std::format("feature set {} needs its participants named: not every engine runs GC",
                                   featureSetRow(options.features).spelling));
    for (auto const name: expandedParticipants(options.participants))
    {
        auto const& row = participantNameRow(name);
        if (withGarbageCollection && row.garbageCollection == GarbageCollectionSupport::Defers)
            return refused(FuzzRowOptionsErrorKind::GarbageCollectionDeferred,
                           std::format("participant {} does not run GC yet, which feature set {} needs",
                                       row.spelling,
                                       featureSetRow(options.features).spelling));
        if (auto const why = missing(row.need, host))
            return refused(FuzzRowOptionsErrorKind::Unavailable,
                           std::format("participant {} cannot run here: {}", row.spelling, *why));
    }
    return {};
}

std::vector<ParticipantName> expandedParticipants(std::span<ParticipantName const> names)
{
    auto expanded = std::vector<ParticipantName> {};
    for (auto const name: names)
    {
        auto const& row = participantNameRow(name);
        if (row.peer && !std::ranges::contains(expanded, *row.peer))
            expanded.push_back(*row.peer);
        if (!std::ranges::contains(expanded, name))
            expanded.push_back(name);
    }
    return expanded;
}

DifferentialSelection selectionFor(FuzzRowOptions const& options, EngineSet engines)
{
    auto selection = DifferentialSelection { .lanes = options.lanes,
                                             .engines = engines,
                                             .modes = featureSetRow(options.features).modes,
                                             .participants = {},
                                             .collector = options.collector };
    auto const stressed = options.collector == differential::ParticipantCollector::Stress;
    if (options.participants.empty())
    {
        if (stressed)
            selection.participants = [engines](differential::Lane lane) {
                return differential::underStressCollector(
                    differential::EngineSets[std::to_underlying(engines)].participants(lane));
            };
        return selection;
    }
    selection.participants = [names = expandedParticipants(options.participants),
                              stressed](differential::Lane lane) {
        auto participants = std::vector<differential::Participant> {};
        for (auto const name: names)
            std::ranges::move(participantNameRow(name).make(lane), std::back_inserter(participants));
        return stressed ? differential::underStressCollector(participants) : participants;
    };
    return selection;
}

std::string describeRowOptions(FuzzRowOptions const& options)
{
    auto participants = std::string {};
    for (auto const name: expandedParticipants(options.participants))
        participants +=
            std::format("{}{}", participants.empty() ? "" : ", ", participantNameRow(name).spelling);
    auto const lanes = [&] {
        switch (options.lanes)
        {
            case LaneSelection::Active: return "every active lane (deterministic and production)";
            case LaneSelection::Deterministic: return "the deterministic lane alone";
            case LaneSelection::Production: return "the production lane alone";
        }
        return "an unknown lane";
    }();
    return std::format("{} in {}, modules of feature set {}{}",
                       participants.empty() ? std::string { "every engine of the build" } : participants,
                       lanes,
                       featureSetRow(options.features).spelling,
                       options.collector == differential::ParticipantCollector::Stress
                           ? ", each also under the stress collector"
                           : "");
}

} // namespace isoline::fuzz
