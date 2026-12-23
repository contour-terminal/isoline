// SPDX-License-Identifier: Apache-2.0
#include <core/Environment.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <numeric>
#include <optional>
#include <print>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

#include "Corpus.hpp"
#include "DifferentialRunner.hpp"
#include "Observation.hpp"
#include "ProcessRunner.hpp"
#include "WasmtimeOracle.hpp"
#include "testing/RecordedRunner.hpp"
#include "testing/ScratchDirectory.hpp"
#include <isoline/execution/testing/EnvironmentNumber.hpp>
#include <isoline/numerics/Float.hpp>
#include <isoline/reference/ReferenceInterpreter.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/ModuleCode.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

using namespace isoline;
using namespace isoline::differential;

namespace
{

/// What a replay of the generated corpus must reach, per module of a shard, so that a generator or a loader
/// that quietly stops producing comparable modules fails the replay. Measured on the 10'000-module corpus of
/// scripts/make-differential-corpus.py (wasm-tools 1.263.0) in 8 shards: every module compared, 7.8 to 8.7
/// export calls per module.
constexpr auto MinComparedShare = 0.95;
constexpr auto MinCallsPerModule = 6.0;

/// What each shard of a pull request's replay (ISOLINE_DIFFERENTIAL_SHARDS 24, ISOLINE_DIFFERENTIAL_SAMPLE 8)
/// gets Wasmtime to agree on, pinned: the corpus, its sample and Wasmtime are pinned, so a shard's agreements
/// are the same on every run (measured with clang-release on 2026-11-29: 1'655 over 1'250 sampled modules,
/// the same counts as Task 18's first measurement). A regression of the compiled engine, the harness or the
/// generator lowers them.
constexpr auto PinnedShards = uint64_t { 24 };
constexpr auto PinnedSample = uint64_t { 8 };
constexpr auto PinnedAgrees = std::to_array<uint64_t>(
    { 103, 89, 72, 38, 60, 73, 66, 77, 65, 43, 98, 64, 68, 71, 70, 44, 54, 78, 56, 80, 40, 85, 74, 87 });
static_assert(PinnedAgrees.size() == PinnedShards);

/// The agreements per sampled module over the whole pinned replay (1'655 over 1'250): what a replay of
/// another shape (the nightly run's sample of 1) is checked against, over all its shards.
constexpr auto PinnedAgreesPerSampledModule = 1'655.0 / 1'250.0;

/// How far one shard may fall below its pin: a quarter, so that a shard whose agreements halve fails.
constexpr auto ShardTolerance = 0.25;

/// How far the sum over every shard may fall below the pins' (or the pinned rate's): a twentieth, so that a
/// drop of 15 % spread over every shard, which no single shard's tolerance sees, fails.
constexpr auto TotalTolerance = 0.05;

/// The fewest agreements @p shard of @p shards at @p sample may reach: its pin, less ShardTolerance; none for
/// a replay of another shape, which only the total checks.
[[nodiscard]] std::optional<double> minAgreesOf(uint64_t shard, uint64_t shards, uint64_t sample) noexcept
{
    if (shards != PinnedShards || sample != PinnedSample || shard >= PinnedAgrees.size())
        return std::nullopt;
    return static_cast<double>(PinnedAgrees[shard]) * (1.0 - ShardTolerance);
}

/// The fewest agreements every shard together may reach, of @p sampled modules: the pins' sum less
/// TotalTolerance when the replay has the pinned shape, else the pinned rate's.
[[nodiscard]] double minTotalAgreesOf(uint64_t shards, uint64_t sample, uint64_t sampled) noexcept
{
    auto const expected =
        shards == PinnedShards && sample == PinnedSample
            ? static_cast<double>(std::accumulate(PinnedAgrees.begin(), PinnedAgrees.end(), uint64_t { 0 }))
            : PinnedAgreesPerSampledModule * static_cast<double>(sampled);
    return expected * (1.0 - TotalTolerance);
}

/// Where each shard records what Wasmtime agreed on, for isoline_differential_corpus.total
/// (CorpusReplay.everyShardTogetherAgrees): ISOLINE_DIFFERENTIAL_AGREES, which CMake sets; none outside
/// ctest.
[[nodiscard]] std::optional<std::filesystem::path> agreesDirectory()
{
    if (auto const directory = core::LiveEnvironment {}.get("ISOLINE_DIFFERENTIAL_AGREES");
        directory && !directory->empty())
        return std::filesystem::path { *directory };
    return std::nullopt;
}

/// The file @p shard of @p shards records its agreements in.
[[nodiscard]] std::filesystem::path agreesFileOf(std::filesystem::path const& directory,
                                                 uint64_t shard,
                                                 uint64_t shards)
{
    return directory / std::format("{}-of-{}.txt", shard, shards);
}

/// The corpus directory: ISOLINE_DIFFERENTIAL_CORPUS, or out/corpus/differential in the source tree, where
/// scripts/make-differential-corpus.py writes it.
[[nodiscard]] std::filesystem::path corpusDirectory()
{
    if (auto const directory = core::LiveEnvironment {}.get("ISOLINE_DIFFERENTIAL_CORPUS"))
        return *directory;
    return std::filesystem::path { ISOLINE_SOURCE_DIR } / "out" / "corpus" / "differential";
}

using testing::ScratchDirectory;

void writeFile(std::filesystem::path const& path, std::span<std::byte const> bytes)
{
    auto stream = std::ofstream { path, std::ios::binary | std::ios::trunc };
    stream.write(reinterpret_cast<char const*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    REQUIRE(stream.good());
}

[[nodiscard]] std::vector<std::byte> compiled(std::string_view text)
{
    auto module = text::compileText(text, text::TextLimits {});
    REQUIRE(module.has_value());
    return std::move(*module);
}

} // namespace

TEST_CASE("CorpusReplay.countsWhatItCannotCompare")
{
    // A module it compares, one that does not decode, and one whose import the recording host cannot bind.
    auto const scratch = ScratchDirectory { std::filesystem::current_path() / "corpus-replay-count" };
    writeFile(scratch.path() / "0.wasm",
              compiled(R"((module (func (export "f") (param i32) (result i32) (local.get 0))))"));
    auto const garbage = std::vector<std::byte> { std::byte { 0 }, std::byte { 'a' }, std::byte { 's' } };
    writeFile(scratch.path() / "1.wasm", garbage);
    writeFile(scratch.path() / "2.wasm",
              compiled(R"((module (type $t (func)) (import "env" "f" (func (param (ref null $t))))))"));
    auto const modules = corpusModules(scratch.path(), ModuleNans::Arbitrary);
    REQUIRE(modules.size() == 3);
    auto const tally = replayCorpus(modules, ReplayScope {}, nullptr);
    INFO(describe(tally));
    CHECK(tally.modules[std::to_underlying(Applicability::Compared)] == 1);
    CHECK(tally.modules[std::to_underlying(Applicability::Invalid)] == 1);
    CHECK(tally.modules[std::to_underlying(Applicability::UnsupportedImport)] == 1);
    CHECK(tally.calls == DifferentialRunner::CallRounds);
    CHECK(tally.sampled == 1);
    CHECK(tally.divergences.empty());
}

TEST_CASE("CorpusReplay.countsWhatWasmtimeRefusesOrRejects")
{
    // One module whose export returns: Wasmtime answering with a limit of its own is counted beside
    // Isoline's results, and is no failure; answering with an option it does not know is a harness fault.
    auto const scratch = ScratchDirectory { std::filesystem::current_path() / "corpus-replay-oracle" };
    writeFile(scratch.path() / "0.wasm",
              compiled(R"((module (func (export "f") (param i32) (result i32) (local.get 0))))"));
    auto const modules = corpusModules(scratch.path(), ModuleNans::Arbitrary);
    REQUIRE(modules.size() == 1);
    auto files = testing::NamedModuleFiles {};

    auto refusing = testing::RecordedRunner { ProcessResult {
        .exitCode = 1,
        .standardOutput = {},
        .standardError = "Error: out of memory (failed to allocate 8 bytes)\n" } };
    auto const refusingOracle = WasmtimeOracle { "/tools/wasmtime", refusing, files };
    auto const refused = replayCorpus(modules, ReplayScope {}, &refusingOracle);
    INFO(describe(refused));
    CHECK(refused.oracleErrors[std::to_underlying(OracleErrorKind::Refused)] == 1);
    CHECK(refused.refusedWhileIsolineReturned == 1);
    CHECK(refused.harnessFaults() == 0);
    CHECK(refused.divergences.empty());
    CHECK(describe(refused).contains("refused while Isoline returned results 1"));

    auto rejecting = testing::RecordedRunner { ProcessResult {
        .exitCode = 2,
        .standardOutput = {},
        .standardError = "error: unexpected argument '--frobnicate' found\n" } };
    auto const rejectingOracle = WasmtimeOracle { "/tools/wasmtime", rejecting, files };
    auto const rejected = replayCorpus(modules, ReplayScope {}, &rejectingOracle);
    INFO(describe(rejected));
    CHECK(rejected.oracleErrors[std::to_underlying(OracleErrorKind::Rejected)] == 1);
    CHECK(rejected.harnessFaults() == 1);
    CHECK(rejected.divergences.size() == 1);
}

TEST_CASE("CorpusReplay.shardsCoverTheCorpusOnce")
{
    auto modules = std::vector<CorpusModule> {};
    for (auto const seed: std::views::iota(uint64_t { 0 }, uint64_t { 10 }))
        modules.push_back(CorpusModule {
            .path = std::format("{}.wasm", seed), .seed = seed, .nans = ModuleNans::Arbitrary });
    for (auto const shards: { std::size_t { 1 }, std::size_t { 3 }, std::size_t { 10 }, std::size_t { 16 } })
    {
        auto seen = std::vector<uint64_t> {};
        for (auto const shard: std::views::iota(std::size_t { 0 }, shards))
        {
            for (auto const& module: shardOf(modules, shard, shards))
                seen.push_back(module.seed);
        }
        CHECK(seen == std::vector<uint64_t> { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9 });
    }
}

TEST_CASE("CorpusReplay.samplesAFixedEighth")
{
    auto const scope = ReplayScope { .sample = 8 };
    CHECK(isSampled(0, scope));
    CHECK_FALSE(isSampled(1, scope));
    CHECK(isSampled(16, scope));
    CHECK(isSampled(7, ReplayScope { .sample = 1 }));
}

TEST_CASE("CorpusReplay.everyRegressionAgrees")
{
    // Every module a divergence was once found in, kept as tests/differential/regressions/<seed>.wasm, each
    // replayed by its <seed>.policy: a module lane 2 found canonicalized compares exactly.
    auto const modules = regressionModules(std::filesystem::path { ISOLINE_SOURCE_DIR } / "tests"
                                           / "differential" / "regressions");
    if (!modules)
        UNSCOPED_INFO(modules.error());
    REQUIRE(modules.has_value());
    CHECK_FALSE(modules->empty());
    auto const tally = replayCorpus(*modules, ReplayScope {}, nullptr);
    for (auto const& divergence: tally.divergences)
        UNSCOPED_INFO(divergence);
    CHECK(tally.divergences.empty());
    CHECK(tally.modules[std::to_underlying(Applicability::Invalid)] == 0);
}

TEST_CASE("CorpusReplay.debugCodeAgreesOnEveryRegression")
{
    // Every module a divergence was once found in, kept as tests/differential/regressions/<seed>.wasm, each
    // replayed by its <seed>.policy: a module lane 2 found canonicalized compares exactly.
    auto const modules = regressionModules(std::filesystem::path { ISOLINE_SOURCE_DIR } / "tests"
                                           / "differential" / "regressions");
    if (!modules)
        UNSCOPED_INFO(modules.error());
    REQUIRE(modules.has_value());
    CHECK_FALSE(modules->empty());
    auto const tally = replayCorpus(*modules, ReplayScope {}, nullptr, &debugCodeParticipants);
    for (auto const& divergence: tally.divergences)
        UNSCOPED_INFO(divergence);
    CHECK(tally.divergences.empty());
    CHECK(tally.modules[std::to_underlying(Applicability::Invalid)] == 0);
}

namespace
{

/// A change a planted bug makes to a result.
using ResultBug = void (*)(runtime::Value& result);

/// The reference, and the reference with each result of each call changed by @p Bug after it: a participant
/// with a planted bug.
/// @param name The planted participant's name, a literal: Participant::name views it.
template <ResultBug Bug>
[[nodiscard]] std::vector<Participant> withPlantedBug(std::string_view name)
{
    auto planted = referenceParticipant();
    planted.name = name;
    planted.makeExecutor =
        [](runtime::StoreLimits const& /*limits*/) -> std::unique_ptr<runtime::ICodeExecutor> {
        class PlantedBug final: public runtime::ICodeExecutor
        {
          public:
            [[nodiscard]] runtime::ExecutionEngine engine() const noexcept override
            {
                return _inner.engine();
            }
            [[nodiscard]] std::expected<void, runtime::Abrupt> invoke(
                runtime::Store& store,
                runtime::FuncAddr function,
                std::span<runtime::Value const> const& args,
                std::span<runtime::Value> const& results) override
            {
                auto outcome = _inner.invoke(store, function, args, results);
                for (auto& result: results)
                    Bug(result);
                return outcome;
            }

          private:
            reference::ReferenceInterpreter _inner;
        };
        return std::make_unique<PlantedBug>();
    };
    return { referenceParticipant(), std::move(planted) };
}

/// Leaves a result as it is: no bug.
void noBug(runtime::Value& /*result*/) noexcept
{
}

/// Sets a payload bit of every f32 NaN result.
void setNanPayloadBit(runtime::Value& result) noexcept
{
    if (auto* single = std::get_if<runtime::F32>(&result); single != nullptr && numerics::isNan(*single))
        single->bits |= 1U;
}

/// Flips the low bit of every i32 result: an integer bug, which no NaN rule tolerates.
void flipIntegerLowBit(runtime::Value& result) noexcept
{
    if (auto* integer = std::get_if<runtime::I32>(&result); integer != nullptr)
        integer->bits ^= 1U;
}

/// The reference, and the reference whose every f32 NaN result carries a payload bit: a NaN bug, which only
/// a canonicalized module's exact comparison sees in lane 2.
[[nodiscard]] std::vector<Participant> withAPayloadBug(Lane /*lane*/)
{
    return withPlantedBug<&setNanPayloadBit>("payload-bug");
}

/// The reference twice in lane 1, and the reference with an integer bug in lane 2.
[[nodiscard]] std::vector<Participant> withALaneTwoIntegerBug(Lane lane)
{
    if (lane == Lane::Deterministic)
        return withPlantedBug<&noBug>("no-bug");
    return withPlantedBug<&flipIntegerLowBit>("integer-bug");
}

/// The lane-2 divergences of a replay.
[[nodiscard]] std::vector<std::string> laneTwoDivergencesOf(ReplayTally const& tally)
{
    auto divergences = std::vector<std::string> {};
    std::ranges::copy_if(
        tally.divergences, std::back_inserter(divergences), [](std::string const& divergence) {
            return divergence.contains("production lane");
        });
    return divergences;
}

/// A NaN the CPU makes, reaching an integer: f32x4.nearest of a signalling NaN is any arithmetic NaN by the
/// text, and its low byte is extracted into an i32 global. The reference makes the canonical NaN (0x00); a
/// production lowering that leaves the CPU's NaN gives the payload's (0xf0): the shape of corpus seeds 1456
/// and 2328, which lane 2 cannot compare on the module itself.
constexpr auto NanReachingAnInteger = std::string_view { R"((module
  (global $a (mut v128) (v128.const i32x4 0x7fa000f0 0x7fa000f0 0x7fa000f0 0x7fa000f0))
  (global $r (mut i32) (i32.const 0))
  (func (export "f")
    global.get $a
    f32x4.nearest
    i8x16.extract_lane_u 8
    global.set $r)))" };

/// NanReachingAnInteger's canonical twin, as scripts/make-differential-corpus.py makes it: the NaN maker's
/// result canonicalized lane by lane, x == x ? x : the canonical NaN, so that every engine extracts the
/// canonical NaN's byte and every other value is the module's.
constexpr auto NanReachingAnIntegerCanonical = std::string_view { R"((module
  (global $a (mut v128) (v128.const i32x4 0x7fa000f0 0x7fa000f0 0x7fa000f0 0x7fa000f0))
  (global $r (mut i32) (i32.const 0))
  (func (export "f") (local $isoline_nan_v128 v128)
    global.get $a
    f32x4.nearest
    local.tee $isoline_nan_v128
    v128.const f32x4 nan nan nan nan
    local.get $isoline_nan_v128
    local.get $isoline_nan_v128
    f32x4.eq
    v128.bitselect
    i8x16.extract_lane_u 8
    global.set $r)))" };

} // namespace

