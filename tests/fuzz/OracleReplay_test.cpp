// SPDX-License-Identifier: Apache-2.0
#include <core/Environment.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <iterator>
#include <print>
#include <random>
#include <ranges>
#include <utility>
#include <vector>

#include "FuzzRowOptions.hpp"
#include "FuzzTargets.hpp"
#include "ModuleGenerator.hpp"
#include "Seeds.hpp"
#include <Corpus.hpp>
#include <DifferentialRunner.hpp>
#include <Observation.hpp>
#include <ProcessRunner.hpp>
#include <WasmtimeOracle.hpp>
#include <isoline/execution/testing/EnvironmentNumber.hpp>
#include <testing/ScratchDirectory.hpp>

using namespace isoline::differential;

// The generator's import-free modules (GeneratorMode::Oracle) against Wasmtime: the reference and the
// interpreter share their numeric kernels, so only the oracle catches a fault in those. Label oracle-nightly:
// the nightly differential run (differential-nightly.yml) runs it with ISOLINE_WASMTIME set; without it, it
// skips (exit status 4).

TEST_CASE("GeneratedOracle.agreesWithWasmtime", "[differential]")
{
    auto const wasmtime = core::LiveEnvironment {}.get("ISOLINE_WASMTIME");
    if (!wasmtime)
        SKIP("no ISOLINE_WASMTIME: run scripts/fetch-tools.py --tool wasmtime");
    if (wasmtime->empty() || !std::filesystem::is_regular_file(*wasmtime))
        FAIL(std::format("ISOLINE_WASMTIME={} names no file: the fetch failed", *wasmtime));
    auto const count =
        isoline::execution::testing::numberFromEnvironment("ISOLINE_FUZZ_ORACLE_MODULES", 1'000);
    auto const scratch = testing::ScratchDirectory { std::filesystem::current_path() / "generated-oracle" };
    auto runner = ProcessRunner { scratch.path() };
    auto files = DirectoryModuleFiles { scratch.path() / "modules" };
    auto const oracle = WasmtimeOracle { std::filesystem::path { *wasmtime }, runner, files };

    auto verdicts = std::array<uint64_t, OracleVerdictCount> {};
    auto faults = uint64_t { 0 };
    auto const modules = isoline::fuzz::generatedSeeds(static_cast<uint32_t>(count),
                                                       isoline::fuzz::GeneratorMode::Oracle,
                                                       isoline::fuzz::GeneratorLimits {});
    for (auto const index: std::views::iota(std::size_t { 0 }, modules.size()))
    {
        for (auto const& comparison: compareWithOracle(oracle, modules[index], seedBytes(index)))
        {
            ++verdicts[std::to_underlying(comparison.verdict)];
            if (comparison.verdict == OracleVerdict::Disagrees)
                UNSCOPED_INFO(
                    std::format("module {} {}: {}", index, comparison.exportName, comparison.detail));
            if (comparison.error
                && OracleErrorRows[std::to_underlying(*comparison.error)].fault == OracleFault::HarnessFault)
            {
                ++faults;
                UNSCOPED_INFO(std::format("module {} {}: harness fault {}",
                                          index,
                                          comparison.exportName,
                                          OracleErrorRows[std::to_underlying(*comparison.error)].name));
            }
        }
    }
    std::println("{} generated modules: {} calls agree, {} disagree, {} not compared, {} harness faults",
                 modules.size(),
                 verdicts[std::to_underlying(OracleVerdict::Agrees)],
                 verdicts[std::to_underlying(OracleVerdict::Disagrees)],
                 verdicts[std::to_underlying(OracleVerdict::NotCompared)],
                 faults);
    CHECK(verdicts[std::to_underlying(OracleVerdict::Disagrees)] == 0);
    CHECK(faults == 0);
    // A generator that stops making modules the oracle can run fails: most modules have an agreed call.
    CHECK(verdicts[std::to_underlying(OracleVerdict::Agrees)] >= modules.size() / 2);
}

namespace
{

/// A GC fuzz lane's selection: every participant whose row runs GC and runs here (fuzz::ParticipantNames),
/// in every active lane, with @p collector (Stress: the stress lane).
isoline::fuzz::DifferentialSelection gcLaneSelection(ParticipantCollector collector)
{
    using namespace isoline::fuzz;
    auto const host = thisParticipantHost(EngineSet::Explicit);
    auto options = FuzzRowOptions { .participants = {},
                                    .lanes = LaneSelection::Active,
                                    .features = FeatureSetName::GarbageCollection,
                                    .collector = collector };
    for (auto const& row: ParticipantNames)
    {
        auto alone = options;
        alone.participants = { row.name };
        if (checkParticipants(alone, host))
            options.participants.push_back(row.name);
    }
    return selectionFor(options, EngineSet::Explicit);
}

} // namespace

// The GC lanes (P20 Tasks 14 and 17) over the generator's GeneratorMode::GarbageCollection modules. Against
// Wasmtime: each eligible export called once on a fresh reference instance and on Wasmtime, results (an i32
// that folds every value the GC statements read, or a reference's hierarchy and nullness) and traps compared.
// Against the reference: the fuzz lane of every participant that runs GC (the fast interpreter on every
// dispatch), on the copying collector and on the stress lane, in every active lane, from the same entropy and
// seed.
// Label oracle-nightly, as GeneratedOracle.agreesWithWasmtime. ISOLINE_FUZZ_ORACLE_MODULES modules (200 by
// default), or with ISOLINE_FUZZ_ORACLE_SECONDS a smoke run of that long from seed ISOLINE_FUZZ_ORACLE_FIRST.
TEST_CASE("GeneratedOracle.gcAgreesWithWasmtime", "[differential]")
{
    auto const wasmtime = core::LiveEnvironment {}.get("ISOLINE_WASMTIME");
    if (!wasmtime)
        SKIP("no ISOLINE_WASMTIME: run scripts/fetch-tools.py --tool wasmtime");
    if (wasmtime->empty() || !std::filesystem::is_regular_file(*wasmtime))
        FAIL(std::format("ISOLINE_WASMTIME={} names no file: the fetch failed", *wasmtime));
    auto const count = isoline::execution::testing::numberFromEnvironment("ISOLINE_FUZZ_ORACLE_MODULES", 200);
    auto const seconds = isoline::execution::testing::numberFromEnvironment("ISOLINE_FUZZ_ORACLE_SECONDS", 0);
    auto const first = isoline::execution::testing::numberFromEnvironment("ISOLINE_FUZZ_ORACLE_FIRST", 0);
    auto const scratch =
        testing::ScratchDirectory { std::filesystem::current_path() / "generated-oracle-gc" };
    auto runner = ProcessRunner { scratch.path() };
    auto files = ReusedModuleFile { scratch.path() };
    auto const oracle = WasmtimeOracle { std::filesystem::path { *wasmtime }, runner, files };

    auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds { seconds };
    auto const isDone = [&](uint64_t index) {
        return seconds == 0 ? index >= count : std::chrono::steady_clock::now() >= deadline;
    };
    auto verdicts = std::array<uint64_t, OracleVerdictCount> {};
    auto faults = uint64_t { 0 };
    auto modules = uint64_t { 0 };
    auto const lanes = std::to_array(
        { gcLaneSelection(ParticipantCollector::Copying), gcLaneSelection(ParticipantCollector::Stress) });
    auto laneVerdicts = std::array<uint64_t, std::to_underlying(Verdict::Finding) + 1> {};
    for (auto index = uint64_t { first }; !isDone(index - first); ++index)
    {
        // 2 KiB of entropy per module, from a generator seeded by its index.
        auto bits = std::mt19937_64 { index };
        auto entropy = std::vector<std::byte>(2'048);
        for (auto& byte: entropy)
            byte = static_cast<std::byte>(bits() & 0xFFU);
        auto const module = isoline::fuzz::generateModule(
            entropy, isoline::fuzz::GeneratorLimits {}, isoline::fuzz::GeneratorMode::GarbageCollection);
        ++modules;
        auto input = std::vector<std::byte>(isoline::fuzz::ArgumentSeedBytes);
        std::ranges::copy(seedBytes(index), input.begin());
        std::ranges::copy(entropy, std::back_inserter(input));
        for (auto const& lane: lanes)
        {
            auto const compared = isoline::fuzz::runDifferential(input, lane);
            ++laneVerdicts[std::to_underlying(verdictOf(compared))];
            if (!compared)
                UNSCOPED_INFO(std::format("seed {}: {} differs in {}: expected {}, actual {}",
                                          index,
                                          compared.error().participant,
                                          compared.error().field,
                                          compared.error().expected,
                                          compared.error().actual));
        }
        for (auto const& comparison: compareWithOracle(oracle, module, seedBytes(index)))
        {
            ++verdicts[std::to_underlying(comparison.verdict)];
            if (comparison.verdict == OracleVerdict::Disagrees)
                UNSCOPED_INFO(std::format("seed {} {}: {}", index, comparison.exportName, comparison.detail));
            if (comparison.error
                && OracleErrorRows[std::to_underlying(*comparison.error)].fault == OracleFault::HarnessFault)
            {
                ++faults;
                UNSCOPED_INFO(std::format("seed {} {}: harness fault {}: {}",
                                          index,
                                          comparison.exportName,
                                          OracleErrorRows[std::to_underlying(*comparison.error)].name,
                                          comparison.detail));
            }
        }
    }
    std::println("{} GC modules: {} calls agree, {} disagree, {} not compared, {} harness faults",
                 modules,
                 verdicts[std::to_underlying(OracleVerdict::Agrees)],
                 verdicts[std::to_underlying(OracleVerdict::Disagrees)],
                 verdicts[std::to_underlying(OracleVerdict::NotCompared)],
                 faults);
    std::println("GC lanes ({} and {} participants): {} runs agree, {} inconclusive, {} findings",
                 lanes[0].participants(Lane::Deterministic).size(),
                 lanes[1].participants(Lane::Deterministic).size(),
                 laneVerdicts[std::to_underlying(Verdict::Agree)],
                 laneVerdicts[std::to_underlying(Verdict::Inconclusive)],
                 laneVerdicts[std::to_underlying(Verdict::Finding)]);
    CHECK(laneVerdicts[std::to_underlying(Verdict::Finding)] == 0);
    CHECK(laneVerdicts[std::to_underlying(Verdict::Inconclusive)] == 0);
    CHECK(verdicts[std::to_underlying(OracleVerdict::Disagrees)] == 0);
    CHECK(faults == 0);
    CHECK(verdicts[std::to_underlying(OracleVerdict::Agrees)] >= modules / 2);
}
