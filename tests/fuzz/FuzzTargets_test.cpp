// SPDX-License-Identifier: Apache-2.0
#include <core/platform/NativeFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "DifferentialEntry.hpp"
#include "FuzzRowOptions.hpp"
#include "FuzzTargets.hpp"
#include "ModuleGenerator.hpp"
#include "PinnedInputs.hpp"
#include "Seeds.hpp"
#include <Corpus.hpp>
#include <Crossings.hpp>
#include <DifferentialRunner.hpp>
#include <Observation.hpp>
#include <WorkBudget.hpp>
#include <isoline/Features.hpp>
#include <isoline/binary/DecodeLimits.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/testing/ModuleBuilder.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/Compiler.hpp>
#include <isoline/compiler/FeatureSupport.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/execution/testing/RequireGuardPages.hpp>
#include <isoline/garbagecollection/CollectionPoll.hpp>
#include <isoline/interpreter/Lowering.hpp>
#include <isoline/runtime/ExecutionMode.hpp>

using namespace isoline;
using isoline::fuzz::LoadVerdict;

namespace
{

/// @p text's bytes.
[[nodiscard]] std::vector<std::byte> bytesOf(std::string_view text)
{
    auto const bytes = std::as_bytes(std::span { text });
    return { bytes.begin(), bytes.end() };
}

/// Whether a target's inputs replay through the generator, so that each names its feature set
/// (fuzz::PinnedFeaturesFile).
enum class ReplaysThroughGenerator : uint8_t
{
    No,
    Yes,
};

/// A target's committed inputs, and what runs one: whether it passes.
struct RegressionRow
{
    std::string_view directory;                                      ///< Under tests/fuzz/regressions/.
    ReplaysThroughGenerator generated = ReplaysThroughGenerator::No; ///< Whether its inputs name their set.
    /// Empty when the input passes, run with the features its compiled-mode modules draw from: those it
    /// names, for a target whose inputs replay through the generator.
    std::function<std::string(std::span<std::byte const>, FeatureSet)> failure;
};

/// What isoline_differential_linked_fuzzer compares by default: linked pairs whose compiled-mode modules draw
/// from @p compiledFeatures.
[[nodiscard]] fuzz::DifferentialSelection linkedSelection(FeatureSet compiledFeatures)
{
    return { .modes = {},
             .participants = {},
             .compiledFeatures = compiledFeatures,
             .form = fuzz::DifferentialForm::LinkedPair };
}

/// Each target's regressions, one row per target.
[[nodiscard]] std::vector<RegressionRow> regressionRows()
{
    auto const describeLoad = [](std::expected<LoadVerdict, std::string> const& verdict) {
        return verdict ? std::string {} : verdict.error();
    };
    return {
        { .directory = "differential",
          .generated = ReplaysThroughGenerator::Yes,
          .failure =
              [](std::span<std::byte const> input, FeatureSet compiledFeatures) {
                  auto const outcome = fuzz::runDifferential(input,
                                                             fuzz::DifferentialSelection {
                                                                 .modes = {},
                                                                 .participants = {},
                                                                 .compiledFeatures = compiledFeatures,
                                                             });
                  return outcome ? std::string {}
                                 : outcome.error().participant + " in " + outcome.error().field;
              } },
        { .directory = "differential_linked",
          .generated = ReplaysThroughGenerator::Yes,
          .failure =
              [](std::span<std::byte const> input, FeatureSet compiledFeatures) {
                  auto const outcome = fuzz::runDifferential(input, linkedSelection(compiledFeatures));
                  return outcome ? std::string {}
                                 : outcome.error().participant + " in " + outcome.error().field;
              } },
        { .directory = "differential-gc",
          .failure =
              [](std::span<std::byte const> input, FeatureSet) {
                  // The P20b rows' flags (gc-compiled-*, gc-compiled-stress in tests/fuzz/targets.txt): GC
                  // modules on the reference and the compiled engine, on the copying collector and on the
                  // stress lane, where this host runs the compiled engine.
                  auto failures = std::string {};
                  for (auto const collector: { "-isoline_collector=copying", "-isoline_collector=stress" })
                  {
                      auto const options = fuzz::parseFuzzRowOptions(std::to_array<std::string_view>(
                          { "-isoline_participants=reference,compiled-explicit",
                            "-isoline_features=gc",
                            collector }));
                      if (!options
                          || !fuzz::checkParticipants(
                              *options, fuzz::thisParticipantHost(differential::EngineSet::Explicit)))
                          continue;
                      auto const outcome = fuzz::runDifferential(
                          input, fuzz::selectionFor(*options, differential::EngineSet::Explicit));
                      if (!outcome)
                          failures += std::string { collector } + ": " + outcome.error().participant + " in "
                                      + outcome.error().field + "\n";
                  }
                  return failures;
              } },
        { .directory = "load",
          .failure =
              [=](std::span<std::byte const> input, FeatureSet) {
                  return describeLoad(fuzz::runLoad(input, fuzz::LoadCompileBudget));
              } },
        { .directory = "text",
          .failure = [=](std::span<std::byte const> input,
                         FeatureSet) { return describeLoad(fuzz::runText(input)); } },
        { .directory = "compile",
          .generated = ReplaysThroughGenerator::Yes,
          .failure =
              [](std::span<std::byte const> input, FeatureSet compiledFeatures) {
                  auto const verdict = fuzz::runCompile(input, compiledFeatures);
                  return verdict ? std::string {} : verdict.error();
              } },
        { .directory = "disassembler",
          .failure =
              [](std::span<std::byte const> input, FeatureSet) {
                  auto const verdict = fuzz::runDisassembly(input);
                  return verdict ? std::string {} : verdict.error();
              } },
    };
}

/// The bytes of @p path.
[[nodiscard]] std::vector<std::byte> fileBytes(std::filesystem::path const& path)
{
    auto const text = core::platform::NativeFileSystem::instance().readFile(path);
    REQUIRE(text.has_value());
    auto const bytes = std::as_bytes(std::span { *text });
    return { bytes.begin(), bytes.end() };
}

/// The committed inputs' root: tests/fuzz/regressions/.
[[nodiscard]] std::filesystem::path regressionsRoot()
{
    return std::filesystem::path { ISOLINE_SOURCE_DIR } / "tests" / "fuzz" / "regressions";
}

/// The committed inputs' feature sets: fuzz::PinnedFeaturesFile.
[[nodiscard]] std::vector<fuzz::PinnedInput> pinnedInputs()
{
    auto const text =
        core::platform::NativeFileSystem::instance().readFile(regressionsRoot() / fuzz::PinnedFeaturesFile);
    REQUIRE(text.has_value());
    auto const parsed = fuzz::parsePinnedInputs(*text);
    if (!parsed)
        UNSCOPED_INFO(parsed.error());
    REQUIRE(parsed.has_value());
    return *parsed;
}

/// The features committed input @p path (`<target>/<file>`) names.
[[nodiscard]] FeatureSet pinnedFeaturesOf(std::string_view path)
{
    auto const features = fuzz::pinnedFeaturesOf(pinnedInputs(), path);
    INFO(path << " names no feature set in " << fuzz::PinnedFeaturesFile);
    REQUIRE(features.has_value());
    return *features;
}

} // namespace