TEST_CASE("CorpusReplay.regressionsReplayByTheirPolicy")
{
    // A regression lane 2 found on a canonicalized module keeps its policy: replayed by it, a NaN bug is a
    // divergence; replayed as any module, the same bug would pass as NaN payloads.
    auto const scratch = ScratchDirectory { std::filesystem::current_path() / "corpus-replay-policy" };
    writeFile(
        scratch.path() / "7.wasm",
        compiled(R"((module (func (export "nan") (result f32) (f32.div (f32.const 0) (f32.const 0)))))"));
    auto const policy = RegressionPolicy { .lane = Lane::Production, .nans = ModuleNans::Canonical };
    auto const text = describe(policy);
    writeFile(policyPathOf(scratch.path() / "7.wasm"), std::as_bytes(std::span { text }));
    auto const parsed = parsePolicy(text);
    REQUIRE(parsed.has_value());
    CHECK(parsed->lane == Lane::Production);
    CHECK(parsed->nans == ModuleNans::Canonical);
    auto const modules = regressionModules(scratch.path());
    REQUIRE(modules.has_value());
    REQUIRE(modules->size() == 1);
    CHECK(modules->front().nans == ModuleNans::Canonical);
    // Lane 1 compares exactly whatever the policy; lane 2 by it.
    auto const replayed = replayCorpus(*modules, ReplayScope {}, nullptr, &withAPayloadBug);
    CHECK(replayed.divergences.size() == 2);
    CHECK(laneTwoDivergencesOf(replayed).size() == 1);
    auto arbitrary = *modules;
    arbitrary.front().nans = ModuleNans::Arbitrary;
    auto const lenient = replayCorpus(arbitrary, ReplayScope {}, nullptr, &withAPayloadBug);
    CHECK(lenient.divergences.size() == 1);
    CHECK(laneTwoDivergencesOf(lenient).empty());

    // A module without a policy, or with a wrong one, is refused rather than replayed by a default.
    writeFile(scratch.path() / "8.wasm", compiled(R"((module))"));
    CHECK_FALSE(regressionModules(scratch.path()).has_value());
    CHECK_FALSE(parsePolicy("lane production\n").has_value());
    CHECK_FALSE(parsePolicy("lane sideways\nnans canonical\n").has_value());
    CHECK_FALSE(parsePolicy("lane production\nnans canonical\nnans arbitrary\n").has_value());
}

