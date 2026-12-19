// SPDX-License-Identifier: Apache-2.0
// isoline_differential_fuzzer: generates a module from each input (ModuleGenerator.hpp) and runs it on every
// engine of the build for the lane, the compiled one included where the host runs it, in every active lane
// (FuzzTargets.hpp's DifferentialLanes) or the one a non-empty ISOLINE_FUZZ_LANE names (deterministic,
// production), and reports the first divergence as a finding: a Finding. A NanPayload or Inconclusive verdict
// passes. A finding's module is `isoline-fuzz-module <input> <directory>`.
//
// A row of the fuzz-target table (tests/fuzz/targets.txt) narrows that with its flags (FuzzRowOptions.hpp):
// -isoline_participants= the engines compared with the reference, -isoline_lane= the lane (which
// ISOLINE_FUZZ_LANE must then agree with, when set), -isoline_features= what the modules are generated from.
// A participant this build or host cannot run refuses the run at initialization.
//
// Built with ISOLINE_FUZZ_GUARD_PAGES (isoline_differential_guard_fuzzer, only without sanitizers), it runs
// FuzzTargets.hpp's EngineSet::WithGuardPages instead: the compiled engine on guard pages beside the others,
// on modules whose accesses are biased to the edges, under the process's fault handler, which it installs at
// initialization and holds. libFuzzer then runs with -handle_segv=0 -handle_bus=0, so that Isoline's handler
// takes the guest's faults and chains every other to the default action: a crash libFuzzer reports. A
// finding's module is `isoline-fuzz-module <input> <directory> <lane> guard-pages`.
#include <core/Environment.hpp>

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

#include "FuzzRowOptions.hpp"
#include "FuzzTargets.hpp"
#include "FuzzerEntry.hpp"
#include <Corpus.hpp>
#include <DifferentialRunner.hpp>
#include <Observation.hpp>
#include <isoline/execution/CompiledExecutor.hpp>
#include <isoline/execution/FaultHandler.hpp>

namespace
{

/// What every input runs: set once, at initialization, from the row's flags and the environment.
auto selection = isoline::fuzz::DifferentialSelection {};

/// The engines every input runs on: this build's.
#ifdef ISOLINE_FUZZ_GUARD_PAGES
constexpr auto Engines = isoline::fuzz::EngineSet::WithGuardPages;
#else
constexpr auto Engines = isoline::fuzz::EngineSet::Explicit;
#endif

/// The process's fault handler, held from initialization on in a guard-page build, so that the inputs do not
/// install and uninstall it each; none otherwise.
auto faultHandler = std::shared_ptr<isoline::execution::FaultHandler> {};

/// Where each input is written before it runs, when ISOLINE_FUZZ_LAST_INPUT names a file: what a guard-page
/// lane leaves of the input that killed it, since libFuzzer, run with -handle_segv=0 -handle_bus=0, writes no
/// crash file for a fault Isoline's handler chains to the default action.
auto lastInputPath = std::optional<std::filesystem::path> {};

/// The lanes ISOLINE_FUZZ_LANE names, Active when it is unset or empty.
[[nodiscard]] std::expected<isoline::fuzz::LaneSelection, std::string> environmentLanes(
    core::LiveEnvironment const& environment)
{
    auto const name = environment.get("ISOLINE_FUZZ_LANE");
    if (!name || name->empty())
        return isoline::fuzz::LaneSelection::Active;
    auto const lane = isoline::differential::laneNamed(*name);
    if (!lane)
        return std::unexpected { std::format(
            "ISOLINE_FUZZ_LANE names no lane: '{}'; it takes deterministic or production", *name) };
    return *lane == isoline::differential::Lane::Deterministic ? isoline::fuzz::LaneSelection::Deterministic
                                                               : isoline::fuzz::LaneSelection::Production;
}

std::expected<void, std::string> initialize(std::span<std::string_view const> rowFlags)
{
    if constexpr (Engines == isoline::fuzz::EngineSet::WithGuardPages)
        if (isoline::differential::hasCompiledEngine())
        {
            // A target of guard-page code cannot run where the host's backend withholds it: a visible skip,
            // never a run that compares without the participants it exists for.
            if (!isoline::execution::hostRunsGuardPageCode())
            {
                std::println(stderr,
                             "isoline_differential_guard_fuzzer: skipped, this host's backend withholds "
                             "guard-page code (TargetRow::guardPages)");
                // _Exit, not exit: nothing of the process is set up to tear down yet.
                std::_Exit(isoline::fuzz::ExitSkipped);
            }
            faultHandler = isoline::differential::harnessFaultHandler();
        }
    auto const environment = core::LiveEnvironment {};
    if (auto const path = environment.get("ISOLINE_FUZZ_LAST_INPUT"); path && !path->empty())
        lastInputPath = std::filesystem::path { *path };
    auto options = isoline::fuzz::parseFuzzRowOptions(rowFlags);
    if (!options)
        return std::unexpected { options.error().message };
    auto const fromEnvironment = environmentLanes(environment);
    if (!fromEnvironment)
        return std::unexpected { fromEnvironment.error() };
    // The row's lane, or the environment's: both name one, or they agree.
    if (options->lanes == isoline::fuzz::LaneSelection::Active)
        options->lanes = *fromEnvironment;
    else if (*fromEnvironment != isoline::fuzz::LaneSelection::Active && *fromEnvironment != options->lanes)
        return std::unexpected { std::string {
            "-isoline_lane and ISOLINE_FUZZ_LANE name different lanes; give one, or the same in both" } };
    if (auto const available =
            isoline::fuzz::checkParticipants(*options, isoline::fuzz::thisParticipantHost(Engines));
        !available)
        return std::unexpected { available.error().message };
    selection = isoline::fuzz::selectionFor(*options, Engines);
    std::println(stderr,
                 "isoline_differential_fuzzer: comparing against the reference interpreter: {}",
                 isoline::fuzz::describeRowOptions(*options));
    return {};
}

std::expected<void, std::string> run(std::span<std::byte const> input)
{
    if (lastInputPath)
    {
        auto file = std::ofstream { *lastInputPath, std::ios::binary | std::ios::trunc };
        file.write(reinterpret_cast<char const*>(input.data()), static_cast<std::streamsize>(input.size()));
    }
    auto const outcome = isoline::fuzz::runDifferential(input, selection);
    if (!outcome)
        return std::unexpected { std::format(
            "isoline_differential_fuzzer: DIVERGENCE: {} differs from the reference interpreter in {}\n"
            "  reference interpreter: {}\n"
            "  {}: {}\n"
            "isoline_differential_fuzzer: under libFuzzer, the \"Test unit written to\" line below names "
            "this input; `isoline-fuzz-module "
            "<that file> tests/differential/regressions` writes its module (docs/fuzzing.md, \"Triage\")\n",
            outcome.error().participant,
            outcome.error().field,
            outcome.error().expected,
            outcome.error().participant,
            outcome.error().actual) };
    return {};
}

} // namespace

isoline::fuzz::FuzzerEntry const isoline::fuzz::thisFuzzer {
    .tool = isoline::fuzz::FuzzTool::DifferentialFuzzer,
    .rowFlags = isoline::fuzz::RowFlagUse::Read,
    .initialize = &initialize,
    .run = &run,
};