TEST_CASE("LoadFuzzer.hostileSeedsStayInBudget", "[memory]")
{
    for (auto const& seed: fuzz::hostileSeeds(fuzz::SeedScale::Full))
    {
        INFO(seed.name);
        auto const verdict = fuzz::runLoad(seed.bytes, fuzz::LoadCompileBudget);
        if (!verdict)
            UNSCOPED_INFO(verdict.error());
        REQUIRE(verdict.has_value());
        CHECK(*verdict == seed.expected);
    }
}

TEST_CASE("LoadFuzzer.judgesEveryBound")
{
    auto const within = fuzz::LoweringMeasures { .peak = 100,
                                                 .budget = 100,
                                                 .refusal = std::nullopt,
                                                 .functions = { { .words = 10, .bound = 10 } },
                                                 .work = isoline::interpreter::WorkPerBodyUnit * 4,
                                                 .bodyUnits = 4 };
    auto const lowered = fuzz::judgeLowering(within);
    REQUIRE(lowered.has_value());
    CHECK(*lowered == LoadVerdict::Lowered);

    SECTION("the arena's peak within its budget")
    {
        auto measures = within;
        measures.peak = measures.budget + 1;
        auto const verdict = fuzz::judgeLowering(measures);
        REQUIRE_FALSE(verdict.has_value());
        CHECK(verdict.error().contains("peak"));
    }
    SECTION("the compile budget the only refusal")
    {
        auto measures = within;
        measures.refusal = isoline::interpreter::LoweringFailure::Budget;
        auto const overBudget = fuzz::judgeLowering(measures);
        REQUIRE(overBudget.has_value());
        CHECK(*overBudget == LoadVerdict::OverBudget);
        for (auto const reason: { isoline::interpreter::LoweringFailure::HostMemory,
                                  isoline::interpreter::LoweringFailure::FrameSlots,
                                  isoline::interpreter::LoweringFailure::CodeWords })
        {
            measures.refusal = reason;
            auto const verdict = fuzz::judgeLowering(measures);
            REQUIRE_FALSE(verdict.has_value());
            CHECK(verdict.error().contains("another reason"));
        }
    }
    SECTION("every function's code within its bound")
    {
        auto measures = within;
        measures.functions.push_back({ .words = 11, .bound = 10 });
        auto const verdict = fuzz::judgeLowering(measures);
        REQUIRE_FALSE(verdict.has_value());
        CHECK(verdict.error().contains("function 1"));
    }
    SECTION("the work within WorkPerBodyUnit per body unit")
    {
        auto measures = within;
        ++measures.work;
        auto const verdict = fuzz::judgeLowering(measures);
        REQUIRE_FALSE(verdict.has_value());
        CHECK(verdict.error().contains("work"));
    }
}

TEST_CASE("LoadFuzzer.reportsEachVerdict")
{
    auto builder = binary::testing::ModuleBuilder {};
    builder.type(binary::FuncType {}).function(0, {}, { 0x01 }); // nop
    auto const module = builder.build();

    auto const lowered = fuzz::runLoad(module, fuzz::LoadCompileBudget);
    REQUIRE(lowered.has_value());
    CHECK(*lowered == LoadVerdict::Lowered);

    auto const refused =
        fuzz::runLoad(std::span { module }.first(module.size() - 1), fuzz::LoadCompileBudget);
    REQUIRE(refused.has_value());
    CHECK(*refused == LoadVerdict::Refused);

    auto const overBudget = fuzz::runLoad(module, 16);
    REQUIRE(overBudget.has_value());
    CHECK(*overBudget == LoadVerdict::OverBudget);
}