TEST_CASE("CorpusReplay.laneTwoReplaysTheCanonicalTwin")
{
    // A corpus module whose NaN reaches an integer: lane 2 replays its canonical twin, exactly, on every
    // engine of the build, so the CPU's NaN is no divergence; lane 1 replays the module itself.
    auto const scratch = ScratchDirectory { std::filesystem::current_path() / "corpus-replay-twin" };
    writeFile(scratch.path() / "0.wasm", compiled(NanReachingAnInteger));
    writeFile(canonicalTwinPathOf(scratch.path() / "0.wasm"), compiled(NanReachingAnIntegerCanonical));
    CHECK(canonicalTwinPathOf(scratch.path() / "0.wasm") == scratch.path() / "0.canonical.wasm");
    auto const modules = corpusModules(scratch.path(), ModuleNans::Arbitrary);
    REQUIRE(modules.size() == 1);
    CHECK(modules.front().nans == ModuleNans::Arbitrary);
    REQUIRE(modules.front().canonicalTwin.has_value());
    CHECK(*modules.front().canonicalTwin == scratch.path() / "0.canonical.wasm");
    auto const tally = replayCorpus(modules, ReplayScope {}, nullptr);
    INFO(describe(tally));
    for (auto const& divergence: tally.divergences)
        UNSCOPED_INFO(divergence);
    CHECK(tally.divergences.empty());
    CHECK(tally.sampled == 1);
    CHECK(tally.twins == 1);
    CHECK(describe(tally).contains("(canonical twins 1)"));

    // A module without a twin keeps lane 2 on itself.
    auto untwinned = modules;
    untwinned.front().canonicalTwin.reset();
    CHECK(replayCorpus(untwinned, ReplayScope {}, nullptr).twins == 0);
}

