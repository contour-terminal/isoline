// SPDX-License-Identifier: Apache-2.0
// isoline_differential_fuzzer: generates a module from each input (ModuleGenerator.hpp) and runs it on every
// engine of the build for the lane, the compiled one included where the host runs it, in every active lane
// (FuzzTargets.hpp's DifferentialLanes) or the one a non-empty ISOLINE_FUZZ_LANE names (deterministic,
// production), and reports the first divergence as a finding: a Finding. A NanPayload or Inconclusive verdict
// passes. A finding's module is `isoline-fuzz-module <input> <directory>`.
#include <core/Environment.hpp>

#include <cstddef>
#include <cstdio>
#include <expected>
#include <format>
#include <print>
#include <span>
#include <string>
#include <string_view>

#include "FuzzTargets.hpp"
#include "FuzzerEntry.hpp"
#include <Corpus.hpp>
#include <Observation.hpp>

namespace
{

/// The lanes every input runs in: set once, at initialization.
auto lanes = isoline::fuzz::LaneSelection::Active;

/// What the run compares, for its first line.
[[nodiscard]] std::string_view lanesCompared(isoline::fuzz::LaneSelection selection)
{
    switch (selection)
    {
        case isoline::fuzz::LaneSelection::Active:
            return "every active lane (deterministic and production)";
        case isoline::fuzz::LaneSelection::Deterministic:
            return "the deterministic lane alone (ISOLINE_FUZZ_LANE)";
        case isoline::fuzz::LaneSelection::Production: return "the production lane alone (ISOLINE_FUZZ_LANE)";
    }
    return "an unknown lane selection";
}

std::expected<void, std::string> initialize()
{
    auto const name = core::LiveEnvironment {}.get("ISOLINE_FUZZ_LANE");
    if (name && !name->empty())
    {
        auto const lane = isoline::differential::laneNamed(*name);
        if (!lane)
            return std::unexpected { std::format(
                "ISOLINE_FUZZ_LANE names no lane: '{}'; it takes deterministic or production", *name) };
        lanes = *lane == isoline::differential::Lane::Deterministic
                    ? isoline::fuzz::LaneSelection::Deterministic
                    : isoline::fuzz::LaneSelection::Production;
    }
    std::println(
        stderr,
        "isoline_differential_fuzzer: comparing every engine against the reference interpreter in {}",
        lanesCompared(lanes));
    return {};
}

std::expected<void, std::string> run(std::span<std::byte const> input)
{
    auto const outcome = isoline::fuzz::runDifferential(input, lanes);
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
    .initialize = &initialize,
    .run = &run,
};
