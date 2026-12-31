// SPDX-License-Identifier: Apache-2.0
#include "DifferentialEntry.hpp"

#include <core/Environment.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
#include <memory>
#include <optional>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "FuzzRowOptions.hpp"
#include "FuzzTargets.hpp"
#include "FuzzerEntry.hpp"
#include "ModuleGenerator.hpp"
#include <Corpus.hpp>
#include <DifferentialRunner.hpp>
#include <Observation.hpp>
#include <isoline/execution/CompiledExecutor.hpp>
#include <isoline/execution/FaultHandler.hpp>

namespace isoline::fuzz
{

namespace
{
    /// The lanes ISOLINE_FUZZ_LANE names: every active one where it is unset or empty.
    [[nodiscard]] std::expected<LaneSelection, std::string> environmentLanes(
        core::LiveEnvironment const& environment)
    {
        auto const name = environment.get("ISOLINE_FUZZ_LANE");
        if (!name || name->empty())
            return LaneSelection::Active;
        auto const lane = differential::laneNamed(*name);
        if (!lane)
            return std::unexpected { std::format(
                "ISOLINE_FUZZ_LANE names no lane: '{}'; it takes deterministic or production", *name) };
        return *lane == differential::Lane::Deterministic ? LaneSelection::Deterministic
                                                          : LaneSelection::Production;
    }
} // namespace

DifferentialEntry::DifferentialEntry(DifferentialTarget const& target,
                                     DifferentialSelection selection,
                                     std::optional<std::filesystem::path> lastInputPath,
                                     std::shared_ptr<execution::FaultHandler> faultHandler):
    _target { target },
    _selection { std::move(selection) },
    _lastInputPath { std::move(lastInputPath) },
    _faultHandler { std::move(faultHandler) }
{
}

std::expected<DifferentialEntry, std::string> DifferentialEntry::create(
    DifferentialTarget const& target, std::span<std::string_view const> rowFlags)
{
    auto faultHandler = std::shared_ptr<execution::FaultHandler> {};
    if (target.engines == EngineSet::WithGuardPages && differential::hasCompiledEngine())
    {
        // A target of guard-page code cannot run where the host's backend withholds it: a visible skip,
        // never a run that compares without the participants it exists for.
        if (!execution::hostRunsGuardPageCode())
        {
            std::println(stderr,
                         "{}: skipped, this host's backend withholds guard-page code (TargetRow::guardPages)",
                         target.name);
            // _Exit, not exit: nothing of the process is set up to tear down yet.
            std::_Exit(ExitSkipped);
        }
        faultHandler = differential::harnessFaultHandler();
    }
    auto const environment = core::LiveEnvironment {};
    auto lastInputPath = std::optional<std::filesystem::path> {};
    if (auto const path = environment.get("ISOLINE_FUZZ_LAST_INPUT"); path && !path->empty())
        lastInputPath = std::filesystem::path { *path };
    auto options = parseFuzzRowOptions(rowFlags);
    if (!options)
        return std::unexpected { options.error().message };
    auto const fromEnvironment = environmentLanes(environment);
    if (!fromEnvironment)
        return std::unexpected { fromEnvironment.error() };
    // The row's lane, or the environment's: both name one, or they agree.
    if (options->lanes == LaneSelection::Active)
        options->lanes = *fromEnvironment;
    else if (*fromEnvironment != LaneSelection::Active && *fromEnvironment != options->lanes)
        return std::unexpected { std::string {
            "-isoline_lane and ISOLINE_FUZZ_LANE name different lanes; give one, or the same in both" } };
    if (auto const available = checkParticipants(*options, thisParticipantHost(target.engines)); !available)
        return std::unexpected { available.error().message };
    auto selection = selectionFor(*options, target.engines);
    selection.form = target.form;
    if (selection.form == DifferentialForm::LinkedPair
        && std::ranges::contains(selection.modes, GeneratorMode::GarbageCollection))
        return std::unexpected { std::format(
            "{} generates no pairs of feature set gc: its modules import no host functions", target.name) };
    std::println(stderr,
                 "{}: comparing against the reference interpreter: {}",
                 target.name,
                 describeRowOptions(*options));
    return DifferentialEntry {
        target, std::move(selection), std::move(lastInputPath), std::move(faultHandler)
    };
}

std::expected<void, std::string> DifferentialEntry::run(std::span<std::byte const> input) const
{
    if (_lastInputPath)
    {
        auto file = std::ofstream { *_lastInputPath, std::ios::binary | std::ios::trunc };
        file.write(reinterpret_cast<char const*>(input.data()), static_cast<std::streamsize>(input.size()));
    }
    auto const outcome = runDifferential(input, _selection);
    if (!outcome)
        return std::unexpected { std::format(
            "{0}: DIVERGENCE: {1} differs from the reference interpreter in {2}\n"
            "  reference interpreter: {3}\n"
            "  {1}: {4}\n"
            "{0}: under libFuzzer, the \"Test unit written to\" line below names this input; {5} "
            "(docs/fuzzing.md, \"Triage\")\n",
            _target.name,
            outcome.error().participant,
            outcome.error().field,
            outcome.error().expected,
            outcome.error().actual,
            _target.triage) };
    return {};
}

} // namespace isoline::fuzz