TEST_CASE("CorpusReplay.canonicalTwinStillCatchesIntegerAndNanBugs")
{
    // The twin is compared exactly: an integer bug in lane 2 is a divergence of the twin, reproduced with
    // --nans canonical, and so is a NaN payload bug, which lane 2's rule for the module itself would pass.
    auto const scratch = ScratchDirectory { std::filesystem::current_path() / "corpus-replay-twin-bugs" };
    auto const module = compiled(
        R"((module (func (export "i") (result i32) (i32.const 6))
                   (func (export "nan") (result f32) (f32.div (f32.const 0) (f32.const 0)))))");
    writeFile(scratch.path() / "8.wasm", module);
    writeFile(scratch.path() / "8.canonical.wasm", module);
    auto const modules = corpusModules(scratch.path(), ModuleNans::Arbitrary);
    REQUIRE(modules.size() == 1);

    auto const integer = replayCorpus(modules, ReplayScope {}, nullptr, &withALaneTwoIntegerBug);
    INFO(describe(integer));
    auto const integerDivergences = laneTwoDivergencesOf(integer);
    REQUIRE(integerDivergences.size() == 1);
    CHECK(integer.divergences.size() == 1);
    CHECK(integerDivergences.front().contains("8.canonical.wasm"));
    CHECK(integerDivergences.front().contains("--lane production --nans canonical"));

    auto const payload = replayCorpus(modules, ReplayScope {}, nullptr, &withAPayloadBug);
    auto const payloadDivergences = laneTwoDivergencesOf(payload);
    REQUIRE(payloadDivergences.size() == 1);
    CHECK(payloadDivergences.front().contains("8.canonical.wasm"));
    auto untwinned = modules;
    untwinned.front().canonicalTwin.reset();
    CHECK(laneTwoDivergencesOf(replayCorpus(untwinned, ReplayScope {}, nullptr, &withAPayloadBug)).empty());
}