TEST_CASE("TextFuzzer.compilesThenLoads")
{
    auto const lowered = fuzz::runText(bytesOf("(module (func (export \"f\") (result i32) i32.const 7))"));
    REQUIRE(lowered.has_value());
    CHECK(*lowered == LoadVerdict::Lowered);

    auto const unbalanced = fuzz::runText(bytesOf("(module (func"));
    REQUIRE(unbalanced.has_value());
    CHECK(*unbalanced == LoadVerdict::Refused);

    // Past the text format's nesting limit: refused, not a deep recursion.
    auto deep = std::string(20'000, '(');
    deep.append(20'000, ')');
    auto const nested = fuzz::runText(bytesOf(deep));
    REQUIRE(nested.has_value());
    CHECK(*nested == LoadVerdict::Refused);

    // Text that compiles but does not validate.
    auto const invalid = fuzz::runText(bytesOf("(module (func (result i32)))"));
    REQUIRE(invalid.has_value());
    CHECK(*invalid == LoadVerdict::Refused);
}

TEST_CASE("DifferentialFuzzer.splitsTheSeedFromTheEntropy")
{
    auto const input = std::to_array<std::byte>({ std::byte { 0x11 },
                                                  std::byte { 0x22 },
                                                  std::byte { 0x00 },
                                                  std::byte { 0x00 },
                                                  std::byte { 0x00 },
                                                  std::byte { 0x00 },
                                                  std::byte { 0x00 },
                                                  std::byte { 0x01 },
                                                  std::byte { 0xAB } });
    auto const split = fuzz::splitDifferentialInput(input);
    CHECK(split.seed == 0x0100'0000'0000'2211U);
    REQUIRE(split.moduleEntropy.size() == 1);
    CHECK(split.moduleEntropy.front() == std::byte { 0xAB });

    auto const shortInput = fuzz::splitDifferentialInput(std::span { input }.first(2));
    CHECK(shortInput.seed == 0x2211U);
    CHECK(shortInput.moduleEntropy.empty());
}

namespace
{

/// The calls of @p input's linked pairs that cross instances while runDifferential() runs them, in every
/// active lane, into @p crossings: on the reference alone, whose counting twin must agree with it.
void countLinkedCrossings(std::span<std::byte const> input,
                          FeatureSet compiledFeatures,
                          std::shared_ptr<differential::Crossings> const& crossings)
{
    auto selection = linkedSelection(compiledFeatures);
    selection.participants = [&, pairOf = linkedSelection(compiledFeatures)](differential::Lane lane) {
        auto const& row = fuzz::DifferentialLanes[std::to_underlying(lane)];
        auto const pair = fuzz::differentialPair(fuzz::splitDifferentialInput(input), row, pairOf);
        auto const loaded = differential::loadForComparison(std::array {
            differential::LinkedModule { .name = fuzz::ProviderModuleName, .bytes = pair.provider },
            differential::LinkedModule { .name = "consumer", .bytes = pair.consumer } });
        REQUIRE(loaded.has_value());
        return std::vector { differential::referenceParticipant(),
                             differential::crossingsParticipant(*loaded, crossings) };
    };
    auto const outcome = fuzz::runDifferential(input, selection);
    if (!outcome)
        UNSCOPED_INFO(outcome.error().participant << " in " << outcome.error().field << "\n  expected "
                                                  << outcome.error().expected << "\n  actual   "
                                                  << outcome.error().actual);
    CHECK(outcome.has_value());
}

/// Requires that @p crossings holds each of the six call forms, and a call back into a waiting instance.
void requireEveryCrossing(differential::Crossings& crossings)
{
    using enum binary::Opcode;
    for (auto const opcode: { Call, CallIndirect, CallRef, ReturnCall, ReturnCallIndirect, ReturnCallRef })
    {
        INFO(binary::opcodeInfo(opcode).text);
        CHECK(crossings.calls[opcode] > 0);
    }
    CHECK(crossings.back > 0);
}

} // namespace

TEST_CASE("DifferentialFuzzer.linkedInputsCrossInstances")
{
    // An input of the linked form runs as the pair it generates, both modules in one store: its calls cross
    // instances. An input of the lone form has no second instance to cross into.
    constexpr auto Inputs = uint32_t { 24 };
    auto const crossings = std::make_shared<differential::Crossings>();
    for (auto const index: std::views::iota(uint32_t { 0 }, Inputs))
    {
        INFO("input " << index);
        auto input = std::vector<std::byte>(std::size_t { 256 } + (std::size_t { index } * 37));
        for (auto const offset: std::views::iota(std::size_t { 0 }, input.size()))
            input[offset] = static_cast<std::byte>(
                ((offset * 131U) + (std::size_t { index } * 17U) + (offset / 7U)) & 0xFFU);
        countLinkedCrossings(input, fuzz::CompiledGeneratorFeatures, crossings);
    }
    auto calls = uint64_t { 0 };
    for (auto const& [opcode, count]: crossings->calls)
        calls += count;
    CHECK(calls > 0);
}

TEST_CASE("FuzzRegressions.linkedInputsCross")
{
    // The committed pairs hold the target's replay to every crossing: each of the six call forms, and back.
    auto const crossings = std::make_shared<differential::Crossings>();
    for (auto const& pinned: pinnedInputs())
        if (pinned.path.starts_with("differential_linked/"))
        {
            INFO(pinned.path);
            countLinkedCrossings(
                fileBytes(regressionsRoot() / pinned.path), pinned.compiledFeatures, crossings);
        }
    requireEveryCrossing(*crossings);
}

TEST_CASE("DifferentialEntry.refusesLinkedPairsOfGcModules")
{
    // A GC module imports no host functions, so no pair is generated in that mode: the row's flag is refused
    // before the first input, and the lone form takes it.
    auto const create = [](fuzz::DifferentialForm form) {
        auto const flags =
            std::to_array<std::string_view>({ "-isoline_participants=reference", "-isoline_features=gc" });
        return fuzz::DifferentialEntry::create(
            { .name = "target", .engines = fuzz::EngineSet::Explicit, .form = form, .triage = "none" },
            flags);
    };
    auto const linked = create(fuzz::DifferentialForm::LinkedPair);
    REQUIRE_FALSE(linked.has_value());
    CHECK(linked.error().contains("gc"));
    auto const lone = create(fuzz::DifferentialForm::LoneModule);
    if (!lone)
        UNSCOPED_INFO(lone.error());
    CHECK(lone.has_value());
}

TEST_CASE("DifferentialFuzzer.enginesAgreeOnGeneratedModules")
{
    constexpr auto Inputs = 24;
    for (auto const index: std::views::iota(0, Inputs))
    {
        auto input = std::vector<std::byte>(static_cast<std::size_t>(64 + (index * 37)));
        for (auto const offset: std::views::iota(std::size_t { 0 }, input.size()))
            input[offset] =
                static_cast<std::byte>(((offset * 131U) + (static_cast<std::size_t>(index) * 17U)) & 0xFFU);
        auto const outcome = fuzz::runDifferential(input, fuzz::LaneSelection::Active);
        if (!outcome)
            UNSCOPED_INFO("input " << index << ": " << outcome.error().participant << " in "
                                   << outcome.error().field << "\n  expected " << outcome.error().expected
                                   << "\n  actual   " << outcome.error().actual);
        CHECK(outcome.has_value());
    }
}

TEST_CASE("FuzzRegressions.everyInputPasses")
{
    // An input that replays through the generator does so within the features it names, so that a row's flip
    // in the compiler's feature table does not change what it replays.
    auto const root = regressionsRoot();
    auto const pinned = pinnedInputs();
    for (auto const& row: regressionRows())
    {
        auto inputs = 0;
        for (auto const& entry: std::filesystem::directory_iterator { root / row.directory })
        {
            INFO(entry.path().string());
            auto const path = std::string { row.directory } + "/" + entry.path().filename().string();
            auto const features = fuzz::pinnedFeaturesOf(pinned, path);
            CHECK(features.has_value() == (row.generated == ReplaysThroughGenerator::Yes));
            CHECK(row.failure(fileBytes(entry.path()), features.value_or(fuzz::CompiledGeneratorFeatures))
                      .empty());
            ++inputs;
        }
        INFO(row.directory);
        CHECK(inputs > 0);
    }
}

TEST_CASE("FuzzRegressions.pinnedSetsAreTheirOwn")
{
    // Every input the file pins exists, and the set every input before P5b's first flip names is P5's
    // compiled features, spelled out: what GeneratorMode::Compiled drew from when they were found.
    for (auto const& input: pinnedInputs())
    {
        INFO(input.path);
        CHECK(std::filesystem::is_regular_file(regressionsRoot() / input.path));
        CHECK(fuzz::GeneratorFeatures.includes(input.compiledFeatures));
    }
    CHECK(pinnedFeaturesOf("differential/timeout-wide-functions-production.bin")
          == fuzz::P5CompiledGeneratorFeatures);
}

TEST_CASE("PinnedInputs.parsesSetsAndInputs")
{
    auto const parsed = fuzz::parsePinnedInputs("# a comment\n"
                                                "\n"
                                                "set narrow multi-value  memory64\n"
                                                "set none-but-mvp\n"
                                                "input differential/a.bin narrow\n");
    REQUIRE_FALSE(parsed.has_value()); // A set names at least one feature.
    auto const inputs = fuzz::parsePinnedInputs("# a comment\n"
                                                "\n"
                                                "set narrow multi-value  memory64\n"
                                                "input differential/a.bin narrow\n"
                                                "input compile/b.bin narrow");
    REQUIRE(inputs.has_value());
    REQUIRE(inputs->size() == 2);
    auto const narrow = FeatureSet::none().with(Feature::MultiValue).with(Feature::Memory64);
    CHECK(fuzz::pinnedFeaturesOf(*inputs, "differential/a.bin") == narrow);
    CHECK(fuzz::pinnedFeaturesOf(*inputs, "compile/b.bin") == narrow);
    CHECK_FALSE(fuzz::pinnedFeaturesOf(*inputs, "compile/c.bin").has_value());
}

TEST_CASE("PinnedInputs.refusesWhatItCannotRead")
{
    // Each refusal names its line.
    struct Case
    {
        std::string_view text;
        std::string_view error;
    };
    for (auto const& [text, error]: std::to_array<Case>({
             { .text = "set a memory65", .error = "line 1: 'memory65' names no feature" },
             { .text = "set a memory64\nset a memory64", .error = "line 2: set 'a' is defined twice" },
             { .text = "input differential/a.bin a", .error = "line 1: 'a' names no set defined above" },
             { .text = "set a memory64\ninput x a\ninput x a", .error = "line 3: input 'x' is pinned twice" },
             { .text = "input x",
               .error = "line 1: expected 'set <name> <feature>...' or 'input <target>/<file> <set>'" },
             { .text = "features memory64",
               .error = "line 1: expected 'set <name> <feature>...' or 'input <target>/<file> <set>'" },
         }))
    {
        INFO(text);
        auto const parsed = fuzz::parsePinnedInputs(text);
        REQUIRE_FALSE(parsed.has_value());
        CHECK(parsed.error() == error);
    }
}

TEST_CASE("DifferentialFuzzer.fuzzesBothLanes")
{
    // P5 makes lane 2 active: its modules are of the compiled engine's features, their NaNs canonicalized, so
    // that the compiled engine's Production code compares exactly; lane 1's keep their NaNs.
    for (auto const& row: fuzz::DifferentialLanes)
    {
        INFO(row.reason);
        CHECK(row.activity == fuzz::LaneActivity::Active);
        CHECK_FALSE(row.modes.empty());
    }
    auto const& production = fuzz::DifferentialLanes[std::to_underlying(differential::Lane::Production)];
    CHECK(production.nans == fuzz::NanPolicy::Canonicalize);
    for (auto const mode: production.modes)
        CHECK(mode == fuzz::GeneratorMode::Compiled);
    auto const& deterministic =
        fuzz::DifferentialLanes[std::to_underlying(differential::Lane::Deterministic)];
    CHECK(deterministic.nans == fuzz::NanPolicy::Raw);
    // Lane 1 picks each of its modes by the seed's high half.
    auto picked = std::set<fuzz::GeneratorMode> {};
    for (auto const high: std::views::iota(uint64_t { 0 }, uint64_t { 4 }))
        picked.insert(fuzz::generatorModeFor(deterministic, high << 32U));
    CHECK(picked.size() == deterministic.modes.size());
    CHECK(fuzz::DifferentialObservers.observedOneIn == 8);
    // A compiled-mode module promises the compiled features: the compiled engine refusing one is a finding.
    CHECK(fuzz::isFindingFor(fuzz::GeneratorMode::Compiled, differential::Verdict::Inconclusive));
    CHECK_FALSE(fuzz::isFindingFor(fuzz::GeneratorMode::Harness, differential::Verdict::Inconclusive));
    CHECK_FALSE(fuzz::isFindingFor(fuzz::GeneratorMode::Compiled, differential::Verdict::NanPayload));
    CHECK(fuzz::isFindingFor(fuzz::GeneratorMode::Harness, differential::Verdict::Finding));
}

TEST_CASE("DifferentialFuzzer.boundsTheWideFunctionTail")
{
    // The input of 7,875 empty functions that timed out on the arm64 runner under ASan (P6's campaign): each
    // is compiled or lowered by every participant, work no step charges, so the tail of extra functions is
    // capped at what fits the timeout's share.
    // It replays within the features it names, which no row's flip changes.
    constexpr auto Path = std::string_view { "differential/timeout-wide-functions-production.bin" };
    auto const input = fileBytes(regressionsRoot() / Path);
    auto const& production = fuzz::DifferentialLanes[std::to_underlying(differential::Lane::Production)];
    auto const module = fuzz::differentialModule(fuzz::splitDifferentialInput(input),
                                                 production,
                                                 fuzz::EngineSet::Explicit,
                                                 {},
                                                 pinnedFeaturesOf(Path));
    auto const loaded = differential::loadForComparison(module);
    REQUIRE(loaded.has_value());
    auto const functions = (*loaded)->module().code.size();
    auto const ownFunctions = std::size_t { fuzz::DifferentialGeneratorLimits.maxFunctions } + 2;
    INFO(functions << " functions");
    CHECK(functions > ownFunctions); // It still reaches the tail.
    CHECK(functions <= ownFunctions + differential::budgetedFunctions());
    CHECK(differential::budgetedFunctions() * differential::FunctionMicroseconds
          <= differential::FuzzTimeoutSeconds * 1'000'000 / differential::TimeoutShare);
}

TEST_CASE("DifferentialFuzzer.boundsTheStressLanesCollections")
{
    // P20a's campaign: gc-stress inputs whose modules define 32,774 globals timed out on both runners under
    // ASan, every safepoint's stress collection walking every global (thousands of them, which charge no
    // step, D5), as did one of a few roots that collected 77,200 times. A store's stress collections now stop
    // at differential::stressCollectionBudget(), and each input replays under its row as an agreement.
    auto const path = GENERATE(std::string_view { "differential/timeout-stress-global-roots.bin" },
                               std::string_view { "differential/timeout-stress-every-allocation.bin" });
    CAPTURE(path);
    auto const input = fileBytes(regressionsRoot() / path);
    auto const options = fuzz::parseFuzzRowOptions(
        std::to_array<std::string_view>({ "-isoline_participants=reference,interpreter",
                                          "-isoline_features=gc",
                                          "-isoline_collector=stress" }));
    REQUIRE(options.has_value());
    CHECK(fuzz::runDifferential(input, fuzz::selectionFor(*options, fuzz::EngineSet::Explicit))
          == differential::Verdict::Agree);

    // The reference's stores: each stressed one collects within its budget, and more than the plain one.
    auto const& deterministic =
        fuzz::DifferentialLanes[std::to_underlying(differential::Lane::Deterministic)];
    auto const split = fuzz::splitDifferentialInput(input);
    auto const module =
        fuzz::differentialModule(split,
                                 deterministic,
                                 fuzz::EngineSet::Explicit,
                                 fuzz::featureSetRow(fuzz::FeatureSetName::GarbageCollection).modes,
                                 fuzz::CompiledGeneratorFeatures,
                                 differential::ParticipantCollector::Stress);
    // The stress lane's modules define at most its CollectorGenerations row's extra globals.
    auto const loaded = differential::loadForComparison(module);
    REQUIRE(loaded.has_value());
    CHECK((*loaded)->module().globals.size()
          <= fuzz::CollectorGenerations[std::to_underlying(differential::ParticipantCollector::Stress)]
                     .maxExtraGlobals
                 + 16);
    auto const participants =
        differential::underStressCollector(std::to_array({ differential::referenceParticipant() }));
    auto const runner = differential::DifferentialRunner {
        participants,
        differential::Lane::Deterministic,
        differential::laneLimitsFor(module, participants, differential::thisBuild().slowdown),
        {}
    };
    auto const observations = runner.observe(module, differential::seedBytes(split.seed));
    REQUIRE(observations.has_value());
    auto const collectionsOf = [](differential::ParticipantObservation const& participant) {
        REQUIRE(participant.observation.has_value());
        auto collections = participant.observation->instantiated.collections;
        for (auto const& call: participant.observation->calls)
            collections += call.collections;
        return collections;
    };
    auto plain = uint64_t { 0 };
    for (auto const& participant: *observations)
    {
        CAPTURE(participant.participant);
        auto const collections = collectionsOf(participant);
        if (participant.collector == differential::ParticipantCollector::Copying)
        {
            plain = std::max(plain, collections);
            continue;
        }
        CHECK(collections > plain);
        CHECK(collections <= plain
                                 + (differential::stressCollectionBudget(differential::thisBuild().slowdown)
                                    / garbagecollection::CollectionPollItems));
    }
}

TEST_CASE("DifferentialFuzzer.boundsTheGcGlobalsTail")
{
    // P20b's campaign timed out on the stress lane, on both hosts, with GC modules of 12,463 to 32,766 extra
    // globals: StressCollector walks every global at each of its collections, work no step charges. A GC
    // module's tail of globals is capped at what fits the timeout's share (ModuleGenerator.
    // gcModulesCapTheirGlobals holds the generator to it); every other mode keeps the default's.
    CHECK(fuzz::DifferentialGeneratorLimits.maxGcExtraGlobals == differential::budgetedGcGlobals());
    CHECK(fuzz::DifferentialGeneratorLimits.maxExtraGlobals == fuzz::GeneratorLimits {}.maxExtraGlobals);
    CHECK(differential::budgetedGcGlobals() < fuzz::GeneratorLimits {}.maxGcExtraGlobals);
    CHECK(uint64_t { differential::budgetedGcGlobals() } * differential::StressGlobalMicroseconds
          <= differential::FuzzTimeoutSeconds * 1'000'000 / differential::TimeoutShare);
}

TEST_CASE("CompileFuzzer.compilesGeneratedModules")
{
    // Every flag combination of the first byte, over entropy of a few lengths: a generated module always
    // compiles, for either architecture; raw bytes are refused or compiled, never a finding.
    constexpr auto Flags = 32;
    for (auto const flags: std::views::iota(0, Flags))
    {
        for (auto const length: { 0, 64, 600 })
        {
            // The flags byte first, then the entropy, appended: GCC 14 at -O3 reads front() of a vector it
            // cannot prove non-empty as a possible null dereference (-Wnull-dereference).
            auto input = std::vector<std::byte> { static_cast<std::byte>(flags) };
            for (auto const offset: std::views::iota(std::size_t { 1 }, static_cast<std::size_t>(length + 1)))
                input.push_back(static_cast<std::byte>(
                    ((offset * 151U) + (static_cast<std::size_t>(flags) * 7U)) & 0xFFU));
            auto const verdict = fuzz::runCompile(input);
            INFO("flags " << flags << ", " << length << " bytes");
            if (!verdict)
                UNSCOPED_INFO(verdict.error());
            REQUIRE(verdict.has_value());
            auto const request = fuzz::splitCompileInput(input);
            if (request.source == fuzz::CompileSource::Generated)
                CHECK(*verdict == fuzz::CompileVerdict::Compiled);
        }
    }
    // The flags, bit by bit.
    auto const allFlags = std::to_array<std::byte>({ std::byte { 0x1F }, std::byte { 0xAB } });
    auto const all = fuzz::splitCompileInput(allFlags);
    CHECK(all.source == fuzz::CompileSource::Raw);
    CHECK(all.mode == runtime::ExecutionMode::Deterministic);
    CHECK(all.architecture == compiler::machine::Architecture::Arm64);
    CHECK(all.features == compiler::machine::featuresOf(compiler::machine::Architecture::Arm64));
    CHECK(all.features.contains(compiler::machine::CpuFeature::Cssc));
    CHECK(all.nans == fuzz::NanPolicy::Canonicalize);
    REQUIRE(all.moduleBytes.size() == 1);
    auto const x64Flags = std::to_array<std::byte>({ std::byte { 0x0F } });
    auto const x64 = fuzz::splitCompileInput(x64Flags);
    CHECK(x64.architecture == compiler::machine::Architecture::X64);
    CHECK(x64.features.contains(compiler::machine::CpuFeature::Avx2));
    auto const none = fuzz::splitCompileInput(std::span { allFlags }.first(0));
    CHECK(none.source == fuzz::CompileSource::Generated);
    CHECK(none.mode == runtime::ExecutionMode::Production);
    CHECK_FALSE(none.features.contains(compiler::machine::CpuFeature::Sse41));
    CHECK(none.nans == fuzz::NanPolicy::Raw);
    CHECK(none.architecture == compiler::machine::Architecture::X64);
    // Which refusals are findings: any of a generated module; of raw bytes, the compiler's bugs alone.
    // An UnsupportedFeature of raw bytes is one only when it names a feature the compiler does not defer.
    using compiler::CompileErrorCode;
    auto const errorOf = [](CompileErrorCode code, std::optional<isoline::Feature> feature = std::nullopt) {
        return compiler::CompileError { .code = code, .feature = feature };
    };
    // A feature the compiler still refuses on x86-64 (compiler::refusesModules(): Deferred, Intermediate, or
    // Staged elsewhere), and one it compiles. P5b's gates flip rows until none is refused; the refused half
    // of the checks then has no subject and is left out.
    auto const deferred = std::ranges::find_if(compiler::CompilerFeatureTable, [](auto const& row) {
        return compiler::refusesModules(row.feature, compiler::machine::Architecture::X64);
    });
    auto const compiled = std::ranges::find(compiler::CompilerFeatureTable,
                                            compiler::CompilerSupport::Compiled,
                                            &compiler::CompilerFeatureRow::support);
    REQUIRE(compiled != compiler::CompilerFeatureTable.end());
    auto const unsupportedCompiled = errorOf(CompileErrorCode::UnsupportedFeature, compiled->feature);
    // The bound an ArtifactTooLarge must name: these errors are not one, so any.
    auto const findingOf = [](fuzz::CompileSource source, compiler::CompileError const& error) {
        return fuzz::isCompileFinding(
            source, error, compiler::MaxModuleCodeBytes, compiler::machine::Architecture::X64);
    };
    if (deferred != compiler::CompilerFeatureTable.end())
    {
        auto const unsupportedDeferred = errorOf(CompileErrorCode::UnsupportedFeature, deferred->feature);
        CHECK(findingOf(fuzz::CompileSource::Generated, unsupportedDeferred));
        CHECK_FALSE(findingOf(fuzz::CompileSource::Raw, unsupportedDeferred));
    }
    CHECK(findingOf(fuzz::CompileSource::Generated, errorOf(CompileErrorCode::BudgetExceeded)));
    CHECK(findingOf(fuzz::CompileSource::Raw, unsupportedCompiled));
    CHECK(findingOf(fuzz::CompileSource::Raw, errorOf(CompileErrorCode::UnsupportedFeature)));
    CHECK_FALSE(findingOf(fuzz::CompileSource::Raw, errorOf(CompileErrorCode::BudgetExceeded)));
    CHECK(findingOf(fuzz::CompileSource::Raw, errorOf(CompileErrorCode::InternalVerificationFailed)));
    CHECK(findingOf(fuzz::CompileSource::Raw, errorOf(CompileErrorCode::FrameTooLarge)));
    // ArtifactTooLarge of raw bytes is allowed only above the function's derived cap, and naming it: a
    // refusal below it, or at a cap the compiler did not derive, is a finding; of a generated module, always
    // one.
    auto const tooLarge = [](uint64_t requested, uint64_t limit) {
        return compiler::CompileError {
            .code = CompileErrorCode::ArtifactTooLarge, .function = 0, .requested = requested, .limit = limit
        };
    };
    CHECK_FALSE(fuzz::isCompileFinding(
        fuzz::CompileSource::Raw, tooLarge(70'000, 65'536), 65'536, compiler::machine::Architecture::X64));
    CHECK(fuzz::isCompileFinding(
        fuzz::CompileSource::Raw, tooLarge(70'000, 65'536), 131'072, compiler::machine::Architecture::X64));
    CHECK(fuzz::isCompileFinding(
        fuzz::CompileSource::Raw, tooLarge(65'536, 65'536), 65'536, compiler::machine::Architecture::X64));
    CHECK(fuzz::isCompileFinding(fuzz::CompileSource::Generated,
                                 tooLarge(70'000, 65'536),
                                 65'536,
                                 compiler::machine::Architecture::X64));
    // A raw SIMD module is refused, not a finding, while x86-64 defers SIMD, and compiles once it lowers it.
    auto simd = std::vector<std::byte> { std::byte { 0x01 } };
    for (auto const byte: { 0x00, 0x61, 0x73, 0x6D, 0x01, 0x00, 0x00, 0x00, 0x01, 0x05, 0x01, 0x60, 0x00,
                            0x01, 0x7B, 0x03, 0x02, 0x01, 0x00, 0x0A, 0x16, 0x01, 0x14, 0x00, 0xFD, 0x0C })
        simd.push_back(static_cast<std::byte>(byte));
    simd.insert(simd.end(), 16, std::byte { 0 });
    simd.push_back(std::byte { 0x0B });
    auto const verdict = fuzz::runCompile(simd);
    REQUIRE(verdict.has_value());
    CHECK(*verdict
          == (compiler::refusesModules(Feature::Simd, compiler::machine::Architecture::X64)
                  ? fuzz::CompileVerdict::Refused
                  : fuzz::CompileVerdict::Compiled));
}

TEST_CASE("DisassemblerFuzzer.readsEveryOffset")
{
    // No bytes, every byte value in turn, and a run of each value cut short: each decodes within its bytes
    // from every offset, and dumps.
    CHECK(fuzz::runDisassembly({}).has_value());
    auto every = std::vector<std::byte> {};
    for (auto const value: std::views::iota(0, 256))
        every.push_back(static_cast<std::byte>(value));
    auto const verdict = fuzz::runDisassembly(every);
    if (!verdict)
        UNSCOPED_INFO(verdict.error());
    CHECK(verdict.has_value());
    for (auto const value: std::views::iota(0, 256))
    {
        auto const run =
            std::vector<std::byte>(fuzz::LongestInstructionBytes - 1, static_cast<std::byte>(value));
        INFO("byte " << value);
        CHECK(fuzz::runDisassembly(run).has_value());
    }
}

TEST_CASE("DifferentialFuzzer.engineSetsNameTheirParticipants")
{
    // The explicit set runs every engine on the generator's default modules; the guard-page set the compiled
    // engine on guard pages beside them, on modules biased to the edges. Each is found by its name.
    auto const& explicitSet = differential::EngineSets[std::to_underlying(fuzz::EngineSet::Explicit)];
    CHECK(explicitSet.participants == &differential::everyEngine);
    CHECK(fuzz::EngineSetGenerations[std::to_underlying(fuzz::EngineSet::Explicit)].accessEdges
          == fuzz::AccessEdges::Rare);
    auto const& guardSet = differential::EngineSets[std::to_underlying(fuzz::EngineSet::WithGuardPages)];
    CHECK(guardSet.participants == &differential::everyEngineWithGuardPages);
    CHECK(fuzz::EngineSetGenerations[std::to_underlying(fuzz::EngineSet::WithGuardPages)].accessEdges
          == fuzz::AccessEdges::Biased);
    for (auto const& row: differential::EngineSets)
        CHECK(fuzz::engineSetNamed(row.name) == row.set);
    CHECK_FALSE(fuzz::engineSetNamed("guard").has_value());
}

TEST_CASE("FuzzRegressions.passOnGuardPages", "[guardpages]")
{
    // The committed differential inputs through the guard-page engine set, in every active lane: what
    // isoline_differential_guard_fuzzer's replay runs, here under every build that runs guard pages.
    if (!differential::hasCompiledEngine())
        SKIP("this host runs no compiled code");
    execution::testing::requireGuardPageCode();
    auto const root = std::filesystem::path { ISOLINE_SOURCE_DIR } / "tests" / "fuzz" / "regressions";
    auto inputs = 0;
    for (auto const& entry: std::filesystem::directory_iterator { root / "differential" })
    {
        INFO(entry.path().string());
        auto const outcome = fuzz::runDifferential(
            fileBytes(entry.path()), fuzz::LaneSelection::Active, fuzz::EngineSet::WithGuardPages);
        if (!outcome)
            UNSCOPED_INFO(outcome.error().participant << " in " << outcome.error().field << "\n  expected "
                                                      << outcome.error().expected << "\n  actual   "
                                                      << outcome.error().actual);
        CHECK(outcome.has_value());
        ++inputs;
    }
    CHECK(inputs > 0);
}

TEST_CASE("DifferentialFuzzer.replayRunsWithTheFuzzersLimits")
{
    // isoline-differential-replay runs a module within the limits the fuzzer ran it with: a finding that
    // exhausts its step budget (a module that throws, or one with a long body: fuzzLimitsFor()) reproduces,
    // and shrink-predicate.py keeps it. Pinned on generated modules whose limits are not FuzzLimits'.
    for (auto const& row: fuzz::DifferentialLanes)
    {
        INFO("lane " << unsigned { std::to_underlying(row.lane) });
        auto bounded = 0;
        for (auto const index: std::views::iota(uint32_t { 0 }, uint32_t { 200 }))
        {
            auto entropy = std::vector<std::byte> {};
            for (auto const offset: std::views::iota(uint32_t { 0 }, uint32_t { 512 }))
                entropy.push_back(static_cast<std::byte>(((index * 131U) + (offset * 7U)) & 0xFFU));
            auto const input = fuzz::DifferentialInput { .seed = index, .moduleEntropy = entropy };
            auto const module = fuzz::differentialModule(input, row);
            auto const seed = differential::seedBytes(index);
            auto const loaded = differential::loadForComparison(
                std::array { differential::LinkedModule { .name = {}, .bytes = module } });
            REQUIRE(loaded.has_value());
            auto const fuzzer =
                fuzz::differentialRunnerFor(*loaded, row, fuzz::DifferentialSelection {}, seed);
            auto const replay = differential::replayRunner(
                module, row.lane, fuzz::EngineSet::Explicit, differential::interruptionFor(seed));
            INFO("entropy " << index);
            CHECK(replay.limits().maxSteps == fuzzer.limits().maxSteps);
            CHECK(replay.limits().maxCallDepth == fuzzer.limits().maxCallDepth);
            CHECK(replay.limits().maxMemoryBytes == fuzzer.limits().maxMemoryBytes);
            if (fuzzer.limits().maxSteps != differential::FuzzLimits.maxSteps)
                ++bounded;
        }
        CHECK(bounded > 0);
    }
}
