// SPDX-License-Identifier: Apache-2.0
// isoline_differential_fuzzer: generates a module from each input (ModuleGenerator.hpp) and runs it on every
// engine of the build, in every active lane (FuzzTargets.hpp's DifferentialLanes) or the one a non-empty
// ISOLINE_FUZZ_LANE names (deterministic, production), and reports the first divergence as a finding. A
// finding's module is `isoline-fuzz-module <input> <directory>`.
#include <core/Environment.hpp>

#include <cstddef>
#include <expected>
#include <format>
#include <span>
#include <string>

#include "FuzzTargets.hpp"
#include "FuzzerEntry.hpp"
#include <Corpus.hpp>
#include <Observation.hpp>

namespace
{

/// The lanes every input runs in: set once, at initialization.
auto lanes = isoline::fuzz::LaneSelection::Active;

std::expected<void, std::string> initialize()
{
    auto const name = core::LiveEnvironment {}.get("ISOLINE_FUZZ_LANE");
    if (!name || name->empty())
        return {};
    auto const lane = isoline::differential::laneNamed(*name);
    if (!lane)
        return std::unexpected { std::format("ISOLINE_FUZZ_LANE names no lane: '{}'", *name) };
    lanes = *lane == isoline::differential::Lane::Deterministic ? isoline::fuzz::LaneSelection::Deterministic
                                                                : isoline::fuzz::LaneSelection::Production;
    return {};
}

std::expected<void, std::string> run(std::span<std::byte const> input)
{
    auto const outcome = isoline::fuzz::runDifferential(input, lanes);
    if (!outcome)
        return std::unexpected { std::format("divergence: {} in {}\n  expected {}\n  actual   {}\n",
                                             outcome.error().participant,
                                             outcome.error().field,
                                             outcome.error().expected,
                                             outcome.error().actual) };
    return {};
}

} // namespace

isoline::fuzz::FuzzerEntry const isoline::fuzz::thisFuzzer {
    .tool = isoline::fuzz::FuzzTool::DifferentialFuzzer,
    .initialize = &initialize,
    .run = &run,
};
