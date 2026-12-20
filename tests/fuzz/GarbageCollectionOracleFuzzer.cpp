// SPDX-License-Identifier: Apache-2.0
// isoline_garbage_collection_oracle_fuzzer: the reference × Wasmtime lane of P20 D17 under libFuzzer. It
// generates a GC module from each input (GeneratorMode::GarbageCollection, ModuleGenerator.hpp), its first
// ArgumentSeedBytes the argument seed as in the differential target, and calls each eligible export once on a
// fresh reference instance and on the Wasmtime ISOLINE_WASMTIME names (differential::compareWithOracle(), as
// GeneratedOracle.gcAgreesWithWasmtime does over seeded modules). A disagreement, or an unanswered call that
// is the harness's fault, is a finding. Without ISOLINE_WASMTIME it runs each module on the reference alone,
// and says so in its first line and in its final statistics: a run that compared nothing is no campaign hour.
#include <core/Environment.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <format>
#include <optional>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

#include "FuzzRowOptions.hpp"
#include "FuzzTargets.hpp"
#include "FuzzTools.hpp"
#include "FuzzerEntry.hpp"
#include "ModuleGenerator.hpp"
#include <Corpus.hpp>
#include <ProcessRunner.hpp>
#include <WasmtimeOracle.hpp>

namespace
{

/// How long Wasmtime may run one call: a generated call takes milliseconds.
constexpr auto WasmtimeTimeout = std::chrono::seconds { 2 };
/// How much more CPU time than WasmtimeTimeout its process may use before it is killed: its start and
/// Cranelift's compile.
constexpr auto WasmtimeGrace = std::chrono::seconds { 3 };
/// The wall time one Wasmtime process may take whatever CPU time it used: room for a starved process.
constexpr auto WasmtimeBackstop = std::chrono::seconds { 12 };

/// The most exports a generated GC module calls: its random functions and its GC functions.
constexpr auto MostCalledExports =
    isoline::fuzz::GeneratorLimits {}.maxFunctions + isoline::fuzz::GeneratorLimits {}.maxGcFunctions;

static_assert(WasmtimeBackstop >= WasmtimeTimeout + WasmtimeGrace,
              "the backstop must leave the first run's CPU budget room to act");
static_assert(
    WasmtimeBackstop * 2 /* the run and its one rerun (OracleRecovery::Rerun) */ * MostCalledExports
        < isoline::fuzz::fuzzToolRow(isoline::fuzz::FuzzTool::GarbageCollectionOracleFuzzer).libFuzzerTimeout,
    "every export's Wasmtime run, blocked and rerun, must be killed before libFuzzer's -timeout");

/// What every input runs with: set once, at initialization.
struct Configuration
{
    std::optional<isoline::differential::ProcessRunner> processes;
    std::optional<isoline::differential::ReusedModuleFile> files; ///< One file per process, however long.
    std::optional<isoline::differential::WasmtimeOracle> oracle;  ///< None without ISOLINE_WASMTIME.
    /// The reference alone on GC modules: what runs without Wasmtime.
    isoline::fuzz::DifferentialSelection referenceAlone;
    std::atomic<uint64_t> agreed { 0 };      ///< The calls compared that agreed.
    std::atomic<uint64_t> notCompared { 0 }; ///< The calls not compared: Isoline's or Wasmtime's limits.
};

auto configuration = Configuration {};

/// Prints what the oracle compared beside libFuzzer's final statistics: the campaign ledger counts a run's
/// hours toward the reference × Wasmtime pair only where it compared.
void printOracleStatistics()
{
    std::println(stderr, "stat::wasmtime_oracle_compared: {}", configuration.oracle ? "yes" : "no");
    std::println(stderr, "stat::wasmtime_oracle_agreed_calls: {}", configuration.agreed.load());
    std::println(stderr, "stat::wasmtime_oracle_uncompared_calls: {}", configuration.notCompared.load());
    if (configuration.oracle)
        std::println(stderr, "stat::wasmtime_oracle_reruns: {}", configuration.oracle->reruns());
}

std::expected<void, std::string> initialize(std::span<std::string_view const> /*rowFlags*/)
{
    using namespace isoline::fuzz;
    auto const options = FuzzRowOptions { .participants = { ParticipantName::Reference },
                                          .lanes = LaneSelection::Deterministic,
                                          .features = FeatureSetName::GarbageCollection };
    if (auto const available = checkParticipants(options, thisParticipantHost(EngineSet::Explicit));
        !available)
        return std::unexpected { available.error().message };
    configuration.referenceAlone = selectionFor(options, EngineSet::Explicit);
    auto const wasmtime = core::LiveEnvironment {}.get("ISOLINE_WASMTIME");
    if (wasmtime && !wasmtime->empty())
    {
        if (!std::filesystem::is_regular_file(*wasmtime))
            return std::unexpected { std::format("ISOLINE_WASMTIME={} names no file: the fetch failed",
                                                 *wasmtime) };
        auto const scratch =
            std::filesystem::temp_directory_path() / "isoline-garbage-collection-oracle-fuzzer";
        std::filesystem::create_directories(scratch);
        configuration.processes.emplace(
            scratch, isoline::differential::KillPolicy { .maxWallBackstop = WasmtimeBackstop });
        configuration.files.emplace(scratch / "modules");
        configuration.oracle.emplace(
            *wasmtime, *configuration.processes, *configuration.files, WasmtimeTimeout, WasmtimeGrace);
    }
    std::ignore = std::atexit(&printOracleStatistics);
    std::println(stderr,
                 "isoline_garbage_collection_oracle_fuzzer: GC modules, the reference interpreter against {}",
                 configuration.oracle ? "Wasmtime"
                                      : "nothing: ISOLINE_WASMTIME is not set, Wasmtime is not compared");
    return {};
}

std::expected<void, std::string> run(std::span<std::byte const> input)
{
    using namespace isoline::differential;
    if (!configuration.oracle)
    {
        if (auto const outcome = isoline::fuzz::runDifferential(input, configuration.referenceAlone);
            !outcome)
            return std::unexpected { std::format("isoline_garbage_collection_oracle_fuzzer: the reference "
                                                 "differs from itself in {}: {} against {}\n",
                                                 outcome.error().field,
                                                 outcome.error().expected,
                                                 outcome.error().actual) };
        return {};
    }
    auto const split = isoline::fuzz::splitDifferentialInput(input);
    auto const module = isoline::fuzz::generateModule(split.moduleEntropy,
                                                      isoline::fuzz::DifferentialGeneratorLimits,
                                                      isoline::fuzz::GeneratorMode::GarbageCollection);
    for (auto const& comparison: compareWithOracle(*configuration.oracle, module, seedBytes(split.seed)))
    {
        if (comparison.verdict == OracleVerdict::Disagrees)
            return std::unexpected { std::format("isoline_garbage_collection_oracle_fuzzer: DIVERGENCE: the "
                                                 "reference interpreter and Wasmtime disagree on export {} "
                                                 "(seed {}): {}\n",
                                                 comparison.exportName,
                                                 split.seed,
                                                 comparison.detail) };
        if (comparison.error
            && OracleErrorRows[std::to_underlying(*comparison.error)].fault == OracleFault::HarnessFault)
            return std::unexpected { std::format("isoline_garbage_collection_oracle_fuzzer: harness fault {} "
                                                 "on export {} (seed {}): {}\n",
                                                 OracleErrorRows[std::to_underlying(*comparison.error)].name,
                                                 comparison.exportName,
                                                 split.seed,
                                                 comparison.detail) };
        auto& counter =
            comparison.verdict == OracleVerdict::Agrees ? configuration.agreed : configuration.notCompared;
        counter.fetch_add(1, std::memory_order_relaxed);
    }
    return {};
}

} // namespace

isoline::fuzz::FuzzerEntry const isoline::fuzz::thisFuzzer {
    .tool = isoline::fuzz::FuzzTool::GarbageCollectionOracleFuzzer,
    .rowFlags = isoline::fuzz::RowFlagUse::Refused,
    .initialize = &initialize,
    .run = &run,
};