TEST_CASE("CorpusReplay.everyCorpusModuleAgrees", "[differential]")
{
    // One shard of the corpus (ISOLINE_DIFFERENTIAL_SHARD of ISOLINE_DIFFERENTIAL_SHARDS, which CMake sets
    // per test), lane 2 and Wasmtime on its sample (ISOLINE_DIFFERENTIAL_SAMPLE).
    auto const directory = corpusDirectory();
    if (!std::filesystem::is_directory(directory))
        SKIP(std::format("no corpus at {}: run scripts/make-differential-corpus.py", directory.string()));
    // wasm-tools smith's modules: any NaN, each with its canonical twin for lane 2.
    auto const all = corpusModules(directory, ModuleNans::Arbitrary);
    REQUIRE_FALSE(all.empty());
    auto const untwinned = std::ranges::count_if(
        all, [](CorpusModule const& module) { return !module.canonicalTwin.has_value(); });
    if (untwinned != 0)
        FAIL(std::format(
            "{} corpus modules have no canonical twin (<seed>.canonical.wasm): regenerate the corpus "
            "with scripts/make-differential-corpus.py",
            untwinned));
    auto const shards = isoline::execution::testing::numberFromEnvironment("ISOLINE_DIFFERENTIAL_SHARDS", 1);
    auto const shard = isoline::execution::testing::numberFromEnvironment("ISOLINE_DIFFERENTIAL_SHARD", 0);
    REQUIRE(shard < shards);
    auto const modules = shardOf(all, shard, shards);
    auto const scope = ReplayScope { .sample = isoline::execution::testing::numberFromEnvironment(
                                         "ISOLINE_DIFFERENTIAL_SAMPLE", 1) };

    // Wasmtime, where ISOLINE_WASMTIME names it: set and empty is a failed fetch, never a skipped oracle.
    auto const wasmtime = core::LiveEnvironment {}.get("ISOLINE_WASMTIME");
    if (wasmtime && (wasmtime->empty() || !std::filesystem::is_regular_file(*wasmtime)))
        FAIL(std::format("ISOLINE_WASMTIME={} names no file: the fetch failed", *wasmtime));
    auto const scratch =
        ScratchDirectory { std::filesystem::current_path() / std::format("oracle-{}-of-{}", shard, shards) };
    auto runner = std::optional<ProcessRunner> {};
    auto files = std::optional<DirectoryModuleFiles> {};
    auto oracle = std::optional<WasmtimeOracle> {};
    if (wasmtime)
    {
        runner.emplace(scratch.path());
        files.emplace(scratch.path() / "modules");
        oracle.emplace(std::filesystem::path { *wasmtime }, *runner, *files);
    }

    // A record of an earlier run is never counted as this one's.
    auto const agrees = agreesDirectory();
    if (agrees)
        std::filesystem::remove(agreesFileOf(*agrees, shard, shards));
    auto const tally = replayCorpus(modules, scope, oracle ? &*oracle : nullptr);
    std::println("shard {} of {}: {} modules, sample 1/{}\n{}",
                 shard,
                 shards,
                 modules.size(),
                 scope.sample,
                 describe(tally));
    for (auto const& divergence: tally.divergences)
        UNSCOPED_INFO(divergence);
    CHECK(tally.divergences.empty());
    CHECK(tally.twins == tally.sampled);
    // wasm-tools validated every module with the cut's features: one Isoline refuses is a validator
    // divergence.
    CHECK(tally.modules[std::to_underlying(Applicability::Invalid)] == 0);
    auto const compared = tally.modules[std::to_underlying(Applicability::Compared)];
    CHECK(static_cast<double>(compared) >= MinComparedShare * static_cast<double>(modules.size()));
    CHECK(static_cast<double>(tally.calls) >= MinCallsPerModule * static_cast<double>(compared));
    CHECK(tally.harnessFaults() == 0);
    if (oracle)
    {
        auto const agreed = tally.verdicts[std::to_underlying(OracleVerdict::Agrees)];
        if (auto const floor = minAgreesOf(shard, shards, scope.sample))
        {
            INFO("pinned " << PinnedAgrees[shard] << " agreements");
            CHECK(static_cast<double>(agreed) >= *floor);
        }
        if (agrees)
        {
            std::filesystem::create_directories(*agrees);
            auto stream = std::ofstream { agreesFileOf(*agrees, shard, shards) };
            stream << agreed << ' ' << tally.sampled << '\n';
            REQUIRE(stream.good());
        }
    }
}

