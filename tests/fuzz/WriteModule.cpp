// SPDX-License-Identifier: Apache-2.0
// isoline-fuzz-module <input> <directory> [deterministic|production [explicit|guard-pages]]
//
// Writes the module a differential fuzzer input generates in the lane (lane 1 unless one is named: each lane
// generates with its own NaN policy and modes, FuzzTargets.hpp's DifferentialLanes) for the engine set (the
// explicit one unless one is named: the guard-page set biases its accesses to the edges, EngineSets) as
// <directory>/<seed>.wasm, and its lane and NaN policy as <directory>/<seed>.policy, where <seed> is the
// input's argument seed: the form of tests/differential/regressions/, which isoline-differential-replay and
// CorpusReplay.everyRegressionAgrees replay with that seed. Prints the path written. Never overwrites a file.
// Exits with 0, or 2 on a usage or file error, or when the file exists. -h and --help print its usage
// (FuzzTools.hpp).
#include <core/platform/NativeFileSystem.hpp>

#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <print>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "FuzzTargets.hpp"
#include "FuzzTools.hpp"
#include "ModuleGenerator.hpp"
#include <Corpus.hpp>

namespace
{

constexpr auto ExitWritten = 0;
using isoline::fuzz::ExitUsage;

} // namespace

int main(int argc, char const* argv[])
{
    auto const parsed = isoline::fuzz::parseToolCommandLine(isoline::fuzz::FuzzTool::ModuleWriter,
                                                            isoline::fuzz::argumentsOf(argc, argv));
    if (!parsed)
        return isoline::fuzz::reportEarlyExit(parsed.error());
    auto const& arguments = *parsed;
    auto const lane = arguments.size() >= 3 ? isoline::differential::laneNamed(arguments[2])
                                            : std::optional { isoline::differential::Lane::Deterministic };
    if (!lane)
    {
        std::println(stderr, "isoline-fuzz-module: '{}' names no lane", arguments[2]);
        return ExitUsage;
    }
    auto const engines = arguments.size() == 4 ? isoline::fuzz::engineSetNamed(arguments[3])
                                               : std::optional { isoline::fuzz::EngineSet::Explicit };
    if (!engines)
    {
        std::println(stderr, "isoline-fuzz-module: '{}' names no engine set", arguments[3]);
        return ExitUsage;
    }
    auto const text = core::platform::NativeFileSystem::instance().readFile(arguments[0]);
    if (!text)
    {
        std::println(stderr, "isoline-fuzz-module: cannot read '{}'", arguments[0]);
        return ExitUsage;
    }
    auto const characters = std::as_bytes(std::span { *text });
    auto const input = std::vector<std::byte> { characters.begin(), characters.end() };
    auto const split = isoline::fuzz::splitDifferentialInput(input);
    auto const& row = isoline::fuzz::DifferentialLanes[std::to_underlying(*lane)];
    auto const module = isoline::fuzz::differentialModule(split, row, *engines);
    auto const path = std::filesystem::path { arguments[1] } / std::format("{}.wasm", split.seed);
    auto const policyPath = isoline::differential::policyPathOf(path);
    if (std::filesystem::exists(path) || std::filesystem::exists(policyPath))
    {
        std::println(
            stderr, "isoline-fuzz-module: '{}' exists already; it is not overwritten", path.string());
        return ExitUsage;
    }
    auto output = std::ofstream { path, std::ios::binary };
    output.write(reinterpret_cast<char const*>(module.data()), static_cast<std::streamsize>(module.size()));
    if (!output)
    {
        std::println(stderr, "isoline-fuzz-module: cannot write '{}'", path.string());
        return ExitUsage;
    }
    // The lane and the NaN policy it generated with, which every replay compares the module by.
    auto const policy = isoline::differential::describe(isoline::differential::RegressionPolicy {
        .lane = *lane,
        .nans = row.nans == isoline::fuzz::NanPolicy::Canonicalize
                    ? isoline::differential::ModuleNans::Canonical
                    : isoline::differential::ModuleNans::Arbitrary });
    auto policyOutput = std::ofstream { policyPath, std::ios::binary };
    policyOutput << policy;
    if (!policyOutput)
    {
        std::println(stderr, "isoline-fuzz-module: cannot write '{}'", policyPath.string());
        return ExitUsage;
    }
    std::println("{}", path.string());
    return ExitWritten;
}
