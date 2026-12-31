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
#include <cstddef>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "DifferentialEntry.hpp"
#include "FuzzTargets.hpp"
#include "FuzzTools.hpp"
#include "FuzzerEntry.hpp"

namespace
{

#ifdef ISOLINE_FUZZ_GUARD_PAGES
constexpr auto Name = std::string_view { "isoline_differential_guard_fuzzer" };
constexpr auto Engines = isoline::fuzz::EngineSet::WithGuardPages;
#else
constexpr auto Name = std::string_view { "isoline_differential_fuzzer" };
constexpr auto Engines = isoline::fuzz::EngineSet::Explicit;
#endif

constexpr auto Target = isoline::fuzz::DifferentialTarget {
    .name = Name,
    .engines = Engines,
    .form = isoline::fuzz::DifferentialForm::LoneModule,
    .triage = "`isoline-fuzz-module <that file> tests/differential/regressions` writes its module",
};

/// The entry, created by initialize() before the first input.
auto entry = std::optional<isoline::fuzz::DifferentialEntry> {};

std::expected<void, std::string> initialize(std::span<std::string_view const> rowFlags)
{
    auto created = isoline::fuzz::DifferentialEntry::create(Target, rowFlags);
    if (!created)
        return std::unexpected { created.error() };
    entry.emplace(std::move(*created));
    return {};
}

std::expected<void, std::string> run(std::span<std::byte const> input)
{
    return entry->run(input);
}

} // namespace

isoline::fuzz::FuzzerEntry const isoline::fuzz::thisFuzzer {
    .tool = isoline::fuzz::FuzzTool::DifferentialFuzzer,
    .rowFlags = isoline::fuzz::RowFlagUse::Read,
    .initialize = &initialize,
    .run = &run,
};