TEST_CASE("CorpusReplay.everyShardTogetherAgrees", "[differential]")
{
    // isoline_differential_corpus.total, after every shard (a ctest fixture): what Wasmtime agreed on over
    // all of them, from each shard's record, against the pins' sum (or the pinned rate) less TotalTolerance.
    // A shard missing its record fails; a replay without Wasmtime, which records none, skips.
    auto const directory = agreesDirectory();
    if (!directory)
        SKIP("no ISOLINE_DIFFERENTIAL_AGREES: outside the corpus replay's ctest entries");
    auto const shards = isoline::execution::testing::numberFromEnvironment("ISOLINE_DIFFERENTIAL_SHARDS", 1);
    auto const sample = isoline::execution::testing::numberFromEnvironment("ISOLINE_DIFFERENTIAL_SAMPLE", 1);
    auto missing = std::vector<uint64_t> {};
    auto agreed = uint64_t { 0 };
    auto sampled = uint64_t { 0 };
    for (auto const shard: std::views::iota(uint64_t { 0 }, shards))
    {
        auto stream = std::ifstream { agreesFileOf(*directory, shard, shards) };
        auto shardAgreed = uint64_t { 0 };
        auto shardSampled = uint64_t { 0 };
        if (!(stream >> shardAgreed >> shardSampled))
        {
            missing.push_back(shard);
            continue;
        }
        agreed += shardAgreed;
        sampled += shardSampled;
    }
    if (missing.size() == shards)
        SKIP("no shard recorded its agreements: no Wasmtime (ISOLINE_WASMTIME)");
    INFO(missing.size() << " shards recorded nothing");
    REQUIRE(missing.empty());
    std::println("every shard: {} agreements over {} sampled modules (at least {:.0f})",
                 agreed,
                 sampled,
                 minTotalAgreesOf(shards, sample, sampled));
    CHECK(static_cast<double>(agreed) >= minTotalAgreesOf(shards, sample, sampled));
}
